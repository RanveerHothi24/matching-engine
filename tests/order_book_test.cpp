// Tests for the order book. These define the behaviour, so any implementation
// has to pass all of them, including under ASan/UBSan.
//
// Typed so I can add the optimised book (M3) to Implementations later and run
// the same suite against both.

#include <optional>
#include <ostream>
#include <vector>

#include <gtest/gtest.h>

#include "lob/order_book.hpp"

namespace lob {

// So failed assertions print something readable.
inline std::ostream& operator<<(std::ostream& os, Side side) {
    return os << (side == Side::Buy ? "Buy" : "Sell");
}

inline std::ostream& operator<<(std::ostream& os, Result result) {
    switch (result) {
    case Result::Ok: return os << "Ok";
    case Result::DuplicateOrderId: return os << "DuplicateOrderId";
    case Result::InvalidQuantity: return os << "InvalidQuantity";
    case Result::UnknownOrderId: return os << "UnknownOrderId";
    }
    return os << "Result(?)";
}

inline std::ostream& operator<<(std::ostream& os, const Trade& t) {
    return os << "Trade{maker=" << t.makerId << ", taker=" << t.takerId << ", " << t.takerSide
              << ", price=" << t.price << ", qty=" << t.quantity << "}";
}

inline std::ostream& operator<<(std::ostream& os, const LevelInfo& l) {
    return os << "Level{price=" << l.price << ", qty=" << l.totalQuantity
              << ", orders=" << l.orderCount << "}";
}

} // namespace lob

namespace {

using lob::LevelInfo;
using lob::Result;
using lob::Side;
using lob::TimeInForce;
using lob::Trade;

constexpr Side Buy = Side::Buy;
constexpr Side Sell = Side::Sell;

class RecordingHandler final : public lob::EventHandler {
public:
    void onTrade(const Trade& trade) override { trades.push_back(trade); }
    std::vector<Trade> trades;
};

template <typename Book> class OrderBookTest : public ::testing::Test {
protected:
    RecordingHandler events;
    Book book{events};

    const std::vector<Trade>& trades() const { return events.trades; }
};

using Implementations = ::testing::Types<lob::OrderBook>;
TYPED_TEST_SUITE(OrderBookTest, Implementations);

// ---- Empty and resting books -------------------------------------------------

TYPED_TEST(OrderBookTest, EmptyBookHasNoPricesOrOrders) {
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
    EXPECT_EQ(this->book.bestAsk(), std::nullopt);
    EXPECT_EQ(this->book.orderCount(), 0u);
    EXPECT_TRUE(this->book.depth(Buy, 10).empty());
    EXPECT_TRUE(this->book.depth(Sell, 10).empty());
}

TYPED_TEST(OrderBookTest, NonCrossingOrdersRest) {
    EXPECT_EQ(this->book.addLimit(1, Buy, 100, 10), Result::Ok);
    EXPECT_EQ(this->book.addLimit(2, Sell, 101, 5), Result::Ok);

    EXPECT_TRUE(this->trades().empty());
    EXPECT_EQ(this->book.bestBid(), 100);
    EXPECT_EQ(this->book.bestAsk(), 101);
    EXPECT_EQ(this->book.orderCount(), 2u);
    EXPECT_EQ(this->book.openQuantity(1), 10u);
    EXPECT_EQ(this->book.openQuantity(2), 5u);
}

TYPED_TEST(OrderBookTest, BestPricesTrackTopOfBook) {
    this->book.addLimit(1, Buy, 99, 1);
    this->book.addLimit(2, Buy, 100, 1);
    this->book.addLimit(3, Buy, 98, 1);
    this->book.addLimit(4, Sell, 105, 1);
    this->book.addLimit(5, Sell, 103, 1);
    this->book.addLimit(6, Sell, 104, 1);

    EXPECT_EQ(this->book.bestBid(), 100);
    EXPECT_EQ(this->book.bestAsk(), 103);
}

TYPED_TEST(OrderBookTest, VolumeAggregatesOrdersAtSameLevel) {
    this->book.addLimit(1, Buy, 100, 10);
    this->book.addLimit(2, Buy, 100, 5);

    EXPECT_EQ(this->book.volumeAt(Buy, 100), 15u);
    EXPECT_EQ(this->book.volumeAt(Buy, 99), 0u);
    EXPECT_EQ(this->book.volumeAt(Sell, 100), 0u);
    EXPECT_EQ(this->book.depth(Buy, 10), (std::vector<LevelInfo>{{100, 15, 2}}));
}

TYPED_TEST(OrderBookTest, DepthIsBestFirstAndRespectsLevelLimit) {
    this->book.addLimit(1, Buy, 98, 1);
    this->book.addLimit(2, Buy, 100, 2);
    this->book.addLimit(3, Buy, 99, 3);
    this->book.addLimit(4, Sell, 103, 4);
    this->book.addLimit(5, Sell, 101, 5);
    this->book.addLimit(6, Sell, 102, 6);

    EXPECT_EQ(this->book.depth(Buy, 2), (std::vector<LevelInfo>{{100, 2, 1}, {99, 3, 1}}));
    EXPECT_EQ(this->book.depth(Sell, 3),
              (std::vector<LevelInfo>{{101, 5, 1}, {102, 6, 1}, {103, 4, 1}}));
}

// ---- Matching ----------------------------------------------------------------

TYPED_TEST(OrderBookTest, CrossingOrderTradesAtRestingPrice) {
    this->book.addLimit(1, Sell, 100, 10);
    this->book.addLimit(2, Buy, 102, 10);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 2, Buy, 100, 10}}));
    EXPECT_EQ(this->book.orderCount(), 0u);
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
    EXPECT_EQ(this->book.bestAsk(), std::nullopt);
}

