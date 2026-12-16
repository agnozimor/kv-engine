#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "kv/engine.h"
#include "kv/log_format.h"

namespace fs = std::filesystem;

namespace {

template <class E>
class Recovery : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::temp_directory_path() / (std::string("kv_recovery_") + info->test_suite_name() +
                                            "_" + info->name() + "_" + std::to_string(::getpid()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path log() const { return dir_ / "log"; }

    static void expect_matches(const E& e, const std::map<std::string, std::string>& model) {
        ASSERT_EQ(e.size(), model.size());
        for (const auto& [k, v] : model) {
            EXPECT_EQ(e.get(k), v) << "key " << k;
        }
    }

    // Writes k0..k(n-1) = v0..v(n-1), returns the file size after each record.
    std::vector<std::uintmax_t> write_n(int n) {
        std::vector<std::uintmax_t> sizes;
        auto e = E::open(log(), {.durability = kv::Durability::None});
        for (int i = 0; i < n; ++i) {
            e->put("k" + std::to_string(i), "v" + std::to_string(i));
            sizes.push_back(fs::file_size(log()));
        }
        return sizes;
    }

    fs::path dir_;
};

using EngineTypes = ::testing::Types<kv::Engine, kv::SharedEngine>;
TYPED_TEST_SUITE(Recovery, EngineTypes);

}  // namespace

TYPED_TEST(Recovery, MissingAndEmptyFile) {
    {
        auto e = TypeParam::open(this->log());  // missing: created
        EXPECT_EQ(e->recovery_stats().records_applied, 0U);
    }
    auto e = TypeParam::open(this->log());  // empty file
    EXPECT_EQ(e->size(), 0U);
    EXPECT_EQ(e->recovery_stats().records_applied, 0U);
    EXPECT_EQ(e->recovery_stats().bytes_truncated, 0U);
}

TYPED_TEST(Recovery, RandomOpsMatchModelAfterReopen) {
    for (auto d : {kv::Durability::None, kv::Durability::EveryWrite}) {
        fs::remove(this->log());
        std::map<std::string, std::string> model;
        std::mt19937 rng(1234);
        const int n = d == kv::Durability::EveryWrite ? 500 : 5000;  // fsync is slow
        int records = 0;
        {
            auto e = TypeParam::open(this->log(), {.durability = d});
            for (int i = 0; i < n; ++i) {
                const std::string k = "key" + std::to_string(rng() % 200);
                if (rng() % 4 == 0) {
                    const bool had = model.erase(k) > 0;
                    EXPECT_EQ(e->remove(k), had);
                    records += had ? 1 : 0;
                } else {
                    std::string v(rng() % 64, static_cast<char>(rng()));  // may contain '\0'
                    e->put(k, v);
                    model[k] = v;
                    ++records;
                }
            }
        }
        auto e = TypeParam::open(this->log(), {.durability = d});
        this->expect_matches(*e, model);
        EXPECT_EQ(e->recovery_stats().records_applied, static_cast<std::uint64_t>(records));
        EXPECT_EQ(e->recovery_stats().bytes_truncated, 0U);
    }
}

TYPED_TEST(Recovery, DeletesReplay) {
    {
        auto e = TypeParam::open(this->log());
        e->put("a", "1");
        e->put("b", "2");
        e->remove("a");
        e->put("c", "3");
        e->remove("c");
        e->put("c", "4");  // put after delete wins
    }
    auto e = TypeParam::open(this->log());
    this->expect_matches(*e, {{"b", "2"}, {"c", "4"}});
}

TYPED_TEST(Recovery, TruncatedTailIsCut) {
    // 13 bytes is a whole header; 1 and 5 cut into the value and the key.
    for (std::uintmax_t cut : {1U, 5U, 13U}) {
        fs::remove(this->log());
        const auto sizes = this->write_n(10);
        fs::resize_file(this->log(), sizes.back() - cut);
        {
            auto e = TypeParam::open(this->log());
            EXPECT_EQ(e->size(), 9U) << "cut " << cut;
            EXPECT_FALSE(e->get("k9").has_value());
            EXPECT_EQ(e->get("k8"), "v8");
            EXPECT_EQ(e->recovery_stats().records_applied, 9U);
            EXPECT_EQ(e->recovery_stats().bytes_truncated, sizes[9] - sizes[8] - cut);
            EXPECT_EQ(fs::file_size(this->log()), sizes[8]);  // cut back to last good record
            e->put("after", "crash");                         // appends after valid data
        }
        auto e = TypeParam::open(this->log());
        EXPECT_EQ(e->size(), 10U);
        EXPECT_EQ(e->get("after"), "crash");
        EXPECT_EQ(e->recovery_stats().bytes_truncated, 0U);
    }
}

TYPED_TEST(Recovery, CorruptByteMidFileStopsReplayThere) {
    const auto sizes = this->write_n(10);
    {
        // Flip one byte inside record 4 (k4's value): records 0..3 survive.
        std::fstream f(this->log(), std::ios::in | std::ios::out | std::ios::binary);
        f.seekg(static_cast<std::streamoff>(sizes[4] - 1));
        const char c = static_cast<char>(f.get());
        f.seekp(static_cast<std::streamoff>(sizes[4] - 1));
        f.put(static_cast<char>(c ^ 0x40));
    }
    auto e = TypeParam::open(this->log());
    EXPECT_EQ(e->size(), 4U);
    EXPECT_EQ(e->get("k3"), "v3");
    EXPECT_FALSE(e->get("k4").has_value());
    EXPECT_FALSE(e->get("k9").has_value());  // valid, but after the bad record
    EXPECT_EQ(e->recovery_stats().records_applied, 4U);
    EXPECT_EQ(e->recovery_stats().bytes_truncated, sizes[9] - sizes[3]);
    EXPECT_EQ(fs::file_size(this->log()), sizes[3]);
}
