#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "kv/hash_table.h"

namespace kv {

// Thread-safe in-memory key-value store. Keys and values are arbitrary byte
// strings (embedded '\0' allowed). Callers pass views in; get() returns an
// owned copy, made while the lock is held, so the result stays valid after
// other threads write.
//
// Every operation takes one std::mutex: simple and correct, but readers block
// each other too.
class Engine {
public:
    // Inserts or overwrites.
    void put(std::string_view key, std::string_view value);

    // Returns the value, or std::nullopt if the key is absent.
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;

    // Returns true if the key existed and was removed.
    bool remove(std::string_view key);

    // Not noexcept: locking a mutex can throw std::system_error.
    [[nodiscard]] std::size_t size() const;

private:
    mutable std::mutex mu_;  // mutable: const reads still need to lock
    HashTable table_;
};

}  // namespace kv
