#include "kv/log_format.h"

#include <gtest/gtest.h>

#include <string>

using kv::Record;
using kv::RecordType;

namespace {

Record put(std::string k, std::string v) { return {RecordType::Put, std::move(k), std::move(v)}; }

}  // namespace

TEST(LogFormat, Crc32KnownVector) {
    EXPECT_EQ(kv::crc32("123456789"), 0xCBF43926U);
    EXPECT_EQ(kv::crc32(""), 0U);
}

TEST(LogFormat, LayoutIsLittleEndian) {
    const std::string b = kv::encode(put("ab", "xyz"));
    ASSERT_EQ(b.size(), kv::kRecordHeaderSize + 5);
    EXPECT_EQ(b[4], '\x01');                                  // type = Put
    EXPECT_EQ(b.substr(5, 4), std::string("\x02\0\0\0", 4));  // key_len = 2
    EXPECT_EQ(b.substr(9, 4), std::string("\x03\0\0\0", 4));  // val_len = 3
    EXPECT_EQ(b.substr(13), "abxyz");
    const std::uint32_t crc = kv::crc32(std::string_view(b).substr(4));
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(static_cast<unsigned char>(b[i]), (crc >> (8 * i)) & 0xFFU);
    }
}

TEST(LogFormat, RoundTrip) {
    const Record cases[] = {
        put("key", "value"),
        put("", ""),
        put("", "only-value"),
        put("only-key", ""),
        put(std::string("a\0b", 3), std::string("\0\xff\0", 3)),
        put("big", std::string(1 << 20, 'x')),
        Record{RecordType::Delete, "gone", ""},
    };
    for (const Record& r : cases) {
        const std::string b = kv::encode(r);
        EXPECT_EQ(b.size(), kv::encoded_size(r));
        const auto d = kv::decode(b);
        ASSERT_TRUE(d.has_value());
        EXPECT_EQ(*d, r);
    }
}

TEST(LogFormat, DecodeIgnoresTrailingBytes) {
    const std::string b = kv::encode(put("k1", "v1")) + kv::encode(put("k2", "v2"));
    const auto d = kv::decode(b);
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(*d, put("k1", "v1"));
}

TEST(LogFormat, EveryFlippedBitFailsCrc) {
    const std::string good = kv::encode(put("key", "value"));
    for (std::size_t byte = 0; byte < good.size(); ++byte) {
        for (int bit = 0; bit < 8; ++bit) {
            std::string bad = good;
            bad[byte] = static_cast<char>(bad[byte] ^ (1 << bit));
            EXPECT_FALSE(kv::decode(bad).has_value()) << "byte " << byte << " bit " << bit;
        }
    }
}

TEST(LogFormat, EveryTruncationReturnsEmpty) {
    const std::string good = kv::encode(put("key", "value"));
    for (std::size_t len = 0; len < good.size(); ++len) {
        EXPECT_FALSE(kv::decode(std::string_view(good).substr(0, len)).has_value()) << len;
    }
}

TEST(LogFormat, HugeLengthInHeaderIsRejectedWithoutAllocating) {
    std::string b = kv::encode(put("k", "v"));
    b[9] = b[10] = b[11] = b[12] = '\xff';  // val_len = 4 GiB - 1
    EXPECT_FALSE(kv::decode(b).has_value());
}

TEST(LogFormat, UnknownTypeWithValidCrcIsRejected) {
    std::string b = kv::encode(put("k", "v"));
    b[4] = '\x07';
    const std::uint32_t crc = kv::crc32(std::string_view(b).substr(4));
    for (int i = 0; i < 4; ++i) {
        b[i] = static_cast<char>((crc >> (8 * i)) & 0xFFU);
    }
    EXPECT_FALSE(kv::decode(b).has_value());
}
