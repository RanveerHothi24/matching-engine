// Random messages through both books, compared after every single one.
// OrderBook is the reference, so any difference is a bug in FastOrderBook.
//
// The messages are deliberately messy: duplicate and unknown ids, zero quantities,
// ids reused after a fill, and the odd price far away from the rest.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "lob/fast_order_book.hpp"
#include "lob/order_book.hpp"
#include "printers.hpp"

namespace {

using lob::OrderId;
using lob::Price;
using lob::Quantity;
using lob::Result;
using lob::Side;
using lob::TimeInForce;
using lob::Trade;

class Recorder final : public lob::EventHandler {
public:
    void onTrade(const Trade& trade) override { trades.push_back(trade); }
    std::vector<Trade> trades;
};

enum class Kind { Limit, Market, Cancel, Modify };

struct Op {
    Kind kind;
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;
    TimeInForce tif;
};

std::string describe(std::uint64_t seed, std::size_t index, const Op& op) {
    static const char* names[] = {"limit", "market", "cancel", "modify"};
    std::ostringstream out;
    out << "seed " << seed << ", message " << index << ": " << names[static_cast<int>(op.kind)]
        << " id=" << op.id << " side=" << op.side << " price=" << op.price << " qty=" << op.quantity
        << (op.tif == TimeInForce::ImmediateOrCancel ? " IOC" : "");
    return out.str();
}

class Generator {
public:
    explicit Generator(std::uint64_t seed) : rng_(seed) {}

    // ref is only used to aim cancels and modifies at orders that are still open
    Op next(const lob::OrderBook& ref) {
        int roll = between(0, 99);

        // alternate every 20k messages: drain the book (often to empty), then fill it to ~500
        const bool filling = (count_++ / 20'000) % 2 == 1;
        if (filling && roll >= 50 && roll < 70 && ref.orderCount() < 500) {
            roll = 0; // add instead of cancelling
        } else if (!filling && roll < 45 && between(0, 1) == 0) {
            roll = 50; // cancel instead of adding
        }
        const Side side = between(0, 1) == 0 ? Side::Buy : Side::Sell;

        if (roll < 45) {
            const TimeInForce tif =
                between(0, 4) == 0 ? TimeInForce::ImmediateOrCancel : TimeInForce::GoodTillCancel;
            sent_.push_back(nextId_);
            return {Kind::Limit, nextId_++, side, price(side), quantity(20), tif};
        }
        if (roll < 50) {
            return {Kind::Market, nextId_++, side, 0, quantity(40), TimeInForce::GoodTillCancel};
        }
        if (roll < 70) {
            return {Kind::Cancel, targetId(ref), side, 0, 0, TimeInForce::GoodTillCancel};
        }
        if (roll < 90) {
            return {Kind::Modify, targetId(ref), side,
                    price(side),  quantity(20),  TimeInForce::GoodTillCancel};
        }
        // a recent id again: a duplicate if it's still open, a legal reuse if it isn't
        const OrderId lo = nextId_ > 50 ? nextId_ - 50 : 1;
        const auto recent = static_cast<OrderId>(
            between(static_cast<std::int64_t>(lo), static_cast<std::int64_t>(nextId_)));
        return {Kind::Limit, recent, side, price(side), quantity(20), TimeInForce::GoodTillCancel};
    }

private:
    std::int64_t between(std::int64_t lo, std::int64_t hi) {
        return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng_);
    }

    // like a real book around 100: bids below, asks above, 20% crossing, 1% far away
    Price price(Side side) {
        const int roll = static_cast<int>(between(0, 99));
        if (roll == 0) {
            return between(0, 1) == 0 ? between(1, 50) : between(150, 2'000'000);
        }
        const bool buy = side == Side::Buy;
        if (roll <= 20) {
            return buy ? 100 + between(0, 5) : 100 - between(0, 5);
        }
        return buy ? 100 - between(1, 30) : 100 + between(1, 30);
    }

    // 1 in 50 is zero, to check rejections match
    Quantity quantity(std::int64_t max) {
        return between(0, 49) == 0 ? 0 : static_cast<Quantity>(between(1, max));
    }

