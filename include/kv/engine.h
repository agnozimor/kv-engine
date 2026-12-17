#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

#include "kv/hash_table.h"
#include "kv/log_writer.h"
#include "kv/recovery.h"

namespace kv {

// How far a write has travelled when put()/remove() returns (see DESIGN.md).
enum class Durability {
    None,        // in the OS page cache: survives kill -9, not power loss
    EveryWrite,  // fdatasync'ed before returning: survives power loss
    Periodic,    // like None, plus a background fdatasync every sync_interval:
                 // power loss costs at most about one interval of writes
};

struct Options {
    Durability durability = Durability::EveryWrite;
    std::chrono::milliseconds sync_interval{100};  // used only by Periodic
};

// Thread-safe in-memory key-value store. Keys and values are arbitrary byte
// strings (embedded '\0' allowed). Callers pass views in; get() returns an
// owned copy, made while the lock is held, so the result stays valid after
// other threads write.
//
// The data is split into `Shards` independent hash tables, each with its own
// lock; a key's hash picks its shard, so threads working on different shards
// don't wait for each other. All shards share one log.
//
// Only the aliases below the class are instantiated (in engine.cpp).
template <class Mutex, std::size_t Shards = 1>
class BasicEngine {
    static_assert(std::has_single_bit(Shards), "shard count must be a power of two");

public:
    static constexpr std::size_t kShards = Shards;

    // Purely in-memory engine: no log, nothing survives destruction.
    BasicEngine() = default;
    // Clean shutdown: stops the Periodic flusher, then fdatasyncs the log, so
    // everything acknowledged before destruction survives power loss.
    ~BasicEngine();

    BasicEngine(const BasicEngine&) = delete;
    BasicEngine& operator=(const BasicEngine&) = delete;

    // Engine backed by a write-ahead log at `path`, created if missing.
    // An existing log is replayed first; a torn or corrupt tail is truncated
    // (see recovery_stats()). Throws std::system_error on I/O errors.
    [[nodiscard]] static std::unique_ptr<BasicEngine> open(const std::filesystem::path& path,
                                                           Options options = {});

    // Inserts or overwrites. With a log, the record is appended (and flushed
    // per Options::durability) before the change becomes visible; if logging
    // throws, the engine is unchanged. If a background sync has failed, this
    // throws that error (std::system_error) and changes nothing.
    void put(std::string_view key, std::string_view value);

    // Returns the value, or std::nullopt if the key is absent.
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;

    // Returns true if the key existed and was removed.
    bool remove(std::string_view key);

    // Locks every shard, so the count is exact at one instant even while other
    // threads write; that makes it slow on many shards.
    // Not noexcept: locking a mutex can throw std::system_error.
    [[nodiscard]] std::size_t size() const;

    // What open() found in the log. All zeros for an in-memory engine.
    [[nodiscard]] const RecoveryStats& recovery_stats() const noexcept { return recovery_; }

    // fdatasyncs done by the Periodic flusher so far (for tests and monitoring).
    [[nodiscard]] std::uint64_t background_syncs() const noexcept {
        return background_syncs_.load(std::memory_order_relaxed);
    }

private:
    // Each shard starts on its own cache line. Otherwise two shards' locks
    // could share one, and threads using different shards would still slow
    // each other down ("false sharing").
    struct alignas(64) Shard {
        mutable Mutex mu;  // mutable: const reads still need to lock
        HashTable table;
    };
    // shared_lock if Mutex supports it, else an exclusive lock.
    using ReadLock = std::conditional_t<std::is_same_v<Mutex, std::shared_mutex>,
                                        std::shared_lock<Mutex>, std::unique_lock<Mutex>>;

    [[nodiscard]] static std::size_t shard_index(std::string_view key) noexcept;
    [[nodiscard]] Shard& shard_for(std::string_view key) noexcept {
        return shards_[shard_index(key)];
    }
    [[nodiscard]] const Shard& shard_for(std::string_view key) const noexcept {
        return shards_[shard_index(key)];
    }
    // Read-locks all shards, in index order.
    [[nodiscard]] std::array<ReadLock, Shards> lock_all_for_read() const;

    // Lock order: shard lock(s) first, in increasing index, then log_mu_;
    // never the reverse.
    std::array<Shard, Shards> shards_;
    std::mutex log_mu_;
    std::optional<LogWriter> log_;  // empty for an in-memory engine
    RecoveryStats recovery_;

    // Periodic mode. The flusher takes only log_mu_ (allowed by the lock
    // order). An fdatasync failure there has no caller to throw to, so it is
    // stored and rethrown by the next put/remove.
    void flusher_loop(std::stop_token stop, std::chrono::milliseconds interval);
    void throw_if_sync_failed() const;
    std::condition_variable_any flusher_cv_;  // _any: waits with a stop_token
    std::atomic<int> sync_errno_{0};
    std::atomic<std::uint64_t> background_syncs_{0};
    std::jthread flusher_;  // last member: started after everything it uses
};

// One lock for everything; SharedEngine lets readers share it.
using Engine = BasicEngine<std::mutex>;
using SharedEngine = BasicEngine<std::shared_mutex>;

// ShardedEngine uses a std::shared_mutex per shard, ShardedMutexEngine a
// std::mutex. Which one is faster depends on the machine (see BENCHMARKS.md).
// N must be 16 or 64.
template <std::size_t N>
using ShardedEngine = BasicEngine<std::shared_mutex, N>;
template <std::size_t N>
using ShardedMutexEngine = BasicEngine<std::mutex, N>;

extern template class BasicEngine<std::mutex, 1>;
extern template class BasicEngine<std::shared_mutex, 1>;
extern template class BasicEngine<std::mutex, 16>;
extern template class BasicEngine<std::shared_mutex, 16>;
extern template class BasicEngine<std::mutex, 64>;
extern template class BasicEngine<std::shared_mutex, 64>;

}  // namespace kv
