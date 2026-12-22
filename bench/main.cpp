#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "lob/fast_order_book.hpp"
#include "lob/order_book.hpp"
#include "order_flow.hpp"

// Every heap allocation in this program goes through here, so I can count how many
// the books make per message. Only affects lob_bench, not the library or the tests.
std::uint64_t g_allocations = 0;

void* operator new(std::size_t size) {
    ++g_allocations;
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    throw std::bad_alloc();
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

namespace {

using Clock = std::chrono::steady_clock;

struct CountingHandler final : lob::EventHandler {
    std::uint64_t trades = 0;
    lob::Quantity volume = 0;

    void onTrade(const lob::Trade& trade) override {
        ++trades;
        volume += trade.quantity;
    }
};

template <typename Book> lob::Result apply(Book& book, const bench::Message& m) {
    switch (m.type) {
    case bench::MsgType::Limit: return book.addLimit(m.id, m.side, m.price, m.quantity, m.tif);
    case bench::MsgType::Market: return book.addMarket(m.id, m.side, m.quantity);
    case bench::MsgType::Cancel: return book.cancel(m.id);
    case bench::MsgType::Modify: return book.modify(m.id, m.price, m.quantity);
    }
    return lob::Result::Ok;
}

std::uint64_t nanosSince(Clock::time_point start, Clock::time_point end) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

// nearest-rank percentile, samples must already be sorted
std::uint64_t percentile(const std::vector<std::uint32_t>& sorted, double p) {
    if (sorted.empty()) {
        return 0;
    }
    auto index = static_cast<std::size_t>(p / 100.0 * static_cast<double>(sorted.size()));
    return sorted[std::min(index, sorted.size() - 1)];
}

struct Row {
    std::size_t count = 0;
    std::uint64_t p50 = 0, p90 = 0, p99 = 0, p999 = 0, max = 0;
};

// samples get sorted in place
Row summarise(std::vector<std::uint32_t>& samples) {
    std::sort(samples.begin(), samples.end());
    Row row;
    row.count = samples.size();
    row.p50 = percentile(samples, 50);
    row.p90 = percentile(samples, 90);
    row.p99 = percentile(samples, 99);
    row.p999 = percentile(samples, 99.9);
    row.max = samples.empty() ? 0 : samples.back();
    return row;
}

void printRow(const char* name, const Row& row) {
    std::printf("%-8s %10zu %8llu %8llu %8llu %8llu %10llu\n", name, row.count,
                static_cast<unsigned long long>(row.p50), static_cast<unsigned long long>(row.p90),
                static_cast<unsigned long long>(row.p99), static_cast<unsigned long long>(row.p999),
                static_cast<unsigned long long>(row.max));
}

// how much two back-to-back clock reads cost, so I know what's noise in the latency numbers
std::uint64_t timerOverhead() {
    std::vector<std::uint32_t> samples(100'000);
    for (auto& sample : samples) {
        const auto start = Clock::now();
        const auto end = Clock::now();
        sample = static_cast<std::uint32_t>(nanosSince(start, end));
    }
    std::sort(samples.begin(), samples.end());
    return percentile(samples, 50);
}

constexpr int kRuns = 3;

// rows: limit, market, cancel, modify, all
using Rows = std::array<Row, 5>;

struct Results {
    double bestSeconds = 1e30;
    Rows latency; // middle of kRuns runs, field by field
    std::uint64_t trades = 0;
    lob::Quantity volume = 0;
    std::size_t restingAtEnd = 0;
    std::uint64_t unknownIds = 0;
    std::array<double, 5> allocsPerMessage{}; // limit, market, cancel, modify, all
};

template <typename Book> Results run(const std::vector<bench::Message>& flow, std::size_t warmup) {
    Results r;

    // throughput: whole flow, no per-message timing, best of 3
    for (int attempt = 0; attempt < kRuns; ++attempt) {
        CountingHandler handler;
        Book book(handler);
        const auto start = Clock::now();
        for (const auto& message : flow) {
            apply(book, message);
        }
        const auto end = Clock::now();
        r.bestSeconds = std::min(r.bestSeconds, static_cast<double>(nanosSince(start, end)) / 1e9);
    }

    // allocations: one more pass, counting heap allocations per message after the warm-up
    {
        CountingHandler handler;
        Book book(handler);
        std::array<std::uint64_t, 4> allocs{};
        std::array<std::uint64_t, 4> counted{};
        for (std::size_t i = 0; i < flow.size(); ++i) {
            const std::uint64_t before = g_allocations;
            apply(book, flow[i]);
            if (i >= warmup) {
                const auto type = static_cast<std::size_t>(flow[i].type);
                allocs[type] += g_allocations - before;
                ++counted[type];
            }
        }
        std::uint64_t totalAllocs = 0;
        std::uint64_t totalCounted = 0;
        for (std::size_t t = 0; t < 4; ++t) {
            r.allocsPerMessage[t] =
                counted[t] ? static_cast<double>(allocs[t]) / static_cast<double>(counted[t]) : 0;
            totalAllocs += allocs[t];
            totalCounted += counted[t];
        }
        r.allocsPerMessage[4] =
            totalCounted ? static_cast<double>(totalAllocs) / static_cast<double>(totalCounted) : 0;
    }

    // latency: fresh book each time, every message after the warm-up timed
    std::array<Rows, kRuns> runs;
    for (int attempt = 0; attempt < kRuns; ++attempt) {
        CountingHandler handler;
        Book book(handler);
        std::array<std::vector<std::uint32_t>, 4> byType;
        std::vector<std::uint32_t> all;
        all.reserve(flow.size());
        std::uint64_t unknownIds = 0;

        for (std::size_t i = 0; i < flow.size(); ++i) {
            const auto start = Clock::now();
            const lob::Result result = apply(book, flow[i]);
            const auto end = Clock::now();

            if (result == lob::Result::UnknownOrderId) {
                ++unknownIds;
            }
            if (i < warmup) {
                continue;
            }
            const auto nanos = static_cast<std::uint32_t>(nanosSince(start, end));
            byType[static_cast<std::size_t>(flow[i].type)].push_back(nanos);
            all.push_back(nanos);
        }

        for (std::size_t t = 0; t < 4; ++t) {
            runs[attempt][t] = summarise(byType[t]);
        }
        runs[attempt][4] = summarise(all);
        r.trades = handler.trades;
        r.volume = handler.volume;
        r.restingAtEnd = book.orderCount();
        r.unknownIds = unknownIds;
    }

    // one noisy run can't move the result this way
    auto middle = [&](std::size_t row, auto field) {
        std::array<std::uint64_t, kRuns> values;
        for (int attempt = 0; attempt < kRuns; ++attempt) {
            values[attempt] = runs[attempt][row].*field;
        }
        std::sort(values.begin(), values.end());
        return values[kRuns / 2];
    };
    for (std::size_t row = 0; row < 5; ++row) {
        r.latency[row].count = runs[0][row].count;
        r.latency[row].p50 = middle(row, &Row::p50);
        r.latency[row].p90 = middle(row, &Row::p90);
        r.latency[row].p99 = middle(row, &Row::p99);
        r.latency[row].p999 = middle(row, &Row::p999);
        r.latency[row].max = middle(row, &Row::max);
    }
    return r;
}

void print(const char* name, const Results& r, std::size_t messages) {
    std::printf("== %s ==\n", name);
    std::printf("trades       %llu, %llu units traded\n", static_cast<unsigned long long>(r.trades),
                static_cast<unsigned long long>(r.volume));
    std::printf("book at end  %zu resting orders\n", r.restingAtEnd);
    std::printf("stale ids    %llu cancels/modifies hit an order that had already filled\n",
                static_cast<unsigned long long>(r.unknownIds));
    std::printf(
        "allocations  %.2f per message (limit %.2f, market %.2f, cancel %.2f, modify %.2f)\n",
        r.allocsPerMessage[4], r.allocsPerMessage[0], r.allocsPerMessage[1], r.allocsPerMessage[2],
        r.allocsPerMessage[3]);
    std::printf("throughput   %.2f million msgs/sec (best of %d)\n\n",
                static_cast<double>(messages) / r.bestSeconds / 1e6, kRuns);

    std::printf("latency ns      count      p50      p90      p99    p99.9        max  (middle of "
                "%d runs)\n",
                kRuns);
    printRow("limit", r.latency[0]);
    printRow("market", r.latency[1]);
    printRow("cancel", r.latency[2]);
    printRow("modify", r.latency[3]);
    printRow("all", r.latency[4]);
    std::printf("\n");
}

// how many times faster fast is than ref, so above 1 is better
double speedup(double ref, double fast) {
    return fast > 0 ? ref / fast : 0;
}

} // namespace

int main(int argc, char** argv) {
    bench::FlowConfig config;
    std::string which = "both";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--messages") == 0) {
            config.count = std::strtoull(argv[i + 1], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seed") == 0) {
            config.seed = std::strtoull(argv[i + 1], nullptr, 10);
        } else if (std::strcmp(argv[i], "--book") == 0) {
            which = argv[i + 1]; // reference, fast or both
        }
    }

    const std::vector<bench::Message> flow = bench::generateFlow(config);
    const std::size_t warmup = flow.size() / 10; // let the book fill up before measuring

    std::printf("messages     %zu (seed %llu), first %zu not timed\n", flow.size(),
                static_cast<unsigned long long>(config.seed), warmup);
    std::printf("timer cost   ~%llu ns per measurement (included in the latencies)\n\n",
                static_cast<unsigned long long>(timerOverhead()));

    const bool runRef = which == "reference" || which == "both";
    const bool runFast = which == "fast" || which == "both";

    Results ref;
    Results fast;
    if (runRef) {
        ref = run<lob::OrderBook>(flow, warmup);
        print("reference (OrderBook)", ref, flow.size());
    }
    if (runFast) {
        fast = run<lob::FastOrderBook>(flow, warmup);
        print("fast (FastOrderBook)", fast, flow.size());
    }

    if (runRef && runFast) {
        // same flow in, so anything different here means the fast book has a bug
        if (fast.trades != ref.trades || fast.volume != ref.volume ||
            fast.restingAtEnd != ref.restingAtEnd || fast.unknownIds != ref.unknownIds) {
            std::printf("BOOKS DISAGREE: the fast book behaved differently, check the tests\n");
            return 1;
        }
        std::printf("== fast vs reference (times faster) ==\n");
        std::printf("throughput   %.2fx\n", speedup(ref.bestSeconds, fast.bestSeconds));
        const Row& a = ref.latency[4];
        const Row& b = fast.latency[4];
        auto ratio = [](std::uint64_t x, std::uint64_t y) {
            return speedup(static_cast<double>(x), static_cast<double>(y));
        };
        std::printf("p50          %.2fx\n", ratio(a.p50, b.p50));
        std::printf("p99          %.2fx\n", ratio(a.p99, b.p99));
        std::printf("p99.9        %.2fx\n", ratio(a.p999, b.p999));
        std::printf("allocations  %.2f -> %.2f per message\n", ref.allocsPerMessage[4],
                    fast.allocsPerMessage[4]);
    }
    return 0;
}
