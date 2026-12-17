#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "engine_types.h"
#include "kv/engine.h"
#include "kv/log_format.h"

namespace fs = std::filesystem;

namespace {

template <class E>
class EngineWal : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::temp_directory_path() / (std::string("kv_wal_") + info->test_suite_name() + "_" +
                                            info->name() + "_" + std::to_string(::getpid()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path log() const { return dir_ / "log"; }

    std::vector<kv::Record> records() const {
        std::ifstream in(log(), std::ios::binary);
        const std::string b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::vector<kv::Record> out;
        for (std::size_t off = 0; off < b.size();) {
            auto r = kv::decode(std::string_view(b).substr(off));
            if (!r) {
                ADD_FAILURE() << "bad record at " << off;
                break;
            }
            off += kv::encoded_size(*r);
            out.push_back(std::move(*r));
        }
        return out;
    }

    fs::path dir_;
};

TYPED_TEST_SUITE(EngineWal, AllEngines);

}  // namespace

TYPED_TEST(EngineWal, OpenCreatesEmptyLog) {
    auto e = TypeParam::open(this->log());
    EXPECT_TRUE(fs::exists(this->log()));
    EXPECT_EQ(fs::file_size(this->log()), 0U);
    EXPECT_EQ(e->size(), 0U);
}

TYPED_TEST(EngineWal, WritesAreLoggedInOrder) {
    for (auto d : {kv::Durability::None, kv::Durability::EveryWrite}) {
        fs::remove(this->log());
        auto e = TypeParam::open(this->log(), {.durability = d});
        e->put("a", "1");
        e->put("b", std::string("\0x", 2));
        e->put("a", "2");
        EXPECT_TRUE(e->remove("b"));
        EXPECT_FALSE(e->remove("missing"));  // absent key: no record
        // Both modes write through to the OS on every call, so the file is
        // complete while the engine is still open.
        const std::vector<kv::Record> want = {
            {kv::RecordType::Put, "a", "1"},
            {kv::RecordType::Put, "b", std::string("\0x", 2)},
            {kv::RecordType::Put, "a", "2"},
            {kv::RecordType::Delete, "b", ""},
        };
        EXPECT_EQ(this->records(), want);
        EXPECT_EQ(e->get("a"), "2");
        EXPECT_EQ(e->size(), 1U);
    }
}

TYPED_TEST(EngineWal, OpenFailureThrows) {
    EXPECT_THROW((void)TypeParam::open(this->dir_ / "no-such-dir" / "log"), std::system_error);
}

TYPED_TEST(EngineWal, PeriodicSyncsInBackgroundOnlyWhenThereIsNewData) {
    using namespace std::chrono_literals;
    auto e = TypeParam::open(this->log(),
                             {.durability = kv::Durability::Periodic, .sync_interval = 2ms});
    std::this_thread::sleep_for(30ms);
    EXPECT_EQ(e->background_syncs(), 0U);  // idle: nothing to sync

    e->put("a", "1");
    EXPECT_EQ(this->records().size(), 1U);  // in the page cache right away
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (e->background_syncs() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_GE(e->background_syncs(), 1U);
}

// The flusher thread may start after the first put(). It must not take that
// put for data that was already synced by open().
TYPED_TEST(EngineWal, PeriodicSyncsAWriteMadeRightAfterOpen) {
    using namespace std::chrono_literals;
    for (int round = 0; round < 20; ++round) {
        auto e = TypeParam::open(this->log(),
                                 {.durability = kv::Durability::Periodic, .sync_interval = 1ms});
        e->put("a", "1");
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (e->background_syncs() == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(100us);
        }
        ASSERT_GE(e->background_syncs(), 1U) << "round " << round;
    }
}

TYPED_TEST(EngineWal, DestructorStopsFlusherPromptly) {
    using namespace std::chrono_literals;
    auto e = TypeParam::open(this->log(),
                             {.durability = kv::Durability::Periodic, .sync_interval = 10s});
    e->put("k", "v");
    const auto t0 = std::chrono::steady_clock::now();
    e.reset();  // must not wait out the 10 s interval
    EXPECT_LT(std::chrono::steady_clock::now() - t0, 2s);
    auto again = TypeParam::open(this->log());
    EXPECT_EQ(again->get("k"), "v");
}

TYPED_TEST(EngineWal, PeriodicRecoversLikeOtherModes) {
    using namespace std::chrono_literals;
    {
        auto e = TypeParam::open(this->log(),
                                 {.durability = kv::Durability::Periodic, .sync_interval = 1ms});
        for (int i = 0; i < 2000; ++i) {
            e->put("k" + std::to_string(i % 300), std::to_string(i));
            if (i % 7 == 0) {
                e->remove("k" + std::to_string((i * 13) % 300));
            }
        }
    }
    // Replay the same ops into a reference in-memory engine.
    kv::Engine ref;
    for (int i = 0; i < 2000; ++i) {
        ref.put("k" + std::to_string(i % 300), std::to_string(i));
        if (i % 7 == 0) {
            ref.remove("k" + std::to_string((i * 13) % 300));
        }
    }
    auto e = TypeParam::open(this->log());
    ASSERT_EQ(e->size(), ref.size());
    for (int k = 0; k < 300; ++k) {
        EXPECT_EQ(e->get("k" + std::to_string(k)), ref.get("k" + std::to_string(k)));
    }
}
