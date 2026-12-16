#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>

#include "kv/hash_table.h"

namespace kv {

// Thread-safe in-memory key-value store. Keys and values are arbitrary byte
// strings (embedded '\0' allowed). Callers pass views in; get() returns an
// owned copy, made while the lock is held, so the result stays valid after
// other threads write.
//
// The lock type is a template parameter:
//   Engine       = BasicEngine<std::mutex>         one lock for everything
//   SharedEngine = BasicEngine<std::shared_mutex>  readers share, writers exclusive
// Only these two are instantiated (in engine.cpp).
template <class Mutex>
class BasicEngine {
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
    mutable Mutex mu_;  // mutable: const reads still need to lock
    HashTable table_;
};

using Engine = BasicEngine<std::mutex>;
using SharedEngine = BasicEngine<std::shared_mutex>;

extern template class BasicEngine<std::mutex>;
extern template class BasicEngine<std::shared_mutex>;

}  // namespace kv
