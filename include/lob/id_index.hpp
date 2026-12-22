#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace lob::detail {

// Hash map from order id to a 32-bit slot number, for FastOrderBook.
//
// Open addressing with linear probing: every entry lives in one flat array, so a lookup
// usually touches a single cache line and nothing allocates unless the table has to grow.
// Erase shifts later entries of the same run back into the gap instead of leaving
// tombstones, so probe runs never fill up with dead slots.
class IdIndex {
public:
    using Key = std::uint64_t;
    using Value = std::uint32_t;
    static constexpr Value kEmpty = std::numeric_limits<Value>::max(); // never a real value

    explicit IdIndex(std::size_t capacity = std::size_t{1} << 15) {
        rebuild(std::bit_ceil(std::max<std::size_t>(capacity, 16)));
    }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    std::size_t capacity() const { return slots_.size(); }

    // kEmpty if the key isn't there
    Value find(Key key) const {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            const Slot& slot = slots_[i];
            if (slot.value == kEmpty) {
                return kEmpty;
            }
            if (slot.key == key) {
                return slot.value;
            }
        }
    }

    bool contains(Key key) const { return find(key) != kEmpty; }

    // key must not be there already, value must not be kEmpty
    void insert(Key key, Value value) {
        if ((size_ + 1) * 2 > slots_.size()) {
            rebuild(slots_.size() * 2); // keep it at most half full, so runs stay short
        }
        place(key, value);
        ++size_;
    }

    // false if the key wasn't there
    bool erase(Key key) {
        std::size_t gap = home(key);
        while (true) {
            if (slots_[gap].value == kEmpty) {
                return false;
            }
            if (slots_[gap].key == key) {
                break;
            }
            gap = (gap + 1) & mask_;
        }

        // Walk the rest of the run. An entry can move back into the gap unless its home
        // slot is after the gap (then moving it would put it before its home, where
        // find() would never look).
        for (std::size_t j = (gap + 1) & mask_; slots_[j].value != kEmpty; j = (j + 1) & mask_) {
            const std::size_t k = home(slots_[j].key);
            const bool homeAfterGap = gap <= j ? (gap < k && k <= j) : (gap < k || k <= j);
            if (!homeAfterGap) {
                slots_[gap] = slots_[j];
                gap = j;
            }
        }
        slots_[gap].value = kEmpty;
        --size_;
        return true;
    }

private:
    struct Slot {
        Key key = 0;
        Value value = kEmpty;
    };

    // Fibonacci hashing: multiply by 2^64 / golden ratio, keep the top bits.
    // Spreads sequential ids evenly, which is what order ids usually are.
    std::size_t home(Key key) const {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> shift_);
    }

    void place(Key key, Value value) {
        std::size_t i = home(key);
        while (slots_[i].value != kEmpty) {
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{key, value};
    }

    void rebuild(std::size_t capacity) {
        std::vector<Slot> old = std::move(slots_);
        slots_.assign(capacity, Slot{});
        mask_ = capacity - 1;
        shift_ = 64 - std::countr_zero(capacity);
        for (const Slot& slot : old) {
            if (slot.value != kEmpty) {
                place(slot.key, slot.value);
            }
        }
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;
    int shift_ = 64;
    std::size_t size_ = 0;
};

} // namespace lob::detail
