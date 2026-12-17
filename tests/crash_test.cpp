// Kill-and-recover test (Linux: needs fork and SIGKILL).
//
// Each run: fork a child that opens an engine and writes k0, k1, k2, ... For
// every put() that returns, the child sends its index to the parent through a
// pipe, so the parent knows exactly which writes were acknowledged. After a
// random delay the parent kills the child with SIGKILL (no destructors, no
// flush), reopens the log itself and checks:
//   1. every acknowledged key k0..k(acked-1) is present with its value;
//   2. nothing else appears, except possibly k(acked): that write can reach
//      the log just before the kill and before its ack reaches the pipe.
//
// Usage: crash_test [--runs=N] [--durability=every|none|periodic] [--engine=E]
//                   [--max-delay-ms=M] [--seed=S] [--compact]
//
// With --compact, a second thread in the child calls compact() over and over,
// so kills also land inside compactions. The child then rewrites one extra key,
// "churn", before every k<i>, which gives compaction something to drop.
// E: mutex, shared (one lock) or sharded16, sharded64, mutex16, mutex64.
// Works in the current directory, not /tmp: /tmp is often tmpfs, where fsync
// does nothing.
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <thread>

#include "kv/engine.h"

namespace fs = std::filesystem;

namespace {

struct Options {
    int runs = 200;
    kv::Durability durability = kv::Durability::EveryWrite;
    std::string engine = "mutex";
    int max_delay_ms = 30;
    bool compact = false;
    std::uint64_t seed = 0;  // 0 = pick from the clock (printed for reruns)
};

std::string key(std::uint32_t i) { return "k" + std::to_string(i); }
// Varying length, so records straddle page and buffer boundaries differently.
std::string value(std::uint32_t i) {
    return std::string(1 + i % 97, 'a' + static_cast<char>(i % 26));
}

[[noreturn]] void die(const char* what) {
    std::perror(what);
    std::exit(2);
}

// Child: write forever until killed. Uses _exit so no parent state
// (gtest-free, but still: buffered stdio, atexit handlers) is run twice.
template <class E>
[[noreturn]] void child(const fs::path& log, const Options& o, int ack_fd) {
    try {
        auto e = E::open(log, {.durability = o.durability});
        std::jthread compactor;  // never joined: the process gets killed
        if (o.compact) {
            compactor = std::jthread([&e] {
                try {
                    for (;;) {
                        e->compact();
                        // Leave the writer some room: one compaction takes ~7 ms.
                        std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    }
                } catch (const std::exception& ex) {
                    std::fprintf(stderr, "child compactor: %s\n", ex.what());
                    ::_exit(5);
                }
            });
        }
        for (std::uint32_t i = 0;; ++i) {
            if (o.compact) {
                e->put("churn", std::to_string(i));
            }
            e->put(key(i), value(i));
            // 4-byte writes to a pipe are atomic (below PIPE_BUF), so the
            // parent never sees half an index.
            if (::write(ack_fd, &i, sizeof i) != static_cast<ssize_t>(sizeof i)) {
                ::_exit(3);
            }
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "child: %s\n", ex.what());
        ::_exit(4);
    }
}

struct RunResult {
    bool ok = true;
    std::uint64_t acked = 0;      // number of acknowledged puts
    bool extra = false;           // k(acked) present though unacked
    std::uint64_t truncated = 0;  // bytes recovery cut off
    bool compacted = false;       // the recovered log had been compacted
};

// Parses the stream of 4-byte indices the child sends.
struct AckReader {
    int fd;
    int run;
    RunResult& res;
    std::uint32_t idx = 0;
    std::uint32_t got = 0;  // bytes of `idx` read so far

