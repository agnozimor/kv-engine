# Benchmarks

## Machine
| | |
|---|---|
| CPU | Intel Core Ultra 9 285H, as a **KVM guest with 6 vCPUs** (1 thread per core) |
| RAM | 7.2 GiB |
| OS | Ubuntu 26.04.1 LTS, kernel 7.0.0-38-generic, glibc 2.43 |
| Compiler | g++ 15.2.0 |
| Flags | `-O3 -DNDEBUG` (CMake Release), `-std=c++20` |

8 threads is more than the 6 vCPUs, so the 8-thread rows are oversubscribed.

## Day 2 baseline: global `std::mutex` vs `std::shared_mutex`
Command: `build-rel/bench/kv_bench --engine={mutex,shared} --threads=T --read-ratio=R --ops=100000`
(10,000 pre-filled keys, 100-byte values, seed 42). Each cell is the median of 3 runs, in
**millions of ops/sec** (total across all threads).

| Threads | mutex 50% reads | shared 50% reads | mutex 95% reads | shared 95% reads |
|--:|--:|--:|--:|--:|
| 1 | 21.0 | 15.3 | 19.4 | 18.1 |
| 2 | 7.3 | 2.0 | 7.9 | 0.26 |
| 4 | 5.0 | 2.0 | 6.8 | 0.35 |
| 8 | 4.4 | 3.2 | 5.9 | 0.46 |

**What this shows**
- With one global lock, adding threads makes throughput *drop*. Each op takes well under
  a microsecond, so threads spend most of their time handing the lock back and forth, and
  each handoff moves the lock's cache line between cores. Sharding (Day 4) addresses this.
- `std::shared_mutex` is far slower here, worst of all at 95% reads, the case it is meant
  to help (~20× slower than `std::mutex`). It is not a bug in the engine. A bare
  `pthread_rwlock_wrlock`/`unlock` loop (8 threads × 5,000 ops) with no engine code
  sometimes takes **8–69 s** on this machine, against <50 ms for `std::mutex`, with most of
  the time spent in the kernel (futex wait/wake). libstdc++'s `std::shared_mutex` is a thin
  wrapper around `pthread_rwlock`. The cause could be glibc 2.43's rwlock, vCPU scheduling
  under KVM (a vCPU holding the lock gets descheduled), or both. These runs can't separate them.
- 100,000 ops finish in 5–40 ms, so runs vary ±30%. The Day 5 runs use 1M ops as well.
