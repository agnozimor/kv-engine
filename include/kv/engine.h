#pragma once

#include <atomic>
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
// The lock type is a template parameter:
//   Engine       = BasicEngine<std::mutex>         one lock for everything
//   SharedEngine = BasicEngine<std::shared_mutex>  readers share, writers exclusive
// Only these two are instantiated (in engine.cpp).
template <class Mutex>
class BasicEngine {
public:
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

    // Not noexcept: locking a mutex can throw std::system_error.
    [[nodiscard]] std::size_t size() const;

    // What open() found in the log. All zeros for an in-memory engine.
    [[nodiscard]] const RecoveryStats& recovery_stats() const noexcept { return recovery_; }

    // fdatasyncs done by the Periodic flusher so far (for tests and monitoring).
    [[nodiscard]] std::uint64_t background_syncs() const noexcept {
        return background_syncs_.load(std::memory_order_relaxed);
    }

private:
    // Lock order: mu_ (data) first, then log_mu_ (log); never the reverse.
    // With one data lock log_mu_ is redundant for put/remove, but it is what
    // a background flusher and, on Day 4, per-shard data locks will rely on.
    mutable Mutex mu_;  // mutable: const reads still need to lock
    HashTable table_;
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

using Engine = BasicEngine<std::mutex>;
using SharedEngine = BasicEngine<std::shared_mutex>;

extern template class BasicEngine<std::mutex>;
extern template class BasicEngine<std::shared_mutex>;

}  // namespace kv
