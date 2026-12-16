#include <gtest/gtest.h>

#include <string>

#include "kv/engine.h"
#include "kv/version.h"

namespace {

// Every API test runs against both lock variants.
template <class E>
class EngineApi : public ::testing::Test {};
using EngineTypes = ::testing::Types<kv::Engine, kv::SharedEngine>;
TYPED_TEST_SUITE(EngineApi, EngineTypes);

TEST(Version, IsSet) { EXPECT_EQ(kv::kVersion, "0.1.0"); }

TYPED_TEST(EngineApi, EmptyEngine) {
    TypeParam e;
    EXPECT_EQ(e.size(), 0U);
    EXPECT_FALSE(e.get("missing").has_value());
}

TYPED_TEST(EngineApi, PutThenGet) {
    TypeParam e;
    e.put("a", "1");
    EXPECT_EQ(e.get("a"), "1");
    EXPECT_EQ(e.size(), 1U);
}

TYPED_TEST(EngineApi, OverwriteKeepsSize) {
    TypeParam e;
    e.put("a", "1");
    e.put("a", "2");
    EXPECT_EQ(e.get("a"), "2");
    EXPECT_EQ(e.size(), 1U);
}

TYPED_TEST(EngineApi, RemoveExistingAndMissing) {
    TypeParam e;
    e.put("a", "1");
    EXPECT_TRUE(e.remove("a"));
    EXPECT_FALSE(e.get("a").has_value());
    EXPECT_FALSE(e.remove("a"));
    EXPECT_EQ(e.size(), 0U);
}

TYPED_TEST(EngineApi, EmptyKeyAndValue) {
    TypeParam e;
    e.put("", "");
    ASSERT_TRUE(e.get("").has_value());
    EXPECT_EQ(e.get(""), "");
}

TYPED_TEST(EngineApi, BinaryBytesWithNul) {
    TypeParam e;
    const std::string key("k\0ey", 4);
    const std::string val("v\0\xff", 3);
    e.put(key, val);
    EXPECT_EQ(e.get(key), val);
    EXPECT_FALSE(e.get("k").has_value());  // must not stop at '\0'
}

TYPED_TEST(EngineApi, ResultOutlivesLaterWrites) {
    TypeParam e;
    e.put("a", "old");
    auto v = e.get("a");
    e.put("a", "new");
    EXPECT_EQ(v, "old");
}

}  // namespace
