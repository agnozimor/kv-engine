// compact(): what it keeps, and what a crash or error at each step leaves behind.
#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "engine_types.h"
#include "kv/engine.h"
#include "kv/log_format.h"

namespace fs = std::filesystem;
using kv::CompactionStep;

namespace {

template <class E>
class Compaction : public ::testing::Test {
protected:
    using Model = std::map<std::string, std::string>;

    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string suite = info->test_suite_name();  // "Compaction/3"
        for (char& c : suite) {
            c = c == '/' ? '_' : c;
        }
        dir_ = fs::temp_directory_path() /
               ("kv_" + suite + "_" + info->name() + "_" + std::to_string(::getpid()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path log() const { return dir_ / "log"; }
    fs::path tmp() const { return dir_ / "log.tmp"; }

    std::string bytes() const {
        std::ifstream in(log(), std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    // Writes a log full of overwrites and deletes; returns the live data.
    Model fill() const {
        auto e = E::open(log(), {.durability = kv::Durability::None});
        Model m;
        for (int i = 0; i < 1000; ++i) {
            const std::string k = "k" + std::to_string(i % 200);
            const std::string v =
                std::to_string(i) + std::string(static_cast<std::size_t>(i % 50), '\0');
            e->put(k, v);
            m[k] = v;
            if (i % 3 == 0) {
                const std::string dead = "k" + std::to_string(i * 7 % 200);
                e->remove(dead);
                m.erase(dead);
            }
        }
        e->put("", "");
        m[""] = "";
        return m;
    }

    static void expect_matches(const E& e, const Model& m) {
        EXPECT_EQ(e.size(), m.size());
        for (const auto& [k, v] : m) {
            EXPECT_EQ(e.get(k), v) << k;
        }
    }

    fs::path dir_;
};
TYPED_TEST_SUITE(Compaction, AllEngines);

}  // namespace

TYPED_TEST(Compaction, KeepsExactlyTheLiveKeys) {
    auto model = this->fill();
    const auto before = fs::file_size(this->log());
    {
        auto e = TypeParam::open(this->log());
        e->compact();
        EXPECT_LT(fs::file_size(this->log()), before);
        EXPECT_FALSE(fs::exists(this->tmp()));
        this->expect_matches(*e, model);

        // The log now holds one PUT per live key.
        const std::string b = this->bytes();
        std::size_t records = 0;
        for (std::size_t off = 0; off < b.size(); ++records) {
            const auto r = kv::decode(std::string_view(b).substr(off));
            ASSERT_TRUE(r.has_value());
            EXPECT_EQ(r->type, kv::RecordType::Put);
            off += kv::encoded_size(*r);
        }
        EXPECT_EQ(records, model.size());

        // Later writes go to the new log, written through on every call.
        const auto compacted = fs::file_size(this->log());
        e->put("after", "x");
        EXPECT_GT(fs::file_size(this->log()), compacted);
        e->remove("");
        model["after"] = "x";
        model.erase("");
    }
    auto e = TypeParam::open(this->log());
    EXPECT_EQ(e->recovery_stats().bytes_truncated, 0U);
    this->expect_matches(*e, model);
}

TYPED_TEST(Compaction, EmptyAndInMemoryEngines) {
    TypeParam mem;
    mem.put("a", "1");
    mem.compact();
    EXPECT_EQ(mem.get("a"), "1");

    auto e = TypeParam::open(this->log());
    e->compact();
    e->put("a", "1");
    e->remove("a");
    e->compact();
    EXPECT_EQ(fs::file_size(this->log()), 0U);
}

// A real crash (SIGKILL in a forked child) with the new log ready but not renamed.
TYPED_TEST(Compaction, CrashBeforeRenameKeepsOldLog) {
    const auto model = this->fill();
    const std::string old = this->bytes();
    EXPECT_EXIT(
        {
            auto e = TypeParam::open(this->log(), {.compaction_hook = [](CompactionStep s) {
                                         if (s == CompactionStep::TmpSynced) {
                                             ::raise(SIGKILL);
                                         }
                                     }});
            e->compact();
        },
        ::testing::KilledBySignal(SIGKILL), "");
    EXPECT_EQ(this->bytes(), old);
    EXPECT_TRUE(fs::exists(this->tmp()));
    auto e = TypeParam::open(this->log());
    EXPECT_FALSE(fs::exists(this->tmp()));  // open() cleans up
    this->expect_matches(*e, model);
}

TYPED_TEST(Compaction, CrashAfterRenameKeepsNewLog) {
    const auto model = this->fill();
    const std::string old = this->bytes();
    EXPECT_EXIT(
        {
            auto e = TypeParam::open(this->log(), {.compaction_hook = [](CompactionStep s) {
                                         if (s == CompactionStep::Renamed) {
                                             ::raise(SIGKILL);
                                         }
                                     }});
            e->compact();
        },
        ::testing::KilledBySignal(SIGKILL), "");
    EXPECT_LT(this->bytes().size(), old.size());
    EXPECT_FALSE(fs::exists(this->tmp()));
    auto e = TypeParam::open(this->log());
    EXPECT_EQ(e->recovery_stats().records_applied, model.size());
    this->expect_matches(*e, model);
}

TYPED_TEST(Compaction, ErrorBeforeRenameLeavesEngineUsable) {
    auto model = this->fill();
    const std::string old = this->bytes();
    bool fail = true;
    {
        auto e = TypeParam::open(this->log(), {.compaction_hook = [&](CompactionStep s) {
                                     if (fail && s == CompactionStep::TmpSynced) {
                                         throw std::system_error(ENOSPC, std::generic_category());
                                     }
                                 }});
        EXPECT_THROW(e->compact(), std::system_error);
        EXPECT_EQ(this->bytes(), old);
        EXPECT_FALSE(fs::exists(this->tmp()));
        e->put("after", "1");
        model["after"] = "1";
        fail = false;
        e->compact();
        this->expect_matches(*e, model);
    }
    this->expect_matches(*TypeParam::open(this->log()), model);
}

// If the rename may not survive power loss, new writes can't be promised either.
TYPED_TEST(Compaction, ErrorAfterRenameRefusesWrites) {
    const auto model = this->fill();
    {
        auto e = TypeParam::open(this->log(), {.compaction_hook = [](CompactionStep s) {
                                     if (s == CompactionStep::Renamed) {
                                         throw std::system_error(EIO, std::generic_category());
                                     }
                                 }});
        EXPECT_THROW(e->compact(), std::system_error);
        EXPECT_THROW(e->put("after", "1"), std::system_error);
        EXPECT_THROW(e->remove("k1"), std::system_error);
        EXPECT_THROW(e->compact(), std::system_error);
        this->expect_matches(*e, model);  // reads still work
    }
    this->expect_matches(*TypeParam::open(this->log()), model);
}

// The flusher skips the fdatasync when nothing is new. It must not be fooled
// by a compacted log that has grown back to exactly the size it last synced.
TYPED_TEST(Compaction, FlusherNoticesReplacedLogOfEqualSize) {
    using namespace std::chrono_literals;
    auto e = TypeParam::open(this->log(),
                             {.durability = kv::Durability::Periodic, .sync_interval = 50ms});
    const auto wait_for_sync_after = [&](std::uint64_t n) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (e->background_syncs() <= n && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return e->background_syncs() > n;
    };
    e->put("a", "1");
    e->put("a", "2");
    ASSERT_TRUE(wait_for_sync_after(0));
    // Let a sync that only covered the first put be followed by one for both.
    std::this_thread::sleep_for(120ms);
    const auto size = fs::file_size(this->log());
    const auto syncs = e->background_syncs();
    e->compact();      // one record
    e->put("a", "3");  // two again
    EXPECT_EQ(fs::file_size(this->log()), size);
    EXPECT_TRUE(wait_for_sync_after(syncs));
}
