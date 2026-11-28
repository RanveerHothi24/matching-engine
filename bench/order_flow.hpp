#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lob/types.hpp"

namespace bench {

enum class MsgType : std::uint8_t { Limit, Market, Cancel, Modify };

struct Message {
    MsgType type;
    lob::OrderId id;
    lob::Side side;
    lob::Price price;
    lob::Quantity quantity;
    lob::TimeInForce tif;
};

// Percentages are of all messages, except marketablePct and iocPct which are of limit orders.
// Whatever's left after limit, cancel and modify is market orders.
struct FlowConfig {
    std::uint64_t seed = 42;
    std::size_t count = 1'000'000;
    lob::Price startMid = 10'000;
    int limitPct = 50;
    int cancelPct = 35;
    int modifyPct = 10;
    int marketablePct = 10;
    int iocPct = 5;
    std::size_t targetResting = 10'000; // cancels only happen once the book is this big
};

std::vector<Message> generateFlow(const FlowConfig& config);

} // namespace bench
