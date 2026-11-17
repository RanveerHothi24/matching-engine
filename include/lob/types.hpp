#pragma once

#include <cstddef>
#include <cstdint>

namespace lob {

using OrderId = std::uint64_t;
using Price = std::int64_t;     // integer ticks, never floating point
using Quantity = std::uint64_t; // number of units (shares, contracts, lots)

enum class Side : std::uint8_t { Buy, Sell };

enum class TimeInForce : std::uint8_t {
    GoodTillCancel,    // any unfilled remainder rests on the book
    ImmediateOrCancel, // any unfilled remainder is discarded
};

enum class Result : std::uint8_t {
    Ok,
    DuplicateOrderId, // an open order already uses this id
    InvalidQuantity,  // quantity of zero
    UnknownOrderId,   // no open order with this id (never existed, filled, or cancelled)
};

// One execution between a resting order (maker) and an incoming order (taker).
struct Trade {
    OrderId makerId;
    OrderId takerId;
    Side takerSide;
    Price price; // always the maker's price
    Quantity quantity;

    friend bool operator==(const Trade&, const Trade&) = default;
};

// Aggregated view of one price level, used by OrderBook::depth().
struct LevelInfo {
    Price price;
    Quantity totalQuantity;
    std::size_t orderCount;

    friend bool operator==(const LevelInfo&, const LevelInfo&) = default;
};

} // namespace lob
