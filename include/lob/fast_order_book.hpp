#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lob/event_handler.hpp"
#include "lob/types.hpp"

namespace lob {

// Optimised book for M3. Same rules and interface as OrderBook, checked against it
// by the typed tests and tests/differential_test.cpp. Starts as a straight copy and
// gets its internals swapped out one step at a time.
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
    struct Order {
        OrderId id;
        Side side;
        Price price;
        Quantity quantity; // open (unfilled) quantity
    };

    // All orders at one price, oldest at the front.
    using OrderList = std::list<Order>;

    EventHandler& handler_;

    // Bids sorted high to low, asks low to high, so begin() is always the best price.
    std::map<Price, OrderList, std::greater<Price>> bids_;
    std::map<Price, OrderList> asks_;

    // Every open order by id, pointing at where it sits inside its level.
    std::unordered_map<OrderId, OrderList::iterator> orders_;

    Result validate(OrderId id, Quantity quantity) const;
    Quantity matchIncoming(OrderId id, Side side, std::optional<Price> limit, Quantity quantity);

    template <typename Levels>
    Quantity match(Levels& levels, OrderId takerId, Side takerSide, std::optional<Price> limit,
                   Quantity remaining);

    void rest(OrderId id, Side side, Price price, Quantity quantity);
    static Quantity levelQuantity(const OrderList& level);
};

} // namespace lob
