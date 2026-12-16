// Throughput benchmark for the in-memory Engine variants.
//
//   kv_bench --engine=mutex|shared --threads=N --ops=TOTAL --read-ratio=0.95
//            --keys=K --value-size=B --seed=S
//
// --ops is the total across all threads (split evenly). Before timing, the
// engine is pre-filled with all K keys (so reads hit), and each thread builds
// its own op list. Only the op loop is timed, from the moment all threads are
// released together until the last one finishes. Prints one key=value line.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "kv/engine.h"

namespace {

struct Options {
    std::string engine = "mutex";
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
                 "usage: kv_bench [--engine=mutex|shared] [--threads=N] [--ops=N]\n"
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
            if (o.engine != "mutex" && o.engine != "shared") {
                usage(argv[i]);
            }
            continue;
        }
        if (name == "read-ratio") {
            o.read_ratio = std::strtod(value.c_str(), &end);
        } else {
            const unsigned long long n = std::strtoull(value.c_str(), &end, 10);
            if (name == "threads") {
                o.threads = static_cast<int>(n);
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
    double seconds;
    std::size_t read_bytes;  // printed, so the compiler can't drop the reads
};

template <class E>
Result run(const Options& o) {
    E engine;
    std::vector<std::string> keys;
    keys.reserve(o.keys);
    const std::string value(o.value_size, 'v');
    for (std::uint64_t k = 0; k < o.keys; ++k) {
        keys.push_back("key" + std::to_string(k));
        engine.put(keys.back(), value);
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
    for (std::size_t t = 0; t < nthreads; ++t) {
        threads.emplace_back([&, t] {
            std::size_t local = 0;
            ready.arrive_and_wait();
            go.wait();
            for (const Op& op : plans[t]) {
                if (op.read) {
                    if (auto v = engine.get(keys[op.key])) {
                        local += v->size();
                    }
                } else {
                    engine.put(keys[op.key], value);
                }
            }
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
    return {elapsed.count(), total};
}

}  // namespace

int main(int argc, char** argv) {
    const Options o = parse(argc, argv);
    const Result r = o.engine == "mutex" ? run<kv::Engine>(o) : run<kv::SharedEngine>(o);
    std::printf(
        "engine=%s threads=%d ops=%llu read_ratio=%.2f keys=%llu value_size=%zu seed=%llu "
        "seconds=%.6f ops_per_sec=%.0f read_bytes=%zu\n",
        o.engine.c_str(), o.threads, static_cast<unsigned long long>(o.ops), o.read_ratio,
        static_cast<unsigned long long>(o.keys), o.value_size,
        static_cast<unsigned long long>(o.seed), r.seconds, static_cast<double>(o.ops) / r.seconds,
        r.read_bytes);
}
