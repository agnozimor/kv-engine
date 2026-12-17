// Throughput and latency benchmark for the Engine variants.
//
//   kv_bench --engine=E --durability=D --threads=N --ops=TOTAL --read-ratio=0.95
//            --keys=K --value-size=B --seed=S --dir=PATH --latency=0|1
//
// E: mutex, shared (one lock), sharded16, sharded64 (shared_mutex per shard),
//    mutex16, mutex64 (std::mutex per shard).
// D: memory (no log), none, periodic, every. All but memory write a log in --dir
//    (default: the current directory), which should be on a real disk: on tmpfs
//    fsync costs nothing.
// --latency=1 times every op on its own and prints percentiles. Reading the
// clock twice per op costs throughput, so measure the two in separate runs.
//
// --ops is the total across all threads (split evenly). Before timing, the
// engine is pre-filled with all K keys (so reads hit), and each thread builds
// its own op list. Only the op loop is timed, from the moment all threads are
// released together until the last one finishes. Prints one key=value line.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <latch>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "kv/engine.h"

namespace {

struct Options {
    std::string engine = "mutex";
    std::string durability = "memory";
    std::string dir = ".";
    bool latency = false;
    int threads = 1;
    std::uint64_t ops = 100'000;
    double read_ratio = 0.5;
    std::uint64_t keys = 10'000;
    std::size_t value_size = 100;
    std::uint64_t seed = 42;
};

[[noreturn]] void usage(const char* bad) {
    std::fprintf(stderr,
                 "bad argument: %s\n"
                 "usage: kv_bench [--engine=mutex|shared|sharded16|sharded64|mutex16|mutex64]\n"
                 "                [--durability=memory|none|periodic|every] [--dir=PATH]\n"
                 "                [--latency=0|1] [--threads=N] [--ops=N]\n"
                 "                [--read-ratio=0..1] [--keys=N] [--value-size=N] [--seed=N]\n",
                 bad);
    std::exit(2);
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto eq = arg.find('=');
        if (!arg.starts_with("--") || eq == std::string_view::npos) {
            usage(argv[i]);
        }
        const std::string_view name = arg.substr(2, eq - 2);
        const std::string value(arg.substr(eq + 1));
        char* end = nullptr;
        if (name == "engine") {
            o.engine = value;
            continue;  // checked in main()
        }
        if (name == "durability") {
            o.durability = value;
            if (value != "memory" && value != "none" && value != "periodic" && value != "every") {
                usage(argv[i]);
            }
            continue;
        }
        if (name == "dir") {
            o.dir = value;
            continue;
        }
        if (name == "read-ratio") {
            o.read_ratio = std::strtod(value.c_str(), &end);
        } else {
            const unsigned long long n = std::strtoull(value.c_str(), &end, 10);
            if (name == "threads") {
                o.threads = static_cast<int>(n);
            } else if (name == "latency") {
                o.latency = n != 0;
            } else if (name == "ops") {
                o.ops = n;
            } else if (name == "keys") {
                o.keys = n;
            } else if (name == "value-size") {
                o.value_size = static_cast<std::size_t>(n);
            } else if (name == "seed") {
                o.seed = n;
            } else {
                usage(argv[i]);
            }
        }
        if (end == value.c_str() || *end != '\0') {
            usage(argv[i]);
        }
    }
    if (o.threads < 1 || o.keys < 1 || o.read_ratio < 0.0 || o.read_ratio > 1.0) {
        usage("value out of range");
    }
    return o;
}

struct Op {
    std::uint32_t key;
    bool read;
};

struct Result {
    double seconds = 0;
    std::size_t read_bytes = 0;               // printed, so the compiler can't drop the reads
    std::vector<std::uint32_t> latency_ns{};  // sorted; empty without --latency=1
};

// Nearest-rank percentile of sorted samples: the smallest value that at least
// a fraction q of all samples don't exceed.
std::uint32_t percentile(const std::vector<std::uint32_t>& sorted, double q) {
    const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<double>(sorted.size())));
    return sorted[std::max<std::size_t>(rank, 1) - 1];
}

// Creates the engine, in memory or on a log file that is deleted at the end.
template <class E>
class BenchEngine {
public:
    explicit BenchEngine(const Options& o) {
        if (o.durability == "memory") {
            engine_ = std::make_unique<E>();
            return;
        }
        path_ = std::filesystem::path(o.dir) / ("kv_bench_" + std::to_string(::getpid()) + ".log");
        std::filesystem::remove(path_);
        // Pre-filling under EveryWrite would fsync once per key. Fill the log
        // without fsyncs, then reopen it in the mode under test.
        {
            auto filler = E::open(path_, {.durability = kv::Durability::None});
            fill(*filler, o);
        }
        engine_ =
            E::open(path_, {.durability = o.durability == "none"    ? kv::Durability::None
                                          : o.durability == "every" ? kv::Durability::EveryWrite
                                                                    : kv::Durability::Periodic});
    }
    ~BenchEngine() {
        engine_.reset();
        if (!path_.empty()) {
            std::error_code ignored;
            std::filesystem::remove(path_, ignored);
        }
    }
    BenchEngine(const BenchEngine&) = delete;
    BenchEngine& operator=(const BenchEngine&) = delete;

