#pragma once

#include <gtest/gtest.h>

#include "kv/engine.h"

// Every engine variant; typed test suites run each of their tests on all of them.
using AllEngines =
    ::testing::Types<kv::Engine, kv::SharedEngine, kv::ShardedEngine<16>, kv::ShardedEngine<64>,
                     kv::ShardedMutexEngine<16>, kv::ShardedMutexEngine<64>>;
