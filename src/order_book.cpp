#include "lob/order_book.hpp"

namespace lob {

// Stubs so everything builds. Filling these in for M1.

OrderBook::OrderBook(EventHandler& handler) : handler_(handler) {
    (void)handler_; // clang warns about an unused field otherwise, remove once matching is in
}

Result OrderBook::addLimit(OrderId /*id*/, Side /*side*/, Price /*price*/, Quantity /*quantity*/,
                           TimeInForce /*tif*/) {
    return Result::Ok; // TODO
}

Result OrderBook::addMarket(OrderId /*id*/, Side /*side*/, Quantity /*quantity*/) {
    return Result::Ok; // TODO
}

Result OrderBook::cancel(OrderId /*id*/) {
    return Result::UnknownOrderId; // TODO
}

Result OrderBook::modify(OrderId /*id*/, Price /*newPrice*/, Quantity /*newQuantity*/) {
    return Result::UnknownOrderId; // TODO
}

std::optional<Price> OrderBook::bestBid() const {
    return std::nullopt; // TODO
}

std::optional<Price> OrderBook::bestAsk() const {
    return std::nullopt; // TODO
}

Quantity OrderBook::volumeAt(Side /*side*/, Price /*price*/) const {
    return 0; // TODO
}

std::optional<Quantity> OrderBook::openQuantity(OrderId /*id*/) const {
    return std::nullopt; // TODO
}

std::size_t OrderBook::orderCount() const {
    return 0; // TODO
}

std::vector<LevelInfo> OrderBook::depth(Side /*side*/, std::size_t /*maxLevels*/) const {
    return {}; // TODO
}

} // namespace lob