    static void fill(E& e, const Options& o) {
        const std::string value(o.value_size, 'v');
        for (std::uint64_t k = 0; k < o.keys; ++k) {
            e.put("key" + std::to_string(k), value);
        }
    }
    E& operator*() { return *engine_; }

private:
    std::unique_ptr<E> engine_;
    std::filesystem::path path_;
};

template <class E>
Result run(const Options& o) {
    BenchEngine<E> holder(o);
    E& engine = *holder;
    if (o.durability == "memory") {
        BenchEngine<E>::fill(engine, o);
    }
    std::vector<std::string> keys;
    keys.reserve(o.keys);
    const std::string value(o.value_size, 'v');
    for (std::uint64_t k = 0; k < o.keys; ++k) {
        keys.push_back("key" + std::to_string(k));
    }

    const auto nthreads = static_cast<std::size_t>(o.threads);
    std::vector<std::vector<Op>> plans(nthreads);
    for (std::size_t t = 0; t < nthreads; ++t) {
        // Split ops evenly; the first (ops % threads) threads take one extra.
        const std::uint64_t n = o.ops / nthreads + (t < o.ops % nthreads ? 1 : 0);
        std::mt19937_64 rng(o.seed + t);  // different stream per thread, reproducible
        std::uniform_int_distribution<std::uint64_t> pick(0, o.keys - 1);
        std::bernoulli_distribution is_read(o.read_ratio);
        plans[t].reserve(n);
        for (std::uint64_t i = 0; i < n; ++i) {
            plans[t].push_back({static_cast<std::uint32_t>(pick(rng)), is_read(rng)});
        }
    }

    // +1: the main thread also arrives, then starts the clock.
    std::latch ready(o.threads + 1);
    std::latch go(1);
    std::vector<std::thread> threads;
    std::vector<std::size_t> read_bytes(nthreads);
    // One vector per thread, so recording a sample needs no synchronization.
    std::vector<std::vector<std::uint32_t>> samples(nthreads);
    for (std::size_t t = 0; t < nthreads; ++t) {
        threads.emplace_back([&, t] {
            std::size_t local = 0;
            const auto run_op = [&](const Op& op) {
                if (op.read) {
                    if (auto v = engine.get(keys[op.key])) {
                        local += v->size();
                    }
                } else {
                    engine.put(keys[op.key], value);
                }
            };
            std::vector<std::uint32_t> mine;
            if (o.latency) {
                mine.reserve(plans[t].size());  // no reallocation while timing
            }
            ready.arrive_and_wait();
            go.wait();
            if (o.latency) {
                for (const Op& op : plans[t]) {
                    const auto t0 = std::chrono::steady_clock::now();
                    run_op(op);
                    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - t0)
                                        .count();
                    // u32 holds up to 4.29 s; clamp anything longer.
                    mine.push_back(static_cast<std::uint32_t>(
                        std::min<std::int64_t>(ns, std::numeric_limits<std::uint32_t>::max())));
                }
            } else {
                for (const Op& op : plans[t]) {
                    run_op(op);
                }
            }
            samples[t] = std::move(mine);
            read_bytes[t] = local;
        });
    }
    ready.arrive_and_wait();
    const auto start = std::chrono::steady_clock::now();
    go.count_down();
    for (auto& th : threads) {
        th.join();
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    std::size_t total = 0;
    for (std::size_t b : read_bytes) {
        total += b;
    }
    std::vector<std::uint32_t> merged;
    for (const auto& v : samples) {
        merged.insert(merged.end(), v.begin(), v.end());
    }
    std::sort(merged.begin(), merged.end());
    return {elapsed.count(), total, std::move(merged)};
}

}  // namespace

int main(int argc, char** argv) {
    const Options o = parse(argc, argv);
    Result r;
    if (o.engine == "mutex") {
        r = run<kv::Engine>(o);
    } else if (o.engine == "shared") {
        r = run<kv::SharedEngine>(o);
    } else if (o.engine == "sharded16") {
        r = run<kv::ShardedEngine<16>>(o);
    } else if (o.engine == "sharded64") {
        r = run<kv::ShardedEngine<64>>(o);
    } else if (o.engine == "mutex16") {
        r = run<kv::ShardedMutexEngine<16>>(o);
    } else if (o.engine == "mutex64") {
        r = run<kv::ShardedMutexEngine<64>>(o);
    } else {
        usage(o.engine.c_str());
    }
    std::printf(
        "engine=%s durability=%s threads=%d ops=%llu read_ratio=%.2f keys=%llu value_size=%zu "
        "seed=%llu seconds=%.6f ops_per_sec=%.0f read_bytes=%zu",
        o.engine.c_str(), o.durability.c_str(), o.threads, static_cast<unsigned long long>(o.ops),
        o.read_ratio, static_cast<unsigned long long>(o.keys), o.value_size,
        static_cast<unsigned long long>(o.seed), r.seconds, static_cast<double>(o.ops) / r.seconds,
        r.read_bytes);
    if (!r.latency_ns.empty()) {
        std::printf(" p50_ns=%u p99_ns=%u p999_ns=%u", percentile(r.latency_ns, 0.50),
                    percentile(r.latency_ns, 0.99), percentile(r.latency_ns, 0.999));
    }
    std::printf("\n");
}