    // One read(); returns false on EOF or error.
    bool read_some() {
        char buf[4096];
        ssize_t n = 0;
        do {
            n = ::read(fd, buf, sizeof buf);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) {
            return false;
        }
        for (ssize_t i = 0; i < n; ++i) {
            std::memcpy(reinterpret_cast<char*>(&idx) + got, &buf[i], 1);
            if (++got == sizeof idx) {
                if (idx != res.acked) {
                    std::fprintf(stderr, "run %d: ack out of order (%u, expected %llu)\n", run, idx,
                                 static_cast<unsigned long long>(res.acked));
                    res.ok = false;
                }
                res.acked = idx + 1ULL;
                got = 0;
            }
        }
        return true;
    }
};

template <class E>
RunResult run_once(const Options& o, const fs::path& dir, std::mt19937_64& rng, int run) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path log = dir / "log";

    int fds[2];
    if (::pipe(fds) != 0) {
        die("pipe");
    }
    std::fflush(nullptr);  // don't let the child inherit unflushed stdio
    const pid_t pid = ::fork();
    if (pid < 0) {
        die("fork");
    }
    if (pid == 0) {
        ::close(fds[0]);
        child<E>(log, o, fds[1]);
    }
    ::close(fds[1]);

    const auto delay = std::chrono::microseconds(
        std::uniform_int_distribution<int>(0, o.max_delay_ms * 1000)(rng));
    const auto deadline = std::chrono::steady_clock::now() + delay;