    // 4 in 5 hit an open order, the rest any id: filled, cancelled or never used
    OrderId targetId(const lob::OrderBook& ref) {
        if (between(0, 4) != 0) {
            while (!sent_.empty()) {
                const auto index = static_cast<std::size_t>(
                    between(0, static_cast<std::int64_t>(sent_.size()) - 1));
                if (ref.openQuantity(sent_[index])) {
                    return sent_[index];
                }
                sent_[index] = sent_.back(); // gone, drop it
                sent_.pop_back();
            }
        }
        return static_cast<OrderId>(between(1, static_cast<std::int64_t>(nextId_) + 5));
    }

    std::mt19937_64 rng_;
    OrderId nextId_ = 1;
    std::vector<OrderId> sent_; // ids I've added that might still be open
    std::size_t count_ = 0;
};

template <typename Book> Result apply(Book& book, const Op& op) {
    switch (op.kind) {
    case Kind::Limit: return book.addLimit(op.id, op.side, op.price, op.quantity, op.tif);
    case Kind::Market: return book.addMarket(op.id, op.side, op.quantity);
    case Kind::Cancel: return book.cancel(op.id);
    case Kind::Modify: return book.modify(op.id, op.price, op.quantity);
    }
    return Result::Ok;
}

constexpr std::size_t kMessagesPerSeed = 250'000;

class DifferentialTest : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(DifferentialTest, FastBookMatchesReference) {
    const std::uint64_t seed = GetParam();
    Generator generator(seed);
    std::mt19937_64 probe(seed + 1000); // picks what to spot-check, separate from the messages

    Recorder refTrades;
    Recorder fastTrades;
    lob::OrderBook ref(refTrades);
    lob::FastOrderBook fast(fastTrades);

