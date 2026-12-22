// IdIndex checked against std::unordered_map. The tricky part is erase, which moves
// other entries around, so these tests lean on erasing a lot.

#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>

#include "lob/id_index.hpp"

namespace {

using lob::detail::IdIndex;

TEST(IdIndex, FindInsertErase) {
    IdIndex index(16);
    EXPECT_EQ(index.find(7), IdIndex::kEmpty);
    EXPECT_FALSE(index.erase(7));

    index.insert(7, 70);
    index.insert(8, 80);
    EXPECT_EQ(index.find(7), 70u);
    EXPECT_EQ(index.find(8), 80u);
    EXPECT_EQ(index.size(), 2u);

    EXPECT_TRUE(index.erase(7));
    EXPECT_EQ(index.find(7), IdIndex::kEmpty);
    EXPECT_EQ(index.find(8), 80u);
    EXPECT_EQ(index.size(), 1u);
}

TEST(IdIndex, GrowsAndKeepsEverything) {
    IdIndex index(16);
    for (std::uint64_t id = 1; id <= 10'000; ++id) {
        index.insert(id, static_cast<IdIndex::Value>(id * 3));
    }
    EXPECT_GE(index.capacity(), 20'000u);
    for (std::uint64_t id = 1; id <= 10'000; ++id) {
        ASSERT_EQ(index.find(id), id * 3) << "id " << id;
    }
}

// Keys whose hash lands in the last 1/64 of the table at every table size, so they pile
// into long runs that wrap round from the end of the array to the start.
std::vector<std::uint64_t> clashingKeys(std::size_t count) {
    std::vector<std::uint64_t> keys;
    for (std::uint64_t k = 1; keys.size() < count; ++k) {
        if ((k * 0x9E3779B97F4A7C15ULL) >> 58 == 63) {
            keys.push_back(k);
        }
    }
    return keys;
}

// Random inserts, erases and lookups, compared with std::unordered_map after each one.
void compareWithStd(std::uint64_t seed, bool clashing, std::size_t keySpace, int steps) {
    std::mt19937_64 rng(seed);
    IdIndex index(16); // small, so it grows a lot
    std::unordered_map<std::uint64_t, IdIndex::Value> expected;
    std::vector<std::uint64_t> keys;
    const std::vector<std::uint64_t> pool = clashingKeys(keySpace + 1);

    auto randomKey = [&] {
        const auto k = std::uniform_int_distribution<std::size_t>(0, keySpace)(rng);
        return clashing ? pool[k] : static_cast<std::uint64_t>(k);
    };

    for (int i = 0; i < steps; ++i) {
        const int roll = std::uniform_int_distribution<int>(0, 9)(rng);
        const std::uint64_t key = randomKey();
        if (roll < 4) {
            if (!expected.contains(key)) {
                const auto value = static_cast<IdIndex::Value>(i);
                index.insert(key, value);
                expected[key] = value;
                keys.push_back(key);
            }
        } else if (roll < 8) {
            ASSERT_EQ(index.erase(key), expected.erase(key) == 1) << "step " << i;
        } else {
            const auto it = expected.find(key);
            ASSERT_EQ(index.find(key), it == expected.end() ? IdIndex::kEmpty : it->second)
                << "step " << i;
        }
        ASSERT_EQ(index.size(), expected.size()) << "step " << i;

        // now and then check every key ever inserted, present or not
        if (i % 10'000 == 0) {
            for (const std::uint64_t k : keys) {
                const auto it = expected.find(k);
                ASSERT_EQ(index.find(k), it == expected.end() ? IdIndex::kEmpty : it->second)
                    << "step " << i << ", key " << k;
            }
        }
    }
}

TEST(IdIndex, MatchesStdUnorderedMap) {
    compareWithStd(1, false, 3'000, 200'000);
}

TEST(IdIndex, MatchesStdUnorderedMapWithClashingKeys) {
    // fewer keys: they all share one corner of the table, so every probe walks a long run
    compareWithStd(2, true, 400, 100'000);
}

} // namespace
