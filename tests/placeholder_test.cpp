#include <gtest/gtest.h>

#include "kv/version.h"

TEST(Placeholder, VersionIsSet) { EXPECT_EQ(kv::kVersion, "0.1.0"); }