#include "kv/log_format.h"

#include <array>
#include <limits>
#include <stdexcept>

namespace kv {
namespace {

// 256-entry lookup table for the reflected polynomial 0xEDB88320, built at
// compile time. Each entry is the CRC of one byte, so the main loop handles
// a byte per step instead of a bit per step.
constexpr std::array<std::uint32_t, 256> make_crc_table() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
        }
        t[i] = c;
    }
    return t;
}
constexpr auto kCrcTable = make_crc_table();

// Byte-by-byte little-endian encoding: correct on any host byte order, and
// avoids unaligned or aliasing-unsafe casts.
void put_u32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xFFU));
    }
}

std::uint32_t get_u32(std::string_view b, std::size_t pos) noexcept {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(static_cast<unsigned char>(b[pos + i])) << (8 * i);
    }
    return v;
}

std::uint32_t checked_len(std::string_view s) {
    if (s.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("kv: key or value too large for log record (>= 4 GiB)");
    }
    return static_cast<std::uint32_t>(s.size());
}

}  // namespace

std::uint32_t crc32(std::string_view data) noexcept {
    std::uint32_t c = 0xFFFFFFFFU;
    for (char ch : data) {
        c = kCrcTable[(c ^ static_cast<unsigned char>(ch)) & 0xFFU] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFU;
}

std::size_t encoded_size(const Record& r) noexcept {
    return kRecordHeaderSize + r.key.size() + r.value.size();
}

void encode_into(std::string& out, RecordType type, std::string_view key, std::string_view value) {
    const std::uint32_t klen = checked_len(key);
    const std::uint32_t vlen = checked_len(value);
    const std::size_t start = out.size();
    out.reserve(start + kRecordHeaderSize + key.size() + value.size());
    put_u32(out, 0);  // CRC placeholder, filled in below
    out.push_back(static_cast<char>(type));
    put_u32(out, klen);
    put_u32(out, vlen);
    out.append(key);
    out.append(value);
    const std::uint32_t crc = crc32(std::string_view(out).substr(start + 4));
    for (int i = 0; i < 4; ++i) {
        out[start + i] = static_cast<char>((crc >> (8 * i)) & 0xFFU);
    }
}

std::string encode(const Record& r) {
    std::string out;
    encode_into(out, r.type, r.key, r.value);
    return out;
}

std::optional<Record> decode(std::string_view bytes) {
    if (bytes.size() < kRecordHeaderSize) {
        return std::nullopt;
    }
    const std::uint32_t stored_crc = get_u32(bytes, 0);
    const auto type = static_cast<std::uint8_t>(bytes[4]);
    const std::uint32_t klen = get_u32(bytes, 5);
    const std::uint32_t vlen = get_u32(bytes, 9);
    // 64-bit sum: two u32 lengths cannot overflow it. Checking the length
    // before touching the payload means a corrupt header announcing 4 GiB
    // never causes a huge allocation or an out-of-bounds read.
    const std::uint64_t total = std::uint64_t{kRecordHeaderSize} + klen + vlen;
    if (bytes.size() < total) {
        return std::nullopt;
    }
    const auto body = bytes.substr(4, static_cast<std::size_t>(total) - 4);
    if (crc32(body) != stored_crc) {
        return std::nullopt;
    }
    if (type != static_cast<std::uint8_t>(RecordType::Put) &&
        type != static_cast<std::uint8_t>(RecordType::Delete)) {
        return std::nullopt;
    }
    Record r;
    r.type = static_cast<RecordType>(type);
    r.key.assign(bytes.substr(kRecordHeaderSize, klen));
    r.value.assign(bytes.substr(kRecordHeaderSize + klen, vlen));
    return r;
}

}  // namespace kv
