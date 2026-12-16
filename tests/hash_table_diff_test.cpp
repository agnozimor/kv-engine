// Differential test: run the same random operations against kv::HashTable and
// std::unordered_map (the "model", which we trust) and check they always agree.
#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>
#include <unordered_map>

#include "kv/hash_table.h"

namespace {

class HashTableDiff : public ::testing::TestWithParam<std::uint64_t> {};

void expect_same_contents(const kv::HashTable& t,
                          const std::unordered_map<std::string, std::string>& model, int op) {
    ASSERT_EQ(t.size(), model.size()) << "op " << op;
    std::size_t visited = 0;
    t.for_each([&](std::string_view k, std::string_view v) {
        ++visited;
        auto it = model.find(std::string(k));
        ASSERT_NE(it, model.end()) << "extra key at op " << op;
        ASSERT_EQ(it->second, v) << "op " << op;
    });
    ASSERT_EQ(visited, model.size()) << "op " << op;
}

TEST_P(HashTableDiff, MatchesUnorderedMap) {
    constexpr int kOps = 100'000;
    constexpr int kKeySpace = 2'000;  // small, so overwrites and deletes hit real keys
    std::mt19937_64 rng(GetParam());
    std::uniform_int_distribution<int> key_dist(0, kKeySpace - 1);
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int> len_dist(0, 40);

    kv::HashTable t;
    std::unordered_map<std::string, std::string> model;

    for (int op = 0; op < kOps; ++op) {
        std::string key = "k" + std::to_string(key_dist(rng));
        if (key_dist(rng) % 50 == 0) {
            key.push_back('\0');  // occasionally a key with an embedded NUL
        }
        const int kind = op_dist(rng);
        if (kind < 45) {  // put
            std::string value(static_cast<std::size_t>(len_dist(rng)), '\0');
            for (char& c : value) {
                c = static_cast<char>(rng());
            }
            const bool is_new = !model.contains(key);
            model[key] = value;
            ASSERT_EQ(t.put(key, std::move(value)), is_new) << "op " << op;
        } else if (kind < 75) {  // get
            const std::string* got = t.get(key);
            auto it = model.find(key);
            ASSERT_EQ(got != nullptr, it != model.end()) << "op " << op;
            if (got != nullptr) {
                ASSERT_EQ(*got, it->second) << "op " << op;
            }
        } else {  // erase
            ASSERT_EQ(t.erase(key), model.erase(key) > 0) << "op " << op;
        }
        ASSERT_EQ(t.size(), model.size()) << "op " << op;
        // A full comparison after every op would be O(n^2); every 1000 is enough
        // to catch corruption close to where it happens.
        if (op % 1000 == 0) {
            expect_same_contents(t, model, op);
        }
    }
    expect_same_contents(t, model, kOps);
}

INSTANTIATE_TEST_SUITE_P(FiveSeeds, HashTableDiff, ::testing::Values(1, 2, 3, 4, 5));

}  // namespace
