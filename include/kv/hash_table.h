#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace kv {

// String -> string hash table with separate chaining.
//
// - Each bucket is the head of a singly linked list of nodes ("chaining").
// - The bucket count is always a power of two, so the bucket index is
//   `hash & (count - 1)`: a cheap mask instead of a `%`.
// - The table doubles when size / buckets would exceed 0.75 (the load factor),
//   which keeps chains short (about one node on average).
// - Each node stores its key's hash, so resizing relinks nodes without
//   re-hashing their keys.
//
// Not thread-safe: kv::Engine adds the locking.
class HashTable {
public:
    HashTable();
    ~HashTable();

    HashTable(const HashTable&) = delete;
    HashTable& operator=(const HashTable&) = delete;
    // A moved-from table may only be destroyed or assigned to.
    HashTable(HashTable&& other) noexcept;
    HashTable& operator=(HashTable&& other) noexcept;

    // Inserts or overwrites. `value` is taken by value and moved into the
    // node, so callers holding a temporary std::string pay no extra copy.
    // Returns true if the key was new.
    bool put(std::string_view key, std::string value);

    // Lookup by view: no temporary std::string is built. The returned pointer
    // is valid until the next put/erase on this table (a resize or overwrite
    // may invalidate it); nullptr if the key is absent.
    [[nodiscard]] const std::string* get(std::string_view key) const;

    // Returns true if the key existed and was removed.
    bool erase(std::string_view key);

    // The hash used for bucket choice (low bits). The engine picks shards with
    // its high bits.
    [[nodiscard]] static std::size_t hash_of(std::string_view key) noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t bucket_count() const noexcept { return buckets_.size(); }

    // Calls f(std::string_view key, std::string_view value) once per entry, in
    // unspecified order. f must not modify the table.
    template <class F>
    void for_each(F&& f) const {
        for (const auto& head : buckets_) {
            for (const Node* n = head.get(); n != nullptr; n = n->next.get()) {
                f(std::string_view(n->key), std::string_view(n->value));
            }
        }
    }

private:
    struct Node {
        std::string key;
        std::string value;
        std::size_t hash;
        std::unique_ptr<Node> next;
    };

    [[nodiscard]] std::size_t index_of(std::size_t hash) const noexcept {
        return hash & (buckets_.size() - 1);
    }
    void grow();
    void clear() noexcept;

    std::vector<std::unique_ptr<Node>> buckets_;
    std::size_t size_ = 0;
};

}  // namespace kv
