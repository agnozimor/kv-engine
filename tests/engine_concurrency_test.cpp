// Multi-threaded tests for every Engine variant. Run them repeatedly
// (--gtest_repeat=50) and under TSan: a race may only show up once in many runs.
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <latch>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "engine_types.h"
#include "kv/engine.h"

namespace {

constexpr int kThreads = 8;

template <class E>
class EngineConcurrency : public ::testing::Test {};
TYPED_TEST_SUITE(EngineConcurrency, AllEngines);

// Each thread owns its own key range, so the final state is fully determined:
// it must equal the union of every thread's private model.
TYPED_TEST(EngineConcurrency, DisjointKeys) {
    constexpr int kOpsPerThread = 5'000;
    constexpr int kKeysPerThread = 500;
    TypeParam engine;
    std::array<std::unordered_map<std::string, std::string>, kThreads> models;
    std::latch start(kThreads);  // release all threads at once to maximise overlap

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            auto& model = models[static_cast<std::size_t>(t)];
            std::mt19937 rng(static_cast<unsigned>(t + 1));
            start.arrive_and_wait();
            for (int i = 0; i < kOpsPerThread; ++i) {
                const std::string key =
                    "t" + std::to_string(t) + "-" + std::to_string(rng() % kKeysPerThread);
                if (rng() % 4 != 0) {
                    const std::string value = std::to_string(i);
                    engine.put(key, value);
                    model[key] = value;
                } else {
                    const bool removed = engine.remove(key);
                    EXPECT_EQ(removed, model.erase(key) > 0);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    std::size_t expected_size = 0;
    for (const auto& model : models) {
        expected_size += model.size();
        for (const auto& [k, v] : model) {
            EXPECT_EQ(engine.get(k), v) << k;
        }
    }
    EXPECT_EQ(engine.size(), expected_size);
}

// All threads fight over the same 100 keys with puts, gets and removes.
// The exact outcome depends on scheduling, so we check what *must* hold:
//  - every value read belongs to the key it was read from and is well-formed;
//  - at the end, each key holds the result of some thread's *last* op on it
//    (a value it put, or absent if it removed), and size() matches.
TYPED_TEST(EngineConcurrency, SharedKeys) {
    constexpr int kOpsPerThread = 5'000;
    constexpr int kKeys = 100;
    TypeParam engine;
    // last[t][k]: thread t's final op on key k. Outer optional = touched at
    // all; inner optional = value put (nullopt means its last op was remove).
    using Last = std::optional<std::optional<std::string>>;
    std::vector<std::vector<Last>> last(kThreads, std::vector<Last>(kKeys));
    std::latch start(kThreads);

    auto key_name = [](int k) { return "key" + std::to_string(k); };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            auto& mine = last[static_cast<std::size_t>(t)];
            std::mt19937 rng(static_cast<unsigned>(100 + t));
            start.arrive_and_wait();
            for (int i = 0; i < kOpsPerThread; ++i) {
                const int k = static_cast<int>(rng() % kKeys);
                const std::string key = key_name(k);
                const unsigned kind = rng() % 10;
                if (kind < 5) {
                    // The value names its key and writer, so readers can tell
                    // whether they got a torn or misplaced value.
                    std::string value = key + "|t" + std::to_string(t) + ":" + std::to_string(i);
                    engine.put(key, value);
                    mine[static_cast<std::size_t>(k)] = std::move(value);
                } else if (kind < 8) {
                    if (auto v = engine.get(key)) {
                        EXPECT_TRUE(v->starts_with(key + "|t")) << *v;
                    }
                } else {
                    engine.remove(key);
                    mine[static_cast<std::size_t>(k)] = std::optional<std::string>{};
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    std::size_t present = 0;
    for (int k = 0; k < kKeys; ++k) {
        const auto actual = engine.get(key_name(k));
        present += actual.has_value() ? 1 : 0;
        bool touched = false;
        bool matches = false;
        for (int t = 0; t < kThreads; ++t) {
            const Last& l = last[static_cast<std::size_t>(t)][static_cast<std::size_t>(k)];
            if (l.has_value()) {
                touched = true;
                matches = matches || (*l == actual);
            }
        }
        if (touched) {
            EXPECT_TRUE(matches) << key_name(k) << " = " << actual.value_or("<absent>");
        } else {
            EXPECT_FALSE(actual.has_value()) << key_name(k);
        }
    }
    EXPECT_EQ(engine.size(), present);
}

}  // namespace

// Writers race with the Periodic flusher thread (which syncs without holding
// the log lock). Afterwards a reopen must reproduce the live engine exactly.
TYPED_TEST(EngineConcurrency, PeriodicFlusherWithWriters) {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    constexpr int kOpsPerThread = 2'000;
    const fs::path dir = fs::temp_directory_path() /
                         ("kv_conc_periodic_" + std::to_string(::getpid()) + "_" +
                          ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::unordered_map<std::string, std::optional<std::string>> live;
    {
        auto engine = TypeParam::open(
            dir / "log", {.durability = kv::Durability::Periodic, .sync_interval = 1ms});
        std::latch start(kThreads);
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&, t] {
                std::mt19937 rng(static_cast<unsigned>(t + 100));
                start.arrive_and_wait();
                for (int i = 0; i < kOpsPerThread; ++i) {
                    const std::string key = "k" + std::to_string(rng() % 100);  // shared keys
                    if (rng() % 4 != 0) {
                        engine->put(key, std::to_string(t) + ":" + std::to_string(i));
                    } else {
                        engine->remove(key);
                    }
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        for (int k = 0; k < 100; ++k) {
            const std::string key = "k" + std::to_string(k);
            live[key] = engine->get(key);
        }
    }
    auto reopened = TypeParam::open(dir / "log");
    for (const auto& [key, value] : live) {
        EXPECT_EQ(reopened->get(key), value) << key;
    }
    fs::remove_all(dir);
}

// size() must be a snapshot: it locks all shards, so it never counts a key
// moved between shards twice or misses it. One thread keeps exactly one or two
// keys alive (put the next, then remove the previous) while another counts.
TYPED_TEST(EngineConcurrency, SizeIsASnapshot) {
    TypeParam engine;
    engine.put("k0", "");
    std::latch start(2);
    std::thread writer([&] {
        start.arrive_and_wait();
        for (int i = 0; i < 5'000; ++i) {
            engine.put("k" + std::to_string(i + 1), "");
            engine.remove("k" + std::to_string(i));
        }
    });
    start.arrive_and_wait();
    for (int i = 0; i < 500; ++i) {
        const std::size_t n = engine.size();
        EXPECT_TRUE(n == 1 || n == 2) << n;
    }
    writer.join();
    EXPECT_EQ(engine.size(), 1U);
}

// Writers, readers, the Periodic flusher and two compacting threads at once.
// Afterwards a reopen must reproduce the live engine exactly.
TYPED_TEST(EngineConcurrency, CompactWithWriters) {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    constexpr int kWriters = 4;
    constexpr int kOpsPerThread = 1'000;
    constexpr int kCompactors = 2;
    constexpr int kCompactions = 20;
    const fs::path dir =
        fs::temp_directory_path() / ("kv_conc_compact_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto key_name = [](unsigned k) { return "k" + std::to_string(k); };
    std::unordered_map<std::string, std::optional<std::string>> live;
    {
        auto engine = TypeParam::open(
            dir / "log", {.durability = kv::Durability::Periodic, .sync_interval = 1ms});
        std::latch start(kWriters + kCompactors);
        std::vector<std::thread> threads;
        for (int t = 0; t < kWriters; ++t) {
            threads.emplace_back([&, t] {
                std::mt19937 rng(static_cast<unsigned>(t + 1));
                start.arrive_and_wait();
                for (int i = 0; i < kOpsPerThread; ++i) {
                    const std::string key = key_name(rng() % 100);
                    const unsigned kind = rng() % 4;
                    if (kind < 2) {
                        engine->put(key, key + "|" + std::to_string(i));
                    } else if (kind == 2) {
                        engine->remove(key);
                    } else if (const auto v = engine->get(key)) {
                        EXPECT_TRUE(v->starts_with(key + "|")) << *v;
                    }
                }
            });
        }
        for (int t = 0; t < kCompactors; ++t) {
            threads.emplace_back([&] {
                start.arrive_and_wait();
                for (int i = 0; i < kCompactions; ++i) {
                    engine->compact();
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        for (unsigned k = 0; k < 100; ++k) {
            live[key_name(k)] = engine->get(key_name(k));
        }
    }
    auto reopened = TypeParam::open(dir / "log");
    for (const auto& [key, value] : live) {
        EXPECT_EQ(reopened->get(key), value) << key;
    }
    fs::remove_all(dir);
}
