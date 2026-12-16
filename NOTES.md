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

## Day 2 · Wed Dec 16, 2026 (in progress)
**Done so far**
- HashTable + differential test, Engine on HashTable, mutex/shared_mutex variants.
- Concurrency tests (disjoint + shared keys, both variants): 50/50 loops pass; 20 loops clean under TSan.

**Finding: glibc 2.43 rwlock stalls under write-only contention**
- `SharedEngine` DisjointKeys (all writes, 8 threads, 6 cores) normally takes ~80 ms but
  sometimes takes 6–56 s, with very high sys time (futex wait/wake churn).
- Reproduced outside the project with a bare `std::shared_mutex` and with raw
  `pthread_rwlock_wrlock` (one rep: 69 s). `std::mutex` never goes over 50 ms. Correctness is unaffected.
- This will skew write-heavy benchmarks for the shared_mutex variant and sharded engine; decide how to handle before benchmarking.
