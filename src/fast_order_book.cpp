#include "lob/fast_order_book.hpp"

#include <algorithm>

namespace lob {

FastOrderBook::FastOrderBook(EventHandler& handler) : handler_(handler) {}

Result FastOrderBook::addLimit(OrderId id, Side side, Price price, Quantity quantity,
                               TimeInForce tif) {
    if (Result result = validate(id, quantity); result != Result::Ok) {
        return result;
    }

    Quantity remaining = matchIncoming(id, side, price, quantity);

    if (remaining > 0 && tif == TimeInForce::GoodTillCancel) {
        rest(id, side, price, remaining);
    }
    return Result::Ok;
}

Result FastOrderBook::addMarket(OrderId id, Side side, Quantity quantity) {
    if (Result result = validate(id, quantity); result != Result::Ok) {
        return result;
    }

    // no limit, and whatever's left just gets dropped
    matchIncoming(id, side, std::nullopt, quantity);
    return Result::Ok;
}

Result FastOrderBook::cancel(OrderId id) {
    auto found = orders_.find(id);
    if (found == orders_.end()) {
        return Result::UnknownOrderId;
    }

    OrderList::iterator orderIt = found->second;
    const Price price = orderIt->price; // read before erasing, orderIt is dead after

    auto removeFrom = [&](auto& levels) {
        auto levelIt = levels.find(price);
        levelIt->second.erase(orderIt);
        if (levelIt->second.empty()) {
            levels.erase(levelIt);
        }
    };

    if (orderIt->side == Side::Buy) {
        removeFrom(bids_);
    } else {
        removeFrom(asks_);
    }
    orders_.erase(found);
    return Result::Ok;
}

Result FastOrderBook::modify(OrderId id, Price newPrice, Quantity newQuantity) {
    auto found = orders_.find(id);
    if (found == orders_.end()) {
        return Result::UnknownOrderId;
    }
    if (newQuantity == 0) {
        return Result::InvalidQuantity;
    }

    Order& order = *found->second;

    // same price and not bigger: change in place, keeps queue position
    if (newPrice == order.price && newQuantity <= order.quantity) {
        order.quantity = newQuantity;
        return Result::Ok;
    }

    // anything else goes to the back of the queue
    const Side side = order.side; // copy, cancel() destroys order
    cancel(id);
    return addLimit(id, side, newPrice, newQuantity);
}

Result FastOrderBook::validate(OrderId id, Quantity quantity) const {
    if (quantity == 0) {
        return Result::InvalidQuantity;
    }
    if (orders_.contains(id)) {
        return Result::DuplicateOrderId;
    }
    return Result::Ok;
}

Quantity FastOrderBook::matchIncoming(OrderId id, Side side, std::optional<Price> limit,
                                      Quantity quantity) {
    if (side == Side::Buy) {
        return match(asks_, id, side, limit, quantity);
    }
    return match(bids_, id, side, limit, quantity);
}

template <typename Levels>
Quantity FastOrderBook::match(Levels& levels, OrderId takerId, Side takerSide,
                              std::optional<Price> limit, Quantity remaining) {
    while (remaining > 0 && !levels.empty()) {
        auto levelIt = levels.begin();
        const Price levelPrice = levelIt->first;

        if (limit) {
            const bool crosses =
                takerSide == Side::Buy ? levelPrice <= *limit : levelPrice >= *limit;
            if (!crosses) {
                break;
            }
        }

        OrderList& level = levelIt->second;
        while (remaining > 0 && !level.empty()) {
            Order& maker = level.front();
            const Quantity fill = std::min(remaining, maker.quantity);

            handler_.onTrade(Trade{maker.id, takerId, takerSide, levelPrice, fill});
            remaining -= fill;
            maker.quantity -= fill;

            if (maker.quantity == 0) {
                orders_.erase(maker.id); // before pop_front, maker dangles after
                level.pop_front();
            }
        }

        if (level.empty()) {
            levels.erase(levelIt);
        }
    }
    return remaining;
}

void FastOrderBook::rest(OrderId id, Side side, Price price, Quantity quantity) {
    OrderList& level = (side == Side::Buy) ? bids_[price] : asks_[price];
    level.push_back(Order{id, side, price, quantity});
    orders_[id] = std::prev(level.end());
}

Quantity FastOrderBook::levelQuantity(const OrderList& level) {
    Quantity total = 0;
    for (const Order& order : level) {
        total += order.quantity;
    }
    return total;
}

std::optional<Price> FastOrderBook::bestBid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<Price> FastOrderBook::bestAsk() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

Quantity FastOrderBook::volumeAt(Side side, Price price) const {
    auto volumeIn = [price](const auto& levels) -> Quantity {
        auto it = levels.find(price);
        if (it == levels.end()) {
            return 0;
        }
        return levelQuantity(it->second);
    };
    return side == Side::Buy ? volumeIn(bids_) : volumeIn(asks_);
}

std::optional<Quantity> FastOrderBook::openQuantity(OrderId id) const {
    auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::nullopt;
    }
    return it->second->quantity;
}

std::size_t FastOrderBook::orderCount() const {
    return orders_.size();
}

std::vector<LevelInfo> FastOrderBook::depth(Side side, std::size_t maxLevels) const {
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
