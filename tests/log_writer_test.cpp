#include "kv/log_writer.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "kv/log_format.h"

namespace fs = std::filesystem;

namespace {

// Fresh, empty directory per test, removed afterwards.
class LogWriterTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::temp_directory_path() /
               (std::string("kv_logwriter_") + info->name() + "_" + std::to_string(::getpid()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path log() const { return dir_ / "log"; }

    std::string file_bytes() const {
        std::ifstream in(log(), std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    // Decodes the whole file, failing the test on a bad record.
    std::vector<kv::Record> records() const {
        const std::string b = file_bytes();
        std::vector<kv::Record> out;
        std::size_t off = 0;
        while (off < b.size()) {
            auto r = kv::decode(std::string_view(b).substr(off));
            EXPECT_TRUE(r.has_value()) << "bad record at " << off;
            if (!r) {
                break;
            }
            off += kv::encoded_size(*r);
            out.push_back(std::move(*r));
        }
        return out;
    }

    fs::path dir_;
};

}  // namespace

TEST_F(LogWriterTest, FlushAndFsyncWriteThroughOnEveryAppend) {
    for (auto policy : {kv::FlushPolicy::Flush, kv::FlushPolicy::Fsync}) {
        fs::remove(log());
        kv::LogWriter w(log(), policy);
        w.append(kv::RecordType::Put, "a", "1");
        EXPECT_EQ(file_bytes().size(), w.size());
        w.append(kv::RecordType::Delete, "a", "");
        EXPECT_EQ(file_bytes().size(), w.size());
        const std::vector<kv::Record> want = {{kv::RecordType::Put, "a", "1"},
                                              {kv::RecordType::Delete, "a", ""}};
        EXPECT_EQ(records(), want);
    }
}

TEST_F(LogWriterTest, NoneBuffersUntilFlush) {
    kv::LogWriter w(log(), kv::FlushPolicy::None);
    w.append(kv::RecordType::Put, "k", "v");
    EXPECT_EQ(file_bytes().size(), 0U);
    EXPECT_EQ(w.size(), kv::kRecordHeaderSize + 2);
    w.flush();
    EXPECT_EQ(file_bytes().size(), w.size());
}

TEST_F(LogWriterTest, NoneFlushesWhenBufferFills) {
    kv::LogWriter w(log(), kv::FlushPolicy::None);
    const std::string big(100 * 1024, 'x');  // larger than the 64 KiB buffer
    w.append(kv::RecordType::Put, "k", big);
    EXPECT_EQ(file_bytes().size(), w.size());
}

TEST_F(LogWriterTest, DestructorFlushes) {
    {
        kv::LogWriter w(log(), kv::FlushPolicy::None);
        w.append(kv::RecordType::Put, "k", "v");
    }
    const std::vector<kv::Record> want = {{kv::RecordType::Put, "k", "v"}};
    EXPECT_EQ(records(), want);
}

TEST_F(LogWriterTest, ReopenAppendsAfterExistingData) {
    {
        kv::LogWriter w(log(), kv::FlushPolicy::Flush);
        w.append(kv::RecordType::Put, "a", "1");
    }
    kv::LogWriter w(log(), kv::FlushPolicy::Flush);
    EXPECT_EQ(w.size(), kv::kRecordHeaderSize + 2);  // size starts at the file size
    w.append(kv::RecordType::Put, "b", "2");
    const std::vector<kv::Record> want = {{kv::RecordType::Put, "a", "1"},
                                          {kv::RecordType::Put, "b", "2"}};
    EXPECT_EQ(records(), want);
}

TEST_F(LogWriterTest, MoveTransfersOwnership) {
    kv::LogWriter a(log(), kv::FlushPolicy::None);
    a.append(kv::RecordType::Put, "k", "v");
    kv::LogWriter b(std::move(a));
    b.flush();
    EXPECT_EQ(file_bytes().size(), b.size());
}

TEST_F(LogWriterTest, OpenFailureThrowsSystemError) {
    EXPECT_THROW(kv::LogWriter(dir_ / "missing-dir" / "log", kv::FlushPolicy::Flush),
                 std::system_error);
}
