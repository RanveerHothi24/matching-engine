#include "lob/fast_order_book.hpp"

#include <algorithm>

namespace lob {

namespace {

// room for this many resting orders before the pool has to grow
constexpr std::size_t kInitialSlots = 16'384;

} // namespace

FastOrderBook::FastOrderBook(EventHandler& handler) : handler_(handler) {
    pool_.reserve(kInitialSlots);
}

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

    const Index index = found->second;
    const Order& order = pool_[index];

    auto removeFrom = [&](auto& levels) {
        auto levelIt = levels.find(order.price);
        unlink(levelIt->second, index);
        if (levelIt->second.head == kNone) {
            levels.erase(levelIt);
        }
    };

    if (order.side == Side::Buy) {
        removeFrom(bids_);
    } else {
        removeFrom(asks_);
    }
    orders_.erase(found);
    release(index); // last, order is a stale slot after this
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

    Order& order = pool_[found->second];

    // same price and not bigger: change in place, keeps queue position
    if (newPrice == order.price && newQuantity <= order.quantity) {
        order.quantity = newQuantity;
        return Result::Ok;
    }

    // anything else goes to the back of the queue
    const Side side = order.side; // copy, cancel() frees the slot and addLimit() can grow the pool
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

        Level& level = levelIt->second;
        while (remaining > 0 && level.head != kNone) {
            const Index makerIndex = level.head;
            Order& maker = pool_[makerIndex];
            const Quantity fill = std::min(remaining, maker.quantity);

            handler_.onTrade(Trade{maker.id, takerId, takerSide, levelPrice, fill});
            remaining -= fill;
            maker.quantity -= fill;

            if (maker.quantity == 0) {
                orders_.erase(maker.id);
                unlink(level, makerIndex);
                release(makerIndex); // maker is a stale slot after this
            }
        }

        if (level.head == kNone) {
            levels.erase(levelIt);
        }
    }
    return remaining;
}

void FastOrderBook::rest(OrderId id, Side side, Price price, Quantity quantity) {
    const Index index = allocate(); // can grow pool_, so no references into it before this

    Order& order = pool_[index];
    order.id = id;
    order.price = price;
    order.quantity = quantity;
    order.side = side;

    Level& level = (side == Side::Buy) ? bids_[price] : asks_[price];
    pushBack(level, index);
    orders_[id] = index;
}

FastOrderBook::Index FastOrderBook::allocate() {
    if (freeHead_ != kNone) {
        const Index index = freeHead_;
        freeHead_ = pool_[index].next;
        return index;
    }
    // every slot's in use, so grow; rare once the book has warmed up
    pool_.push_back(Order{});
    return static_cast<Index>(pool_.size() - 1);
}

void FastOrderBook::release(Index index) {
    pool_[index].next = freeHead_;
    freeHead_ = index;
}

void FastOrderBook::pushBack(Level& level, Index index) {
    Order& order = pool_[index];
    order.prev = level.tail;
    order.next = kNone;
    if (level.tail != kNone) {
        pool_[level.tail].next = index;
    } else {
        level.head = index;
    }
    level.tail = index;
}

void FastOrderBook::unlink(Level& level, Index index) {
    const Order& order = pool_[index];
    if (order.prev != kNone) {
        pool_[order.prev].next = order.next;
    } else {
        level.head = order.next;
    }
    if (order.next != kNone) {
        pool_[order.next].prev = order.prev;
    } else {
        level.tail = order.prev;
    }
}

Quantity FastOrderBook::levelQuantity(const Level& level) const {
    Quantity total = 0;
    for (Index i = level.head; i != kNone; i = pool_[i].next) {
        total += pool_[i].quantity;
    }
    return total;
}

std::size_t FastOrderBook::levelSize(const Level& level) const {
    std::size_t count = 0;
    for (Index i = level.head; i != kNone; i = pool_[i].next) {
        ++count;
    }
    return count;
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
    auto volumeIn = [&](const auto& levels) -> Quantity {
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
    return pool_[it->second].quantity;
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
            result.push_back(LevelInfo{price, levelQuantity(level), levelSize(level)});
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
