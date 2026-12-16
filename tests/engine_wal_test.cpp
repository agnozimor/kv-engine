#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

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

using EngineTypes = ::testing::Types<kv::Engine, kv::SharedEngine>;
TYPED_TEST_SUITE(EngineWal, EngineTypes);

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
