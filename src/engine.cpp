#include "kv/engine.h"

#include <cerrno>
#include <system_error>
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
        case Durability::Periodic:  // the flusher thread adds the fdatasync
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
    if (options.durability == Durability::Periodic) {
        e->flusher_ =
            std::jthread([raw = e.get(), interval = options.sync_interval](std::stop_token st) {
                raw->flusher_loop(std::move(st), interval);
            });
    }
    return e;
}

template <class Mutex>
BasicEngine<Mutex>::~BasicEngine() {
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

template <class Mutex>
void BasicEngine<Mutex>::flusher_loop(std::stop_token stop, std::chrono::milliseconds interval) {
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

template <class Mutex>
void BasicEngine<Mutex>::throw_if_sync_failed() const {
    if (const int err = sync_errno_.load(); err != 0) {
        throw std::system_error(err, std::generic_category(), "kv: background fdatasync failed");
    }
}

template <class Mutex>
void BasicEngine<Mutex>::put(std::string_view key, std::string_view value) {
    // Build the owned copy before taking the lock, so the allocation and
    // memcpy don't lengthen the critical section; the table then moves it in.
    std::string owned(value);
    std::unique_lock lock(mu_);
    throw_if_sync_failed();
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
    throw_if_sync_failed();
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
