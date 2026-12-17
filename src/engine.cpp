#include "kv/engine.h"

#include <cerrno>
#include <system_error>
#include <utility>

namespace kv {

namespace {

FlushPolicy policy_for(Durability d) {
    switch (d) {
        case Durability::None:
        case Durability::Periodic:  // the flusher thread adds the fdatasync
            return FlushPolicy::Flush;
        case Durability::EveryWrite:
            return FlushPolicy::Fsync;
    }
    return FlushPolicy::Fsync;
}

}  // namespace

template <class Mutex, std::size_t Shards>
std::size_t BasicEngine<Mutex, Shards>::shard_index(std::string_view key) noexcept {
    if constexpr (Shards == 1) {
        return 0;
    } else {
        // Use the hash's *top* bits: HashTable picks buckets with the low
        // bits, and if the shard used those too, all keys in a shard would
        // agree on them and crowd into 1/Shards of its buckets.
        static_assert(sizeof(std::size_t) == 8);
        return HashTable::hash_of(key) >> (64 - std::countr_zero(Shards));
    }
}

template <class Mutex, std::size_t Shards>
auto BasicEngine<Mutex, Shards>::lock_all_for_read() const -> std::array<ReadLock, Shards> {
    std::array<ReadLock, Shards> locks;
    for (std::size_t i = 0; i < Shards; ++i) {
        locks[i] = ReadLock(shards_[i].mu);
    }
    return locks;
}

template <class Mutex, std::size_t Shards>
std::unique_ptr<BasicEngine<Mutex, Shards>> BasicEngine<Mutex, Shards>::open(
    const std::filesystem::path& path, Options options) {
    // On the heap: the engine holds mutexes, so it can't be moved or returned by value.
    auto e = std::make_unique<BasicEngine>();
    // Single-threaded here: nobody else can see `e` yet, so no locks.
    e->recovery_ = recover(path, [&shards = e->shards_](Record&& r) {
        HashTable& table = shards[shard_index(r.key)].table;
        if (r.type == RecordType::Put) {
            table.put(r.key, std::move(r.value));
        } else {
            table.erase(r.key);
        }
    });
    e->log_.emplace(path, policy_for(options.durability));
    if (options.durability == Durability::Periodic) {
        e->flusher_ =
            std::jthread([raw = e.get(), interval = options.sync_interval](std::stop_token st) {
                raw->flusher_loop(std::move(st), interval);
            });
    }
    return e;
}

template <class Mutex, std::size_t Shards>
BasicEngine<Mutex, Shards>::~BasicEngine() {
    if (flusher_.joinable()) {
        flusher_.request_stop();  // wakes the wait in flusher_loop at once
        flusher_.join();
    }
    if (log_) {
        try {
            std::lock_guard log_lock(log_mu_);
            log_->sync();
        } catch (...) {  // NOLINT(bugprone-empty-catch): destructors must not throw
        }
    }
}

template <class Mutex, std::size_t Shards>
void BasicEngine<Mutex, Shards>::flusher_loop(std::stop_token stop,
                                              std::chrono::milliseconds interval) {
    // Lock before reading size(): writers update it under log_mu_.
    std::unique_lock lock(log_mu_);
    std::uint64_t synced = log_->size();  // recovery left the file durable
    while (!stop.stop_requested()) {
        // Sleeps for `interval`, releasing log_mu_; returns early on stop.
        flusher_cv_.wait_for(lock, stop, interval, [] { return false; });
        if (stop.stop_requested()) {
            break;  // the destructor does the final sync
        }
        const std::uint64_t target = log_->size();
        if (target == synced) {
            continue;  // nothing new: don't touch the disk
        }
        // Unlock for the slow part, so writers aren't blocked while the disk
        // flushes. Everything up to `target` was already write()n (Periodic
        // uses FlushPolicy::Flush), so syncing the descriptor covers it.
        lock.unlock();
        try {
            log_->sync_written();
            synced = target;
            background_syncs_.fetch_add(1, std::memory_order_relaxed);
        } catch (const std::system_error& e) {
            sync_errno_.store(e.code().value() != 0 ? e.code().value() : EIO);
            return;  // after a failed fsync the file's state is unknown: stop
        }
        lock.lock();
    }
}

template <class Mutex, std::size_t Shards>
void BasicEngine<Mutex, Shards>::throw_if_sync_failed() const {
    if (const int err = sync_errno_.load(); err != 0) {
        throw std::system_error(err, std::generic_category(), "kv: background fdatasync failed");
    }
}

template <class Mutex, std::size_t Shards>
void BasicEngine<Mutex, Shards>::put(std::string_view key, std::string_view value) {
    // Build the owned copy before taking the lock, so the allocation and
    // memcpy don't lengthen the critical section; the table then moves it in.
    std::string owned(value);
    Shard& shard = shard_for(key);
    std::unique_lock lock(shard.mu);
    throw_if_sync_failed();
    if (log_) {
        // Log first: if this throws, memory was never changed.
        std::lock_guard log_lock(log_mu_);
        log_->append(RecordType::Put, key, value);
    }
    shard.table.put(key, std::move(owned));
}

template <class Mutex, std::size_t Shards>
std::optional<std::string> BasicEngine<Mutex, Shards>::get(std::string_view key) const {
    const Shard& shard = shard_for(key);
    const ReadLock lock(shard.mu);
    if (const std::string* v = shard.table.get(key)) {
        return *v;  // copy while locked; the pointer is unsafe once we unlock
    }
    return std::nullopt;
}

template <class Mutex, std::size_t Shards>
bool BasicEngine<Mutex, Shards>::remove(std::string_view key) {
    Shard& shard = shard_for(key);
    std::unique_lock lock(shard.mu);
    throw_if_sync_failed();
    if (shard.table.get(key) == nullptr) {
        return false;  // nothing to delete, so nothing to log
    }
    if (log_) {
        std::lock_guard log_lock(log_mu_);
        log_->append(RecordType::Delete, key, {});
    }
    return shard.table.erase(key);
}

template <class Mutex, std::size_t Shards>
std::size_t BasicEngine<Mutex, Shards>::size() const {
    const auto locks = lock_all_for_read();
    std::size_t n = 0;
    for (const Shard& s : shards_) {
        n += s.table.size();
    }
    return n;
}

template class BasicEngine<std::mutex, 1>;
template class BasicEngine<std::shared_mutex, 1>;
template class BasicEngine<std::mutex, 16>;
template class BasicEngine<std::shared_mutex, 16>;
template class BasicEngine<std::mutex, 64>;
template class BasicEngine<std::shared_mutex, 64>;

}  // namespace kv
