#include "kv/engine.h"

#include <type_traits>
#include <utility>

namespace kv {

namespace {

// Lock for a read-only operation: shared (many readers at once) when the mutex
// supports it, exclusive otherwise.
template <class Mutex>
auto read_lock(Mutex& mu) {
    if constexpr (std::is_same_v<Mutex, std::shared_mutex>) {
        return std::shared_lock(mu);
    } else {
        return std::unique_lock(mu);
    }
}

FlushPolicy policy_for(Durability d) {
    switch (d) {
        case Durability::None:
            return FlushPolicy::Flush;
        case Durability::EveryWrite:
            return FlushPolicy::Fsync;
    }
    return FlushPolicy::Fsync;
}

}  // namespace

template <class Mutex>
std::unique_ptr<BasicEngine<Mutex>> BasicEngine<Mutex>::open(const std::filesystem::path& path,
                                                             Options options) {
    // On the heap: the engine holds mutexes, so it can't be moved or returned by value.
    auto e = std::make_unique<BasicEngine>();
    // Single-threaded here: nobody else can see `e` yet, so no locks.
    e->recovery_ = recover(path, e->table_);
    e->log_.emplace(path, policy_for(options.durability));
    return e;
}

template <class Mutex>
void BasicEngine<Mutex>::put(std::string_view key, std::string_view value) {
    // Build the owned copy before taking the lock, so the allocation and
    // memcpy don't lengthen the critical section; the table then moves it in.
    std::string owned(value);
    std::unique_lock lock(mu_);
    if (log_) {
        // Log first: if this throws, memory was never changed.
        std::lock_guard log_lock(log_mu_);
        log_->append(RecordType::Put, key, value);
    }
    table_.put(key, std::move(owned));
}

template <class Mutex>
std::optional<std::string> BasicEngine<Mutex>::get(std::string_view key) const {
    auto lock = read_lock(mu_);
    if (const std::string* v = table_.get(key)) {
        return *v;  // copy while locked; the pointer is unsafe once we unlock
    }
    return std::nullopt;
}

template <class Mutex>
bool BasicEngine<Mutex>::remove(std::string_view key) {
    std::unique_lock lock(mu_);
    if (table_.get(key) == nullptr) {
        return false;  // nothing to delete, so nothing to log
    }
    if (log_) {
        std::lock_guard log_lock(log_mu_);
        log_->append(RecordType::Delete, key, {});
    }
    return table_.erase(key);
}

template <class Mutex>
std::size_t BasicEngine<Mutex>::size() const {
    auto lock = read_lock(mu_);
    return table_.size();
}

template class BasicEngine<std::mutex>;
template class BasicEngine<std::shared_mutex>;

}  // namespace kv