    RunResult res;
    AckReader acks{fds[0], run, res};
    // Keep draining acks while waiting. Otherwise the child fills the pipe
    // (64 KiB = 16,384 acks), blocks in write(), and most kills would land
    // while it is stuck there instead of in the middle of a log write.
    for (;;) {
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::steady_clock::duration::zero()) {
            break;
        }
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(left).count();
        const timespec ts{static_cast<time_t>(ns / 1'000'000'000),
                          static_cast<long>(ns % 1'000'000'000)};
        pollfd pfd{fds[0], POLLIN, 0};
        if (::ppoll(&pfd, 1, &ts, nullptr) > 0 && !acks.read_some()) {
            break;  // EOF: the child died on its own; reported below
        }
    }
    ::kill(pid, SIGKILL);
    // EOF arrives once the child is dead, since the parent closed its copy
    // of the write end.
    while (acks.read_some()) {
    }
    ::close(fds[0]);

    int status = 0;
    if (::waitpid(pid, &status, 0) != pid) {
        die("waitpid");
    }
    if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
        std::fprintf(stderr, "run %d: child exited by itself (status %d)\n", run, status);
        res.ok = false;
        return res;
    }

    auto e = E::open(log, {.durability = o.durability});
    res.truncated = e->recovery_stats().bytes_truncated;
    for (std::uint32_t i = 0; i < res.acked; ++i) {
        const auto v = e->get(key(i));
        if (v != value(i)) {
            std::fprintf(stderr, "run %d: acked key %s %s\n", run, key(i).c_str(),
                         v ? "has the wrong value" : "is MISSING");
            res.ok = false;
        }
    }
    const auto n = static_cast<std::uint32_t>(res.acked);
    if (const auto v = e->get(key(n))) {
        res.extra = true;
        if (*v != value(n)) {
            std::fprintf(stderr, "run %d: unacked key %s has a wrong value\n", run, key(n).c_str());
            res.ok = false;
        }
    }
    std::size_t expect_size = res.acked + (res.extra ? 1 : 0);
    if (o.compact) {
        // churn=i is written just before k<i>, so it must hold the index of the
        // last acked put or the one after it.
        const std::uint64_t keys = expect_size;
        const auto churn = e->get("churn");
        const bool last = res.acked > 0 && churn == std::to_string(res.acked - 1) && !res.extra;
        const bool next = churn == std::to_string(res.acked);
        if (!last && !next && !(res.acked == 0 && !churn)) {
            std::fprintf(stderr, "run %d: churn is %s after %llu acks\n", run,
                         churn.value_or("<absent>").c_str(),
                         static_cast<unsigned long long>(res.acked));
            res.ok = false;
        }
        expect_size += churn ? 1 : 0;
        // Uncompacted, the log has at least one churn record per k<i>.
        res.compacted = e->recovery_stats().records_applied < 2 * keys;
    }
    if (e->size() != expect_size) {
        std::fprintf(stderr, "run %d: %zu keys recovered, expected %zu\n", run, e->size(),
                     expect_size);
        res.ok = false;
    }
    return res;
}

template <class E>
int run_all(const Options& o) {
    std::mt19937_64 rng(o.seed);
    const fs::path dir = fs::current_path() / ("kv_crash_" + std::to_string(::getpid()));
    int failures = 0;
    int extras = 0;
    int torn = 0;
    int compacted = 0;
    std::uint64_t min_acked = UINT64_MAX;
    std::uint64_t max_acked = 0;
    std::uint64_t sum_acked = 0;
    for (int r = 0; r < o.runs; ++r) {
        const RunResult res = run_once<E>(o, dir, rng, r);
        failures += res.ok ? 0 : 1;
        extras += res.extra ? 1 : 0;
        torn += res.truncated > 0 ? 1 : 0;
        compacted += res.compacted ? 1 : 0;
        min_acked = std::min(min_acked, res.acked);
        max_acked = std::max(max_acked, res.acked);
        sum_acked += res.acked;
    }
    fs::remove_all(dir);
    std::printf(
        "crash_test engine=%s durability=%s runs=%d seed=%llu: %d failed; acked puts per run "
        "min=%llu avg=%llu max=%llu; runs with an unacked write recovered=%d; runs with a "
        "torn tail truncated=%d\n",
        o.engine.c_str(),
        o.durability == kv::Durability::EveryWrite ? "every"
        : o.durability == kv::Durability::None     ? "none"
                                                   : "periodic",
        o.runs, static_cast<unsigned long long>(o.seed), failures,
        static_cast<unsigned long long>(min_acked),
        static_cast<unsigned long long>(o.runs > 0 ? sum_acked / static_cast<unsigned>(o.runs) : 0),
        static_cast<unsigned long long>(max_acked), extras, torn);
    if (o.compact) {
        std::printf("runs recovered from a compacted log=%d\n", compacted);
        if (compacted == 0 && o.runs >= 20) {
            std::printf("compaction was never exercised\n");
            return 1;
        }
    }
    return failures == 0 ? 0 : 1;
}

bool flag(std::string_view arg, std::string_view name, std::string_view& out) {
    if (arg.substr(0, name.size()) == name) {
        out = arg.substr(name.size());
        return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        std::string_view v;
        if (a == "--compact") {
            o.compact = true;
        } else if (flag(a, "--runs=", v)) {
            o.runs = std::atoi(std::string(v).c_str());
        } else if (flag(a, "--durability=", v)) {
            if (v == "every") {
                o.durability = kv::Durability::EveryWrite;
            } else if (v == "none") {
                o.durability = kv::Durability::None;
            } else if (v == "periodic") {
                o.durability = kv::Durability::Periodic;
            } else {
                std::fprintf(stderr, "bad --durability\n");
                return 2;
            }
        } else if (flag(a, "--engine=", v)) {
            o.engine = std::string(v);
        } else if (flag(a, "--max-delay-ms=", v)) {
            o.max_delay_ms = std::atoi(std::string(v).c_str());
        } else if (flag(a, "--seed=", v)) {
            o.seed = std::strtoull(std::string(v).c_str(), nullptr, 10);
        } else {
            std::fprintf(stderr, "unknown flag %s\n", argv[i]);
            return 2;
        }
    }
    if (o.seed == 0) {
        o.seed =
            static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    if (o.engine == "mutex") {
        return run_all<kv::Engine>(o);
    }
    if (o.engine == "shared") {
        return run_all<kv::SharedEngine>(o);
    }
    if (o.engine == "sharded16") {
        return run_all<kv::ShardedEngine<16>>(o);
    }
    if (o.engine == "sharded64") {
        return run_all<kv::ShardedEngine<64>>(o);
    }
    if (o.engine == "mutex16") {
        return run_all<kv::ShardedMutexEngine<16>>(o);
    }
    if (o.engine == "mutex64") {
        return run_all<kv::ShardedMutexEngine<64>>(o);
    }
    std::fprintf(stderr, "bad --engine\n");
    return 2;
}
