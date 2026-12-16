# Daily notes

## Day 1 · Tue Dec 15, 2026
**Done**
- Scaffold committed (CMake, GTest, sanitizer options, clang-format/tidy).
- `kv::Engine` API (put/get/remove/size) on a temporary `std::unordered_map`, plus 8 tests
  (binary keys/values, empty key/value, overwrite, remove missing).
- docs/DESIGN.md: API, key/value types, error model, durability promises.
- GitHub Actions: gcc/clang × Debug/Release, plus an ASan+UBSan job.
- Local: gcc Debug, clang Release, and clang ASan+UBSan all green.
- CI run for b67a6b3 green: gcc/clang × Debug/Release, plus ASan+UBSan. **Day 1 done.**

**Blocked**
- Nothing. (`gh` isn't installed locally; CI status is read from the public GitHub API.)

**Next (Day 2)**
- HashTable (separate chaining, power-of-two buckets, resize at 0.75), differential test vs
  `std::unordered_map`, mutex and shared_mutex Engine variants, TSan CI job, bench harness,
  BENCHMARKS.md.

## Day 2 · Wed Dec 16, 2026
**Done**
- HashTable (chaining, power-of-two buckets, 0.75 resize), plus a differential test vs
  `std::unordered_map` (5 seeds).
- Engine on HashTable, templated over the lock: `Engine` (`std::mutex`) and `SharedEngine` (`std::shared_mutex`).
- Concurrency tests (disjoint and shared keys, both variants): 50/50 loops pass, 20 loops clean
  under TSan (gcc and clang).
- CI: TSan job (clang) with a 20× loop of the concurrency tests.
- `bench/kv_bench` harness, Day 2 baseline in BENCHMARKS.md, concurrency section in DESIGN.md.

**Finding: `std::shared_mutex` is pathologically slow on the dev VM**
- At 95% reads with 2+ threads it is ~20× slower than `std::mutex`. A bare `pthread_rwlock`
  write loop with no project code sometimes takes 8–69 s, against <50 ms for `std::mutex`.
  The cause is glibc 2.43's rwlock, KVM vCPU scheduling, or both. Correctness is unaffected.
- This matters for Day 4: the plan gives each shard a `std::shared_mutex`.

**Blocked**
- Nothing blocks Day 3. Decide how Day 4 handles the rwlock issue before sharding.

**Next (Day 3)**
- Log record format and codec, LogWriter with flush policies, `Engine::open`, WAL write path,
  recovery with torn-tail truncation, fork+SIGKILL crash test (200 loops), durability modes.
