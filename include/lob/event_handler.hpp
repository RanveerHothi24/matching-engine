#pragma once

#include "lob/types.hpp"

namespace lob {

// Callback for book events. Trades come through in the order they happen
// (best price first, then oldest order first).
class EventHandler {
public:
    virtual ~EventHandler() = default;
    virtual void onTrade(const Trade& trade) = 0;
};

} // namespace lob
