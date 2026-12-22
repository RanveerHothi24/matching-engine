#include "lob/fast_order_book.hpp"

#include <algorithm>
#include <bit>

namespace lob {

namespace {

// room for this many resting orders before the pool has to grow
constexpr std::size_t kInitialSlots = 16'384;

// Highest set bit at or below `from`, or -1. Checks 64 slots per step.
template <std::size_t N> int highestAtOrBelow(const std::array<std::uint64_t, N>& bits, int from) {
    if (from < 0) {
        return -1;
    }
    int word = from >> 6;
    std::uint64_t w = bits[static_cast<std::size_t>(word)] & (~0ULL >> (63 - (from & 63)));
    while (true) {
        if (w != 0) {
            return (word << 6) + 63 - std::countl_zero(w);
        }
        if (--word < 0) {
            return -1;
        }
        w = bits[static_cast<std::size_t>(word)];
    }
}

// Lowest set bit at or above `from`, or -1.
template <std::size_t N> int lowestAtOrAbove(const std::array<std::uint64_t, N>& bits, int from) {
    constexpr int kSlots = static_cast<int>(N * 64);
    if (from >= kSlots) {
        return -1;
    }
    int word = from >> 6;
    std::uint64_t w = bits[static_cast<std::size_t>(word)] & (~0ULL << (from & 63));
    while (true) {
        if (w != 0) {
            return (word << 6) + std::countr_zero(w);
        }
        if (++word >= static_cast<int>(N)) {
            return -1;
        }
        w = bits[static_cast<std::size_t>(word)];
    }
}

Side opposite(Side side) {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

} // namespace

FastOrderBook::FastOrderBook(EventHandler& handler) : handler_(handler) {
    pool_.reserve(kInitialSlots);
}

Result FastOrderBook::addLimit(OrderId id, Side side, Price price, Quantity quantity,
                               TimeInForce tif) {
    if (Result result = validate(id, quantity); result != Result::Ok) {
        return result;
    }

    Quantity remaining = match(id, side, price, quantity);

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
    match(id, side, std::nullopt, quantity);
    return Result::Ok;
}

Result FastOrderBook::cancel(OrderId id) {
    auto found = orders_.find(id);
    if (found == orders_.end()) {
        return Result::UnknownOrderId;
    }

    const Index index = found->second;
    const Side side = pool_[index].side;
    const Price price = pool_[index].price;

    Level& level = levelAt(side, price);
    unlink(level, index);
    removeIfEmpty(side, price, level);

    orders_.erase(found);
    release(index); // last, the slot can be reused after this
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

Quantity FastOrderBook::match(OrderId takerId, Side takerSide, std::optional<Price> limit,
                              Quantity remaining) {
    const Side makerSide = opposite(takerSide);

    while (remaining > 0) {
        const std::optional<LevelRef> best = bestLevel(makerSide);
        if (!best) {
            break;
        }
        const Price levelPrice = best->price;

        if (limit) {
            const bool crosses =
                takerSide == Side::Buy ? levelPrice <= *limit : levelPrice >= *limit;
            if (!crosses) {
                break;
            }
        }

        Level& level = *best->level;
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

        removeIfEmpty(makerSide, levelPrice, level);
    }
    return remaining;
}

void FastOrderBook::rest(OrderId id, Side side, Price price, Quantity quantity) {
    if (orders_.empty()) {
        recentre(price); // nothing resting anywhere, so the windows are empty and free to move
    }

    const Index index = allocate(); // can grow pool_, so no references into it before this
    Order& order = pool_[index];
    order.id = id;
    order.price = price;
    order.quantity = quantity;
    order.side = side;

    if (inWindow(price)) {
        const int slot = slotOf(price);
        Level& level = window(side).levels[static_cast<std::size_t>(slot)];
        if (level.head == kNone) {
            markUsed(side, slot);
        }
        pushBack(level, index);
    } else {
        Level& level = side == Side::Buy ? farBids_[price] : farAsks_[price];
        pushBack(level, index);
    }
    orders_[id] = index;
}

bool FastOrderBook::inWindow(Price price) const {
    // unsigned maths so a price far below base_ wraps to a huge number instead of overflowing
    return static_cast<std::uint64_t>(price) - static_cast<std::uint64_t>(base_) < kWindow;
}

int FastOrderBook::slotOf(Price price) const {
    return static_cast<int>(price - base_);
}

void FastOrderBook::recentre(Price price) {
    constexpr Price half = kWindow / 2;
    constexpr Price lowest = std::numeric_limits<Price>::min();
    base_ = price >= lowest + half ? price - half : lowest;
}

FastOrderBook::Window& FastOrderBook::window(Side side) {
    return side == Side::Buy ? bids_ : asks_;
}

const FastOrderBook::Window& FastOrderBook::window(Side side) const {
    return side == Side::Buy ? bids_ : asks_;
}

std::optional<FastOrderBook::LevelRef> FastOrderBook::bestLevel(Side side) {
    Window& w = window(side);
    std::optional<LevelRef> near;
    if (w.best != kNoLevel) {
        near = LevelRef{&w.levels[static_cast<std::size_t>(w.best)], base_ + w.best};
    }

    // the far map's best might beat the window's, e.g. a bid priced above the whole window
    auto pick = [&](auto& far, auto better) -> std::optional<LevelRef> {
        if (far.empty()) {
            return near;
        }
        auto it = far.begin();
        if (!near || better(it->first, near->price)) {
            return LevelRef{&it->second, it->first};
        }
        return near;
    };
    if (side == Side::Buy) {
        return pick(farBids_, [](Price a, Price b) { return a > b; });
    }
    return pick(farAsks_, [](Price a, Price b) { return a < b; });
}

FastOrderBook::Level& FastOrderBook::levelAt(Side side, Price price) {
    if (inWindow(price)) {
        return window(side).levels[static_cast<std::size_t>(slotOf(price))];
    }
    if (side == Side::Buy) {
        return farBids_.find(price)->second;
    }
    return farAsks_.find(price)->second;
}

const FastOrderBook::Level* FastOrderBook::findLevel(Side side, Price price) const {
    if (inWindow(price)) {
        return &window(side).levels[static_cast<std::size_t>(slotOf(price))];
    }
    auto look = [&](const auto& far) -> const Level* {
        auto it = far.find(price);
        return it == far.end() ? nullptr : &it->second;
    };
    return side == Side::Buy ? look(farBids_) : look(farAsks_);
}

void FastOrderBook::markUsed(Side side, int slot) {
    Window& w = window(side);
    w.used[static_cast<std::size_t>(slot >> 6)] |= 1ULL << (slot & 63);
    const bool better = side == Side::Buy ? slot > w.best : slot < w.best;
    if (w.best == kNoLevel || better) {
        w.best = slot;
    }
}

void FastOrderBook::removeIfEmpty(Side side, Price price, const Level& level) {
    if (level.head != kNone) {
        return;
    }
    if (!inWindow(price)) {
        if (side == Side::Buy) {
            farBids_.erase(price);
        } else {
            farAsks_.erase(price);
        }
        return;
    }
    Window& w = window(side);
    const int slot = slotOf(price);
    w.used[static_cast<std::size_t>(slot >> 6)] &= ~(1ULL << (slot & 63));
    if (slot == w.best) {
        // next best is the nearest used slot on the worse side
        w.best = side == Side::Buy ? highestAtOrBelow(w.used, slot - 1)
                                   : lowestAtOrAbove(w.used, slot + 1);
    }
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
    std::optional<Price> best;
    if (bids_.best != kNoLevel) {
        best = base_ + bids_.best;
    }
    if (!farBids_.empty() && (!best || farBids_.begin()->first > *best)) {
        best = farBids_.begin()->first;
    }
    return best;
}

std::optional<Price> FastOrderBook::bestAsk() const {
    std::optional<Price> best;
    if (asks_.best != kNoLevel) {
        best = base_ + asks_.best;
    }
    if (!farAsks_.empty() && (!best || farAsks_.begin()->first < *best)) {
        best = farAsks_.begin()->first;
    }
    return best;
}

Quantity FastOrderBook::volumeAt(Side side, Price price) const {
    const Level* level = findLevel(side, price);
    return level ? levelQuantity(*level) : 0;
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
    const Window& w = window(side);
    const bool buy = side == Side::Buy;
    int slot = w.best;

    // two sorted runs, window slots and far prices, merged best first
    auto merge = [&](const auto& far) {
        auto it = far.begin();
        while (result.size() < maxLevels) {
            const bool haveSlot = slot != kNoLevel;
            const bool haveFar = it != far.end();
            if (!haveSlot && !haveFar) {
                break;
            }
            const Price slotPrice = base_ + slot;
            const bool slotFirst =
                haveSlot && (!haveFar || (buy ? slotPrice > it->first : slotPrice < it->first));
            if (slotFirst) {
                const Level& level = w.levels[static_cast<std::size_t>(slot)];
                result.push_back(LevelInfo{slotPrice, levelQuantity(level), levelSize(level)});
                slot = buy ? highestAtOrBelow(w.used, slot - 1) : lowestAtOrAbove(w.used, slot + 1);
            } else {
                result.push_back(
                    LevelInfo{it->first, levelQuantity(it->second), levelSize(it->second)});
                ++it;
            }
        }
    };
    if (buy) {
        merge(farBids_);
    } else {
        merge(farAsks_);
    }
    return result;
}

} // namespace lob
