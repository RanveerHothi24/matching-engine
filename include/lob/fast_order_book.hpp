#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <vector>

#include "lob/event_handler.hpp"
#include "lob/id_index.hpp"
#include "lob/types.hpp"

namespace lob {

// Optimised book for M3. Same rules and interface as OrderBook, checked against it
// by the typed tests and tests/differential_test.cpp. Started as a straight copy and
// gets its internals swapped out one step at a time:
//   1. orders live in a pool and each level's queue is linked by index (no std::list)
//   2. levels near the action live in flat arrays indexed by price (no std::map search)
//   3. ids are found through a flat open-addressing table (no std::unordered_map), and
//      each level keeps its own totals, so nothing allocates per message once warmed up
//
// Single-instrument limit order book, price-time priority.
//
// - Buys match the lowest asks first, sells match the highest bids first.
// - Same price: first in, first filled.
// - Trades print at the resting order's price.
// - A limit order never trades through its limit.
//
// Ids only need to be unique among open orders. Once an order is filled or
// cancelled, cancel/modify on it returns UnknownOrderId.
class FastOrderBook {
public:
    explicit FastOrderBook(EventHandler& handler);

    // Matches against the other side, then rests the remainder (GTC) or drops it (IOC).
    Result addLimit(OrderId id, Side side, Price price, Quantity quantity,
                    TimeInForce tif = TimeInForce::GoodTillCancel);

    // Matches at any price until filled or the other side is empty. Never rests.
    Result addMarket(OrderId id, Side side, Quantity quantity);

    Result cancel(OrderId id);

    // newQuantity is the new open quantity, not the original size.
    // - 0: rejected with InvalidQuantity, order left as is
    // - same price, same or lower quantity: updated in place, keeps queue position
    // - new price or higher quantity: cancel + new GTC order with the same id, so it
    //   goes to the back of the queue and can trade straight away if it crosses
    Result modify(OrderId id, Price newPrice, Quantity newQuantity);

    std::optional<Price> bestBid() const;
    std::optional<Price> bestAsk() const;

    // Total open quantity at a price, 0 if nothing is there.
    Quantity volumeAt(Side side, Price price) const;

    // nullopt if the order isn't open.
    std::optional<Quantity> openQuantity(OrderId id) const;

    std::size_t orderCount() const;

    // Best price first, at most maxLevels levels.
    std::vector<LevelInfo> depth(Side side, std::size_t maxLevels) const;

private:
    // Position of an order in pool_. Indices stay valid when the pool grows, pointers wouldn't.
    using Index = std::uint32_t;
    static constexpr Index kNone = std::numeric_limits<Index>::max();

    struct Order {
        OrderId id;
        Price price;
        Quantity quantity; // open (unfilled) quantity
        Index prev;        // neighbours in the level's queue, or kNone
        Index next;        // also links the free list when the slot is unused
        Side side;
    };

    // A price level: the two ends of its queue plus running totals. The orders live in pool_.
    struct Level {
        Index head = kNone; // oldest, fills first
        Index tail = kNone; // newest
        std::uint32_t count = 0;
        Quantity total = 0; // open quantity across the level, kept up to date as orders change
    };

    // Ticks covered by the flat level arrays, recentred whenever the book is empty.
    static constexpr std::size_t kWindow = 4096;
    static constexpr int kNoLevel = -1;
    using Bits = std::array<std::uint64_t, kWindow / 64>;

    // One side's flat levels: slot i is the level at price base_ + i.
    struct Window {
        std::vector<Level> levels = std::vector<Level>(kWindow);
        Bits used{};         // bit i set = levels[i] has orders
        int best = kNoLevel; // slot of the best level: highest bid, lowest ask
    };

    // The best level on a side, wherever it lives.
    struct LevelRef {
        Level* level;
        Price price;
    };

    EventHandler& handler_;

    // Every order slot, live or free. Freed slots get reused, so no allocation per order.
    std::vector<Order> pool_;
    Index freeHead_ = kNone;

    Price base_ = 0; // price of slot 0 in both windows
    Window bids_;
    Window asks_;

    // Prices outside the window. Rare, so a map is fine here.
    std::map<Price, Level, std::greater<Price>> farBids_;
    std::map<Price, Level> farAsks_;

    // Every open order by id -> its slot in pool_.
    detail::IdIndex orders_;

    Result validate(OrderId id, Quantity quantity) const;
    Quantity match(OrderId takerId, Side takerSide, std::optional<Price> limit, Quantity remaining);
    void rest(OrderId id, Side side, Price price, Quantity quantity);

    // levels
    bool inWindow(Price price) const;
    int slotOf(Price price) const;
    void recentre(Price price);
    Window& window(Side side);
    const Window& window(Side side) const;
    std::optional<LevelRef> bestLevel(Side side);
    Level& levelAt(Side side, Price price); // the level must exist
    const Level* findLevel(Side side, Price price) const;
    void markUsed(Side side, int slot);
    void removeIfEmpty(Side side, Price price, const Level& level);

    // orders and queues
    Index allocate();
    void release(Index index);
    void pushBack(Level& level, Index index);
    void unlink(Level& level, Index index);
};

} // namespace lob
