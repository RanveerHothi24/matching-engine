#include "order_flow.hpp"

#include <optional>
#include <random>

#include "lob/order_book.hpp"

namespace bench {

namespace {

struct LiveOrder {
    lob::OrderId id;
    lob::Side side;
};

struct IgnoreTrades final : lob::EventHandler {
    void onTrade(const lob::Trade&) override {}
};

} // namespace

std::vector<Message> generateFlow(const FlowConfig& config) {
    std::mt19937_64 rng(config.seed);
    std::uniform_int_distribution<int> percentDist(0, 99);
    std::uniform_int_distribution<int> coinDist(0, 1);
    std::uniform_int_distribution<lob::Quantity> qtyDist(1, 100);
    std::geometric_distribution<int> depthDist(0.15); // mostly near the top, long tail

    auto percent = [&] { return percentDist(rng); };
    auto randomSide = [&] { return coinDist(rng) == 0 ? lob::Side::Buy : lob::Side::Sell; };

    lob::Price mid = config.startMid;

    // resting price: bids below mid, asks above, so the spread is at least 2 ticks
    auto passivePrice = [&](lob::Side side) {
        const lob::Price offset = 1 + depthDist(rng);
        return side == lob::Side::Buy ? mid - offset : mid + offset;
    };
    // crosses the spread, can sweep a few levels
    auto aggressivePrice = [&](lob::Side side) {
        const lob::Price offset = 1 + depthDist(rng) % 5;
        return side == lob::Side::Buy ? mid + offset : mid - offset;
    };

    std::vector<Message> flow;
    flow.reserve(config.count);

    // I replay every message into a book while generating, so cancels and modifies
    // only ever target orders that are actually still resting
    IgnoreTrades ignore;
    lob::OrderBook book(ignore);
    std::vector<LiveOrder> live;
    lob::OrderId nextId = 1;

    // random live order, dropping any that have filled since they were added
    auto pickLive = [&]() -> std::optional<std::size_t> {
        while (!live.empty()) {
            std::uniform_int_distribution<std::size_t> pick(0, live.size() - 1);
            const std::size_t index = pick(rng);
            if (book.openQuantity(live[index].id)) {
                return index;
            }
            live[index] = live.back();
            live.pop_back();
        }
        return std::nullopt;
    };

    const int cancelUpTo = config.limitPct + config.cancelPct;
    const int modifyUpTo = cancelUpTo + config.modifyPct;

    for (std::size_t i = 0; i < config.count; ++i) {
        if (percent() == 0) {
            mid += coinDist(rng) == 0 ? -1 : 1; // slow random walk
        }

        int roll = percent();
        if (roll >= config.limitPct && roll < cancelUpTo && live.size() < config.targetResting) {
            roll = 0; // book's too thin, add instead of cancelling
        }

        std::optional<std::size_t> target;
        if (roll >= config.limitPct && roll < modifyUpTo) {
            target = pickLive();
        }

        if (roll < config.limitPct || (roll < modifyUpTo && !target)) {
            const lob::Side side = randomSide();
            const bool marketable = percent() < config.marketablePct;
            const lob::TimeInForce tif = percent() < config.iocPct
                                             ? lob::TimeInForce::ImmediateOrCancel
                                             : lob::TimeInForce::GoodTillCancel;
            const lob::Price price = marketable ? aggressivePrice(side) : passivePrice(side);
            const lob::OrderId id = nextId++;

            flow.push_back({MsgType::Limit, id, side, price, qtyDist(rng), tif});
            book.addLimit(id, side, price, flow.back().quantity, tif);
            if (book.openQuantity(id)) {
                live.push_back({id, side});
            }
        } else if (roll < cancelUpTo) {
            const LiveOrder order = live[*target];
            live[*target] = live.back(); // swap and pop, order doesn't matter here
            live.pop_back();

            flow.push_back(
                {MsgType::Cancel, order.id, order.side, 0, 0, lob::TimeInForce::GoodTillCancel});
            book.cancel(order.id);
        } else if (roll < modifyUpTo) {
            const LiveOrder order = live[*target];
            const lob::Price price = passivePrice(order.side);

            flow.push_back({MsgType::Modify, order.id, order.side, price, qtyDist(rng),
                            lob::TimeInForce::GoodTillCancel});
            book.modify(order.id, price, flow.back().quantity);
        } else {
            const lob::Side side = randomSide();
            const lob::OrderId id = nextId++;

            flow.push_back(
                {MsgType::Market, id, side, 0, qtyDist(rng), lob::TimeInForce::ImmediateOrCancel});
            book.addMarket(id, side, flow.back().quantity);
        }
    }
    return flow;
}

} // namespace bench