TYPED_TEST(OrderBookTest, PartialFillLeavesRestingRemainder) {
    this->book.addLimit(1, Sell, 100, 10);
    this->book.addLimit(2, Buy, 100, 4);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 2, Buy, 100, 4}}));
    EXPECT_EQ(this->book.openQuantity(1), 6u);
    EXPECT_EQ(this->book.openQuantity(2), std::nullopt);
    EXPECT_EQ(this->book.bestAsk(), 100);
    EXPECT_EQ(this->book.volumeAt(Sell, 100), 6u);
}

TYPED_TEST(OrderBookTest, IncomingRemainderRestsAtItsLimit) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Buy, 101, 8);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 2, Buy, 100, 5}}));
    EXPECT_EQ(this->book.openQuantity(2), 3u);
    EXPECT_EQ(this->book.bestBid(), 101);
    EXPECT_EQ(this->book.bestAsk(), std::nullopt);
}

TYPED_TEST(OrderBookTest, OrdersAtSamePriceFillOldestFirst) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Sell, 100, 5);
    this->book.addLimit(3, Sell, 100, 5);
    this->book.addLimit(4, Buy, 100, 7);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 4, Buy, 100, 5}, {2, 4, Buy, 100, 2}}));
    EXPECT_EQ(this->book.openQuantity(1), std::nullopt);
    EXPECT_EQ(this->book.openQuantity(2), 3u);
    EXPECT_EQ(this->book.openQuantity(3), 5u);
}

TYPED_TEST(OrderBookTest, BetterPriceBeatsEarlierTime) {
    this->book.addLimit(1, Sell, 101, 5);
    this->book.addLimit(2, Sell, 100, 5);
    this->book.addLimit(3, Buy, 101, 5);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 3, Buy, 100, 5}}));
    EXPECT_EQ(this->book.openQuantity(1), 5u);
}

TYPED_TEST(OrderBookTest, BuySweepsAskLevelsUpToItsLimit) {
    this->book.addLimit(1, Sell, 100, 2);
    this->book.addLimit(2, Sell, 101, 3);
    this->book.addLimit(3, Sell, 102, 4);
    this->book.addLimit(4, Buy, 101, 10);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 4, Buy, 100, 2}, {2, 4, Buy, 101, 3}}));
    EXPECT_EQ(this->book.openQuantity(4), 5u);
    EXPECT_EQ(this->book.bestBid(), 101);
    EXPECT_EQ(this->book.bestAsk(), 102);
}

