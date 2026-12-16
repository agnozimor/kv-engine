#include "kv/hash_table.h"

#include <gtest/gtest.h>

#include <bit>
#include <map>
#include <string>

namespace {

using kv::HashTable;

TEST(HashTable, EmptyTable) {
    HashTable t;
    EXPECT_EQ(t.size(), 0U);
    EXPECT_EQ(t.get("missing"), nullptr);
}

TEST(HashTable, InsertThenGet) {
    HashTable t;
    EXPECT_TRUE(t.put("a", "1"));
    ASSERT_NE(t.get("a"), nullptr);
    EXPECT_EQ(*t.get("a"), "1");
    EXPECT_EQ(t.size(), 1U);
}

TEST(HashTable, OverwriteKeepsSize) {
    HashTable t;
    EXPECT_TRUE(t.put("a", "1"));
    EXPECT_FALSE(t.put("a", "2"));
    EXPECT_EQ(*t.get("a"), "2");
    EXPECT_EQ(t.size(), 1U);
}

TEST(HashTable, EraseExistingAndMissing) {
    HashTable t;
    t.put("a", "1");
    t.put("b", "2");
    EXPECT_TRUE(t.erase("a"));
    EXPECT_EQ(t.get("a"), nullptr);
    EXPECT_FALSE(t.erase("a"));
    EXPECT_FALSE(t.erase("never-inserted"));
    EXPECT_EQ(t.size(), 1U);
    EXPECT_EQ(*t.get("b"), "2");
}

TEST(HashTable, EmptyKeyAndValue) {
    HashTable t;
    EXPECT_TRUE(t.put("", ""));
    ASSERT_NE(t.get(""), nullptr);
    EXPECT_EQ(*t.get(""), "");
    EXPECT_TRUE(t.erase(""));
    EXPECT_EQ(t.get(""), nullptr);
}

TEST(HashTable, OneMegabyteValue) {
    HashTable t;
    std::string big(1 << 20, 'x');
    big[12345] = 'y';
    t.put("big", big);
    ASSERT_NE(t.get("big"), nullptr);
    EXPECT_EQ(*t.get("big"), big);
}

TEST(HashTable, BinaryBytesWithNul) {
    HashTable t;
    const std::string key("a\0b", 3);
    const std::string val("\0\xff\0", 3);
    t.put(key, val);
    ASSERT_NE(t.get(key), nullptr);
    EXPECT_EQ(*t.get(key), val);
    EXPECT_EQ(t.get("a"), nullptr);  // must not stop at '\0'
    t.put("a", "plain");
    EXPECT_EQ(t.size(), 2U);
    EXPECT_EQ(*t.get(key), val);
}

TEST(HashTable, ValueIsMovedIn) {
    HashTable t;
    std::string v(1000, 'z');  // long enough to live on the heap, not in SSO
    const char* buf = v.data();
    t.put("k", std::move(v));
    // The node now owns the same buffer: no copy happened.
    EXPECT_EQ(t.get("k")->data(), buf);
}

TEST(HashTable, ForEachVisitsEveryEntryOnce) {
    HashTable t;
    std::map<std::string, std::string> expected;
    for (int i = 0; i < 1000; ++i) {
        expected["k" + std::to_string(i)] = "v" + std::to_string(i);
        t.put("k" + std::to_string(i), "v" + std::to_string(i));
    }
    std::map<std::string, std::string> seen;
    t.for_each([&](std::string_view k, std::string_view v) {
        EXPECT_TRUE(seen.emplace(std::string(k), std::string(v)).second) << "visited twice: " << k;
    });
    EXPECT_EQ(seen, expected);
}

TEST(HashTable, MoveTransfersContents) {
    HashTable a;
    a.put("x", "1");
    HashTable b(std::move(a));
    EXPECT_EQ(*b.get("x"), "1");
    HashTable c;
    c.put("y", "2");
    c = std::move(b);
    EXPECT_EQ(c.size(), 1U);
    EXPECT_EQ(*c.get("x"), "1");
    EXPECT_EQ(c.get("y"), nullptr);
}

TEST(HashTable, ResizeKeepsAllKeysReadable) {
    constexpr int kN = 100'000;
    HashTable t;
    for (int i = 0; i < kN; ++i) {
        t.put("key-" + std::to_string(i), "val-" + std::to_string(i));
    }
    EXPECT_EQ(t.size(), static_cast<std::size_t>(kN));
    EXPECT_TRUE(std::has_single_bit(t.bucket_count()));
    EXPECT_LE(t.size() * 4, t.bucket_count() * 3);  // load factor <= 0.75
    for (int i = 0; i < kN; ++i) {
        const std::string* v = t.get("key-" + std::to_string(i));
        ASSERT_NE(v, nullptr) << i;
        ASSERT_EQ(*v, "val-" + std::to_string(i));
    }
}

}  // namespace
