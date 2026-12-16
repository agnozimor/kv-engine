#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace kv {

// On-disk layout of one log record (all integers little-endian):
//
//   crc32 (u32) | type (u8) | key_len (u32) | val_len (u32) | key | value
//
// The CRC covers every byte after the CRC field (type through value), so a
// flipped bit anywhere in the record, including the lengths, is detected.
enum class RecordType : std::uint8_t { Put = 1, Delete = 2 };

struct Record {
    RecordType type = RecordType::Put;
    std::string key;
    std::string value;  // always empty for Delete

    friend bool operator==(const Record&, const Record&) = default;
};

inline constexpr std::size_t kRecordHeaderSize = 4 + 1 + 4 + 4;  // 13 bytes

// CRC-32 (IEEE 802.3, the zlib/PNG one): crc32("123456789") == 0xCBF43926.
[[nodiscard]] std::uint32_t crc32(std::string_view data) noexcept;

// Bytes that encode(r) produces: header plus key plus value.
[[nodiscard]] std::size_t encoded_size(const Record& r) noexcept;

// Serializes a record. Throws std::length_error if key or value is >= 4 GiB.
[[nodiscard]] std::string encode(const Record& r);

// Appends the encoding of (type, key, value) to `out`, without building a
// Record first. The write path uses this to avoid copying key and value.
void encode_into(std::string& out, RecordType type, std::string_view key, std::string_view value);

// Parses the record at the start of `bytes`; bytes after it are ignored, so a
// reader can walk a whole log. Returns std::nullopt if `bytes` is too short
// for the record its header announces, the CRC does not match, or the type
// is unknown.
[[nodiscard]] std::optional<Record> decode(std::string_view bytes);

}  // namespace kv
