#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "lob/order_book.hpp"
#include "order_flow.hpp"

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

lob::Result apply(lob::OrderBook& book, const bench::Message& m) {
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

void printRow(const char* name, std::vector<std::uint32_t>& samples) {
    std::sort(samples.begin(), samples.end());
    std::printf("%-8s %10zu %8llu %8llu %8llu %8llu %10llu\n", name, samples.size(),
                static_cast<unsigned long long>(percentile(samples, 50)),
                static_cast<unsigned long long>(percentile(samples, 90)),
                static_cast<unsigned long long>(percentile(samples, 99)),
                static_cast<unsigned long long>(percentile(samples, 99.9)),
                static_cast<unsigned long long>(samples.empty() ? 0 : samples.back()));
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

} // namespace

int main(int argc, char** argv) {
    bench::FlowConfig config;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--messages") == 0) {
            config.count = std::strtoull(argv[i + 1], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seed") == 0) {
            config.seed = std::strtoull(argv[i + 1], nullptr, 10);
        }
    }

    const std::vector<bench::Message> flow = bench::generateFlow(config);
    const std::size_t warmup = flow.size() / 10; // let the book fill up before measuring

    // throughput: whole flow, no per-message timing, best of 3
    double bestSeconds = 1e30;
    for (int run = 0; run < 3; ++run) {
        CountingHandler handler;
        lob::OrderBook book(handler);
        const auto start = Clock::now();
        for (const auto& message : flow) {
            apply(book, message);
        }
        const auto end = Clock::now();
        bestSeconds = std::min(bestSeconds, static_cast<double>(nanosSince(start, end)) / 1e9);
    }

    // latency: fresh book, time every message after the warm-up
    CountingHandler handler;
    lob::OrderBook book(handler);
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

    std::printf("messages     %zu (seed %llu), first %zu not timed\n", flow.size(),
                static_cast<unsigned long long>(config.seed), warmup);
    std::printf("trades       %llu, %llu units traded\n",
                static_cast<unsigned long long>(handler.trades),
                static_cast<unsigned long long>(handler.volume));
    std::printf("book at end  %zu resting orders\n", book.orderCount());
    std::printf("stale ids    %llu cancels/modifies hit an order that had already filled\n",
                static_cast<unsigned long long>(unknownIds));
    std::printf("timer cost   ~%llu ns per measurement (included in the latencies)\n\n",
                static_cast<unsigned long long>(timerOverhead()));

    std::printf("throughput   %.2f million msgs/sec (best of 3)\n\n",
                static_cast<double>(flow.size()) / bestSeconds / 1e6);

    std::printf("latency ns      count      p50      p90      p99    p99.9        max\n");
    printRow("limit", byType[0]);
    printRow("market", byType[1]);
    printRow("cancel", byType[2]);
    printRow("modify", byType[3]);
    printRow("all", all);
    return 0;
}
