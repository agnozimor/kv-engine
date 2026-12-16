#include "kv/hash_table.h"

#include <functional>
#include <utility>

namespace kv {

namespace {
constexpr std::size_t kInitialBuckets = 16;  // must be a power of two
}  // namespace

HashTable::HashTable() : buckets_(kInitialBuckets) {}

HashTable::~HashTable() { clear(); }

HashTable::HashTable(HashTable&& other) noexcept
    : buckets_(std::move(other.buckets_)), size_(std::exchange(other.size_, 0)) {}

HashTable& HashTable::operator=(HashTable&& other) noexcept {
    if (this != &other) {
        clear();
        buckets_ = std::move(other.buckets_);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

std::size_t HashTable::hash_of(std::string_view key) noexcept {
    return std::hash<std::string_view>{}(key);
}

bool HashTable::put(std::string_view key, std::string value) {
    const std::size_t h = hash_of(key);
    for (Node* n = buckets_[index_of(h)].get(); n != nullptr; n = n->next.get()) {
        if (n->hash == h && n->key == key) {
            n->value = std::move(value);
            return false;
        }
    }
    // New key. Grow first if inserting would push the load factor over 0.75;
    // integer form of (size + 1) / buckets > 3/4.
    if ((size_ + 1) * 4 > buckets_.size() * 3) {
        grow();
    }
    auto& head = buckets_[index_of(h)];
    head = std::make_unique<Node>(Node{std::string(key), std::move(value), h, std::move(head)});
    ++size_;
    return true;
}

const std::string* HashTable::get(std::string_view key) const {
    const std::size_t h = hash_of(key);
    for (const Node* n = buckets_[index_of(h)].get(); n != nullptr; n = n->next.get()) {
        if (n->hash == h && n->key == key) {
            return &n->value;
        }
    }
    return nullptr;
}

bool HashTable::erase(std::string_view key) {
    const std::size_t h = hash_of(key);
    // `link` points at the unique_ptr that owns the current node (the bucket
    // head or the previous node's `next`), so unlinking is one move.
    for (std::unique_ptr<Node>* link = &buckets_[index_of(h)]; *link; link = &(*link)->next) {
        if ((*link)->hash == h && (*link)->key == key) {
            *link = std::move((*link)->next);
            --size_;
            return true;
        }
    }
    return false;
}

void HashTable::grow() {
    std::vector<std::unique_ptr<Node>> bigger(buckets_.size() * 2);
    const std::size_t mask = bigger.size() - 1;
    // Relink every node into the new array using its stored hash; no key is
    // re-hashed and no node is reallocated.
    for (auto& head : buckets_) {
        while (head) {
            std::unique_ptr<Node> n = std::move(head);
            head = std::move(n->next);
            auto& dst = bigger[n->hash & mask];
            n->next = std::move(dst);
            dst = std::move(n);
        }
    }
    buckets_ = std::move(bigger);
}

void HashTable::clear() noexcept {
    // Free chains iteratively. Letting unique_ptr destroy a chain would
    // recurse once per node, which could overflow the stack on a long chain.
    for (auto& head : buckets_) {
        while (head) {
            head = std::move(head->next);
        }
    }
    size_ = 0;
}

}  // namespace kv
