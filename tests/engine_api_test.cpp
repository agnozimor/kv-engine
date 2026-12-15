#include <gtest/gtest.h>

#include <string>

#include "kv/engine.h"
#include "kv/version.h"

namespace {

TEST(Version, IsSet) { EXPECT_EQ(kv::kVersion, "0.1.0"); }

TEST(EngineApi, EmptyEngine) {
    kv::Engine e;
    EXPECT_EQ(e.size(), 0U);
    EXPECT_FALSE(e.get("missing").has_value());
}

TEST(EngineApi, PutThenGet) {
    kv::Engine e;
    e.put("a", "1");
    EXPECT_EQ(e.get("a"), "1");
    EXPECT_EQ(e.size(), 1U);
}

TEST(EngineApi, OverwriteKeepsSize) {
    kv::Engine e;
    e.put("a", "1");
    e.put("a", "2");
    EXPECT_EQ(e.get("a"), "2");
    EXPECT_EQ(e.size(), 1U);
}

TEST(EngineApi, RemoveExistingAndMissing) {
    kv::Engine e;
    e.put("a", "1");
    EXPECT_TRUE(e.remove("a"));
    EXPECT_FALSE(e.get("a").has_value());
    EXPECT_FALSE(e.remove("a"));
    EXPECT_EQ(e.size(), 0U);
}

TEST(EngineApi, EmptyKeyAndValue) {
    kv::Engine e;
    e.put("", "");
    ASSERT_TRUE(e.get("").has_value());
    EXPECT_EQ(e.get(""), "");
}

TEST(EngineApi, BinaryBytesWithNul) {
    kv::Engine e;
    const std::string key("k\0ey", 4);
    const std::string val("v\0\xff", 3);
    e.put(key, val);
    EXPECT_EQ(e.get(key), val);
    EXPECT_FALSE(e.get("k").has_value());  // must not stop at '\0'
}

TEST(EngineApi, ResultOutlivesLaterWrites) {
    kv::Engine e;
    e.put("a", "old");
    auto v = e.get("a");
    e.put("a", "new");
    EXPECT_EQ(v, "old");
}

}  // namespace
