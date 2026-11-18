#include "lob/order_book.hpp"

namespace lob {

OrderBook::OrderBook(EventHandler& handler) : handler_(handler) {
    (void)handler_; // remove once matching calls handler_.onTrade()
}

Result OrderBook::addLimit(OrderId id, Side side, Price price, Quantity quantity, TimeInForce tif) {
    if (quantity == 0) {
        return Result::InvalidQuantity;
    }
    if (orders_.contains(id)) {
        return Result::DuplicateOrderId;
    }

    // TODO: match against the other side first (step 3)

    if (tif == TimeInForce::GoodTillCancel) {
        rest(id, side, price, quantity);
    }
    return Result::Ok;
}

void OrderBook::rest(OrderId id, Side side, Price price, Quantity quantity) {
    OrderList& level = (side == Side::Buy) ? bids_[price] : asks_[price];
    level.push_back(Order{id, side, price, quantity});
    orders_[id] = std::prev(level.end());
}

Quantity OrderBook::levelQuantity(const OrderList& level) {
    Quantity total = 0;
    for (const Order& order : level) {
        total += order.quantity;
    }
    return total;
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
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::bestAsk() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

Quantity OrderBook::volumeAt(Side side, Price price) const {
    auto volumeIn = [price](const auto& levels) -> Quantity {
        auto it = levels.find(price);
        if (it == levels.end()) {
            return 0;
        }
        return levelQuantity(it->second);
    };
    return side == Side::Buy ? volumeIn(bids_) : volumeIn(asks_);
}

std::optional<Quantity> OrderBook::openQuantity(OrderId id) const {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::nullopt;
    }
    return it->second->quantity;
}

std::size_t OrderBook::orderCount() const {
    return orders_.size();
}

std::vector<LevelInfo> OrderBook::depth(Side side, std::size_t maxLevels) const {
    std::vector<LevelInfo> result;
    auto collect = [&](const auto& levels) {
        for (const auto& [price, level] : levels) {
            if (result.size() == maxLevels) {
                break;
            }
            result.push_back(LevelInfo{price, levelQuantity(level), level.size()});
        }
    };
    if (side == Side::Buy) {
        collect(bids_);
    } else {
        collect(asks_);
    }
    return result;
}

} // namespace lob