    for (std::size_t i = 0; i < kMessagesPerSeed; ++i) {
        const Op op = generator.next(ref);
        refTrades.trades.clear();
        fastTrades.trades.clear();

        const Result refResult = apply(ref, op);
        const Result fastResult = apply(fast, op);

        // stop at the first difference, everything after it is just noise
        const std::string where = describe(seed, i, op);
        ASSERT_EQ(fastResult, refResult) << where;
        ASSERT_EQ(fastTrades.trades, refTrades.trades) << where;
        ASSERT_EQ(fast.bestBid(), ref.bestBid()) << where;
        ASSERT_EQ(fast.bestAsk(), ref.bestAsk()) << where;
        ASSERT_EQ(fast.orderCount(), ref.orderCount()) << where;

        if (i % 64 == 0) {
            const auto id = std::uniform_int_distribution<OrderId>(1, op.id + 10)(probe);
            const auto at = std::uniform_int_distribution<Price>(85, 115)(probe);
            ASSERT_EQ(fast.openQuantity(id), ref.openQuantity(id)) << where << ", order " << id;
            ASSERT_EQ(fast.volumeAt(Side::Buy, at), ref.volumeAt(Side::Buy, at)) << where;
            ASSERT_EQ(fast.volumeAt(Side::Sell, at), ref.volumeAt(Side::Sell, at)) << where;
            ASSERT_EQ(fast.depth(Side::Buy, 5), ref.depth(Side::Buy, 5)) << where;
            ASSERT_EQ(fast.depth(Side::Sell, 5), ref.depth(Side::Sell, 5)) << where;
        }
        if (i % 4096 == 0) {
            constexpr auto all = std::numeric_limits<std::size_t>::max();
            ASSERT_EQ(fast.depth(Side::Buy, all), ref.depth(Side::Buy, all)) << where;
            ASSERT_EQ(fast.depth(Side::Sell, all), ref.depth(Side::Sell, all)) << where;
        }
    }
}

// 4 x 250k = a million messages, each seed shows up as its own test
INSTANTIATE_TEST_SUITE_P(Seeds, DifferentialTest, ::testing::Values(1u, 2u, 3u, 4u));

// Orders at every price within 4,200 ticks of the first one, so if a book treats some range
// of prices specially (an array window, say) both edges and one past each edge get hit.
TEST(DifferentialEdges, EveryPriceNearTheFirstOrder) {
    Recorder refTrades;
    Recorder fastTrades;
    lob::OrderBook ref(refTrades);
    lob::FastOrderBook fast(fastTrades);
    OrderId nextId = 1;
    std::size_t step = 0;
    constexpr Price reach = 4'200;
    constexpr auto all = std::numeric_limits<std::size_t>::max();
    constexpr auto gtc = TimeInForce::GoodTillCancel;

    auto send = [&](const Op& op) {
        refTrades.trades.clear();
        fastTrades.trades.clear();
        const Result refResult = apply(ref, op);
        const Result fastResult = apply(fast, op);
        const std::string where = describe(0, step++, op);
        ASSERT_EQ(fastResult, refResult) << where;
        ASSERT_EQ(fastTrades.trades, refTrades.trades) << where;
        ASSERT_EQ(fast.bestBid(), ref.bestBid()) << where;
        ASSERT_EQ(fast.bestAsk(), ref.bestAsk()) << where;
        ASSERT_EQ(fast.orderCount(), ref.orderCount()) << where;
    };
    auto sameDepth = [&] {
        ASSERT_EQ(fast.depth(Side::Buy, all), ref.depth(Side::Buy, all)) << "after step " << step;
        ASSERT_EQ(fast.depth(Side::Sell, all), ref.depth(Side::Sell, all)) << "after step " << step;
    };

    // 1. bids at every price from 10,000 down 4,200 ticks, asks at every price 4,200 up
    constexpr Price anchor = 10'000;
    ASSERT_NO_FATAL_FAILURE(send({Kind::Limit, nextId++, Side::Buy, anchor, 1, gtc}));
    for (Price k = 1; k <= reach; ++k) {
        ASSERT_NO_FATAL_FAILURE(send({Kind::Limit, nextId++, Side::Buy, anchor - k, 1, gtc}));
        ASSERT_NO_FATAL_FAILURE(send({Kind::Limit, nextId++, Side::Sell, anchor + k, 1, gtc}));
    }
    ASSERT_NO_FATAL_FAILURE(sameDepth());

    // 2. cancel every other order, leaving gaps everywhere
    for (OrderId id = 2; id < nextId; id += 2) {
        ASSERT_NO_FATAL_FAILURE(send({Kind::Cancel, id, Side::Buy, 0, 0, gtc}));
    }
    ASSERT_NO_FATAL_FAILURE(sameDepth());

    // 3. sweep both sides with market orders, so the best price walks every level
    ASSERT_NO_FATAL_FAILURE(send({Kind::Market, nextId++, Side::Sell, 0, 100'000, gtc}));
    ASSERT_NO_FATAL_FAILURE(send({Kind::Market, nextId++, Side::Buy, 0, 100'000, gtc}));
    ASSERT_EQ(ref.orderCount(), 0u);

    // 4. empty again, so start somewhere else; asks either side of a bid, then move
    //    each ask to the mirror price, crossing the edges both ways (some trade)
    constexpr Price anchor2 = 500'000;
    ASSERT_NO_FATAL_FAILURE(send({Kind::Limit, nextId++, Side::Buy, anchor2, 50, gtc}));
    const OrderId firstAsk = nextId;
    for (Price k = 1; k <= reach; ++k) {
        ASSERT_NO_FATAL_FAILURE(send({Kind::Limit, nextId++, Side::Sell, anchor2 + k, 2, gtc}));
    }
    for (Price k = 1; k <= reach; ++k) {
        const OrderId id = firstAsk + static_cast<OrderId>(k - 1);
        ASSERT_NO_FATAL_FAILURE(
            send({Kind::Modify, id, Side::Sell, anchor2 + reach + 1 - k, 2, gtc}));
    }
    ASSERT_NO_FATAL_FAILURE(sameDepth());
    ASSERT_NO_FATAL_FAILURE(send({Kind::Market, nextId++, Side::Buy, 0, 100'000, gtc}));
    ASSERT_NO_FATAL_FAILURE(sameDepth());
}

} // namespace
