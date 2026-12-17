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

std::filesystem::path tmp_path(std::filesystem::path log) {
    log += ".tmp";  // same directory: rename() is only atomic within a filesystem
    return log;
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
    // Absolute, so compact() still finds the log if the process changes directory.
    e->log_path_ = std::filesystem::absolute(path);
    e->compaction_hook_ = std::move(options.compaction_hook);
    // Left over if a crash interrupted compact() before its rename. The real
    // log is still complete, so drop it.
    std::error_code ignored;
    std::filesystem::remove(tmp_path(e->log_path_), ignored);
    e->recovery_ = recover(path, [&shards = e->shards_](Record&& r) {
        HashTable& table = shards[shard_index(r.key)].table;
        if (r.type == RecordType::Put) {
            table.put(r.key, std::move(r.value));
        } else {
            table.erase(r.key);
        }
    });
    e->log_ = std::make_shared<LogWriter>(path, policy_for(options.durability));
    // After a crash, the recovered records may still be only in the page cache,
    // and a new or just-renamed log's directory entry may not be on disk. Make
    // both durable now, so the guarantees below start from a solid base.
    e->log_->sync();
    sync_parent_directory(e->log_path_);
    if (options.durability == Durability::Periodic) {
        // Record what is synced here, not in the new thread: it may start late,
        // after put()s that would then wrongly count as synced.
        // mutable + move: the thread must not keep a replaced log open.
        e->flusher_ =
            std::jthread([raw = e.get(), interval = options.sync_interval, synced_log = e->log_,
                          synced = e->log_->size()](std::stop_token st) mutable {
                raw->flusher_loop(std::move(st), interval, std::move(synced_log), synced);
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
                                              std::chrono::milliseconds interval,
                                              std::shared_ptr<LogWriter> synced_log,
                                              std::uint64_t synced) {
    std::unique_lock lock(log_mu_);
    while (!stop.stop_requested()) {
        // Sleeps for `interval`, releasing log_mu_; returns early on stop.
        flusher_cv_.wait_for(lock, stop, interval, [] { return false; });
        if (stop.stop_requested()) {
            break;  // the destructor does the final sync
        }
        // Compare the file as well as the size: after compact() a new, shorter
        // log can grow back to exactly the old size. Our own reference also
        // keeps the file open if compact() replaces it during the fdatasync.
        const std::shared_ptr<LogWriter> log = log_;
        const std::uint64_t target = log->size();
        if (log == synced_log && target == synced) {
            continue;  // nothing new: don't touch the disk
        }
        // Unlock for the slow part, so writers aren't blocked while the disk
        // flushes. Everything up to `target` was already write()n (Periodic
        // uses FlushPolicy::Flush), so syncing the descriptor covers it.
        lock.unlock();
        try {
            log->sync_written();
            synced_log = log;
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
        throw std::system_error(err, std::generic_category(), "kv: an earlier log sync failed");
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

template <class Mutex, std::size_t Shards>
void BasicEngine<Mutex, Shards>::compact() {
    // Read locks are enough: they keep writers out, and only writers change
    // the tables. log_mu_ keeps out the flusher and other compact() calls.
    const auto shard_locks = lock_all_for_read();
    const std::lock_guard log_lock(log_mu_);
    if (!log_) {
        return;
    }
    throw_if_sync_failed();

    const std::filesystem::path tmp = tmp_path(log_path_);
    std::shared_ptr<LogWriter> fresh;
    try {
        std::filesystem::remove(tmp);  // LogWriter appends, so start from nothing
        // Policy None: buffer the records and sync once at the end.
        fresh = std::make_shared<LogWriter>(tmp, FlushPolicy::None);
        for (const Shard& s : shards_) {
            s.table.for_each([&](std::string_view key, std::string_view value) {
                fresh->append(RecordType::Put, key, value);
            });
        }
        // Must be durable before the rename. Otherwise a power cut could leave
        // the log's name pointing at a file whose contents never hit the disk.
        fresh->sync();
        if (compaction_hook_) {
            compaction_hook_(CompactionStep::TmpSynced);
        }
        // Atomic: anyone opening log_path_ sees the old file or the new one,
        // never a mix and never nothing.
        std::filesystem::rename(tmp, log_path_);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        throw;  // log_ still points at the old, untouched log
    }

    // From here on the new file is the log, whatever happens next. `fresh`
    // still refers to it: a descriptor follows the file, not its name.
    fresh->set_policy(log_->policy());
    log_ = std::move(fresh);
    try {
        if (compaction_hook_) {
            compaction_hook_(CompactionStep::Renamed);
        }
        sync_parent_directory(log_path_);
    } catch (const std::system_error& e) {
        // After power loss the name may refer to the old log again, which
        // would lose writes acknowledged from now on. So refuse them.
        sync_errno_.store(e.code().value() != 0 ? e.code().value() : EIO);
        throw;
    }
}

template class BasicEngine<std::mutex, 1>;
template class BasicEngine<std::shared_mutex, 1>;
template class BasicEngine<std::mutex, 16>;
template class BasicEngine<std::shared_mutex, 16>;
template class BasicEngine<std::mutex, 64>;
template class BasicEngine<std::shared_mutex, 64>;

}  // namespace kv