TYPED_TEST(OrderBookTest, SellMatchesHighestBidsFirst) {
    this->book.addLimit(1, Buy, 99, 5);
    this->book.addLimit(2, Buy, 100, 5);
    this->book.addLimit(3, Sell, 99, 7);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 3, Sell, 100, 5}, {1, 3, Sell, 99, 2}}));
    EXPECT_EQ(this->book.openQuantity(1), 3u);
    EXPECT_EQ(this->book.bestBid(), 99);
}

TYPED_TEST(OrderBookTest, LimitNeverTradesThroughItsPrice) {
    this->book.addLimit(1, Sell, 101, 5);
    this->book.addLimit(2, Buy, 100, 5);

    EXPECT_TRUE(this->trades().empty());
    EXPECT_EQ(this->book.bestBid(), 100);
    EXPECT_EQ(this->book.bestAsk(), 101);
}

// ---- Market and IOC orders ---------------------------------------------------

TYPED_TEST(OrderBookTest, MarketOrderSweepsAndNeverRests) {
    this->book.addLimit(1, Sell, 100, 3);
    this->book.addLimit(2, Sell, 105, 3);

    EXPECT_EQ(this->book.addMarket(3, Buy, 10), Result::Ok);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 3, Buy, 100, 3}, {2, 3, Buy, 105, 3}}));
    EXPECT_EQ(this->book.openQuantity(3), std::nullopt);
    EXPECT_EQ(this->book.orderCount(), 0u);
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
}

TYPED_TEST(OrderBookTest, MarketOrderOnEmptySideDoesNothing) {
    EXPECT_EQ(this->book.addMarket(1, Sell, 5), Result::Ok);
    EXPECT_TRUE(this->trades().empty());
    EXPECT_EQ(this->book.orderCount(), 0u);
}

TYPED_TEST(OrderBookTest, IocFillsWhatItCanAndDiscardsTheRest) {
    this->book.addLimit(1, Sell, 100, 4);

    EXPECT_EQ(this->book.addLimit(2, Buy, 100, 10, TimeInForce::ImmediateOrCancel), Result::Ok);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 2, Buy, 100, 4}}));
    EXPECT_EQ(this->book.openQuantity(2), std::nullopt);
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
}

TYPED_TEST(OrderBookTest, IocThatCannotTradeDoesNotRest) {
    this->book.addLimit(1, Sell, 100, 4);

    EXPECT_EQ(this->book.addLimit(2, Buy, 99, 10, TimeInForce::ImmediateOrCancel), Result::Ok);
    EXPECT_TRUE(this->trades().empty());
    EXPECT_EQ(this->book.openQuantity(2), std::nullopt);
    EXPECT_EQ(this->book.orderCount(), 1u);
}

// ---- Cancel ------------------------------------------------------------------

TYPED_TEST(OrderBookTest, CancelRemovesOrder) {
    this->book.addLimit(1, Buy, 100, 10);

    EXPECT_EQ(this->book.cancel(1), Result::Ok);
    EXPECT_EQ(this->book.openQuantity(1), std::nullopt);
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
    EXPECT_EQ(this->book.volumeAt(Buy, 100), 0u);
    EXPECT_EQ(this->book.orderCount(), 0u);
}

TYPED_TEST(OrderBookTest, CancelUnknownOrderIsRejected) {
    EXPECT_EQ(this->book.cancel(42), Result::UnknownOrderId);

    this->book.addLimit(1, Buy, 100, 10);
    EXPECT_EQ(this->book.cancel(1), Result::Ok);
    EXPECT_EQ(this->book.cancel(1), Result::UnknownOrderId);
}

TYPED_TEST(OrderBookTest, CancelledOrderNeverTrades) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Sell, 100, 5);
    this->book.cancel(1);
    this->book.addLimit(3, Buy, 100, 5);

    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 3, Buy, 100, 5}}));
}

TYPED_TEST(OrderBookTest, CancelPartiallyFilledOrder) {
    this->book.addLimit(1, Sell, 100, 10);
    this->book.addLimit(2, Buy, 100, 4);

    EXPECT_EQ(this->book.cancel(1), Result::Ok);
    EXPECT_EQ(this->book.bestAsk(), std::nullopt);
    EXPECT_EQ(this->book.orderCount(), 0u);
}

