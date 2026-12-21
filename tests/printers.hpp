#pragma once

#include <ostream>

#include "lob/types.hpp"

namespace lob {

// So failed assertions print something readable.
inline std::ostream& operator<<(std::ostream& os, Side side) {
    return os << (side == Side::Buy ? "Buy" : "Sell");
}

inline std::ostream& operator<<(std::ostream& os, Result result) {
    switch (result) {
    case Result::Ok: return os << "Ok";
    case Result::DuplicateOrderId: return os << "DuplicateOrderId";
    case Result::InvalidQuantity: return os << "InvalidQuantity";
    case Result::UnknownOrderId: return os << "UnknownOrderId";
    }
    return os << "Result(?)";
}

inline std::ostream& operator<<(std::ostream& os, const Trade& t) {
    return os << "Trade{maker=" << t.makerId << ", taker=" << t.takerId << ", " << t.takerSide
              << ", price=" << t.price << ", qty=" << t.quantity << "}";
}

inline std::ostream& operator<<(std::ostream& os, const LevelInfo& l) {
    return os << "Level{price=" << l.price << ", qty=" << l.totalQuantity
              << ", orders=" << l.orderCount << "}";
}

} // namespace lob
