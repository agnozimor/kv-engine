#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace kv {

// In-memory key-value store. Keys and values are arbitrary byte strings
// (embedded '\0' allowed). Callers pass views in; get() returns an owned copy
// so the result stays valid after later writes.
//
// Day 1: backed by std::unordered_map. Day 2 replaces it with kv::HashTable
// and adds locking; the public API stays the same.
class Engine {
public:
    // Inserts or overwrites.
    void put(std::string_view key, std::string_view value);

    // Returns the value, or std::nullopt if the key is absent.
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;

    // Returns true if the key existed and was removed.
    bool remove(std::string_view key);

    [[nodiscard]] std::size_t size() const noexcept;

private:
    std::unordered_map<std::string, std::string> map_;
};

}  // namespace kv