TYPED_TEST(OrderBookTest, CancellingLastOrderAtBestLevelMovesBestPrice) {
    this->book.addLimit(1, Buy, 100, 5);
    this->book.addLimit(2, Buy, 99, 5);

    this->book.cancel(1);
    EXPECT_EQ(this->book.bestBid(), 99);
    EXPECT_EQ(this->book.depth(Buy, 10), (std::vector<LevelInfo>{{99, 5, 1}}));
}

TYPED_TEST(OrderBookTest, FilledOrderCannotBeCancelled) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Buy, 100, 5);

    EXPECT_EQ(this->book.cancel(1), Result::UnknownOrderId);
    EXPECT_EQ(this->book.cancel(2), Result::UnknownOrderId);
}

// ---- Modify ------------------------------------------------------------------

TYPED_TEST(OrderBookTest, ReducingQuantityKeepsQueuePosition) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Sell, 100, 5);

    EXPECT_EQ(this->book.modify(1, 100, 2), Result::Ok);
    EXPECT_EQ(this->book.openQuantity(1), 2u);
    EXPECT_EQ(this->book.volumeAt(Sell, 100), 7u);

    this->book.addLimit(3, Buy, 100, 3);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{1, 3, Buy, 100, 2}, {2, 3, Buy, 100, 1}}));
}

TYPED_TEST(OrderBookTest, IncreasingQuantityLosesQueuePosition) {
    this->book.addLimit(1, Sell, 100, 5);
    this->book.addLimit(2, Sell, 100, 5);

    EXPECT_EQ(this->book.modify(1, 100, 8), Result::Ok);
    EXPECT_EQ(this->book.openQuantity(1), 8u);

    this->book.addLimit(3, Buy, 100, 5);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 3, Buy, 100, 5}}));
}

TYPED_TEST(OrderBookTest, PriceChangeLosesQueuePosition) {
    this->book.addLimit(1, Sell, 101, 5);
    this->book.addLimit(2, Sell, 100, 5);

    EXPECT_EQ(this->book.modify(1, 100, 5), Result::Ok);
    EXPECT_EQ(this->book.volumeAt(Sell, 101), 0u);
    EXPECT_EQ(this->book.volumeAt(Sell, 100), 10u);

    this->book.addLimit(3, Buy, 100, 5);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 3, Buy, 100, 5}}));
}

TYPED_TEST(OrderBookTest, ModifyThatCrossesTradesImmediately) {
    this->book.addLimit(1, Buy, 99, 5);
    this->book.addLimit(2, Sell, 101, 5);

    EXPECT_EQ(this->book.modify(1, 101, 5), Result::Ok);
    EXPECT_EQ(this->trades(), (std::vector<Trade>{{2, 1, Buy, 101, 5}}));
    EXPECT_EQ(this->book.orderCount(), 0u);
}

TYPED_TEST(OrderBookTest, ModifyRejectsUnknownOrderAndZeroQuantity) {
    EXPECT_EQ(this->book.modify(1, 100, 5), Result::UnknownOrderId);

    this->book.addLimit(1, Buy, 100, 5);
    EXPECT_EQ(this->book.modify(1, 100, 0), Result::InvalidQuantity);
    EXPECT_EQ(this->book.openQuantity(1), 5u);
    EXPECT_EQ(this->book.bestBid(), 100);
}

// ---- Rejections --------------------------------------------------------------

TYPED_TEST(OrderBookTest, DuplicateOpenOrderIdIsRejected) {
    this->book.addLimit(1, Buy, 100, 5);

    EXPECT_EQ(this->book.addLimit(1, Sell, 100, 5), Result::DuplicateOrderId);
    EXPECT_EQ(this->book.addMarket(1, Sell, 5), Result::DuplicateOrderId);
    EXPECT_TRUE(this->trades().empty());
    EXPECT_EQ(this->book.orderCount(), 1u);
    EXPECT_EQ(this->book.openQuantity(1), 5u);
}

TYPED_TEST(OrderBookTest, ZeroQuantityIsRejected) {
    EXPECT_EQ(this->book.addLimit(1, Buy, 100, 0), Result::InvalidQuantity);
    EXPECT_EQ(this->book.addMarket(2, Buy, 0), Result::InvalidQuantity);
    EXPECT_EQ(this->book.orderCount(), 0u);
    EXPECT_EQ(this->book.bestBid(), std::nullopt);
}

} // namespace
