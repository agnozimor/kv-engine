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

## Day 3 · done early, Wed Dec 16, 2026
**Done**
- VM upgraded to 8 vCPUs / 15 GiB. The Day 2 baseline was re-run (BENCHMARKS.md).
  `shared_mutex` is still ~10× slower at 95% reads with no oversubscription.
- Log record codec (CRC-32, little-endian), `LogWriter` (None/Flush/Fsync), `Engine::open`,
  log-then-apply write path, lock order (data, then log) in DESIGN.md.
- Recovery: replay, stop at the first bad record, truncate and fsync, `recovery_stats()`.
- `tests/crash_test`: fork + SIGKILL, 200 runs each for EveryWrite / None / Periodic, 0 failures.
  A mutation check (buffered writes) showed the test catches lost acks.
- `Durability::Periodic` (jthread flusher, sticky sync error), clean shutdown in the destructor.
- All 78 tests green: gcc/clang Debug, Release, ASan+UBSan, TSan (gcc and clang).
  New concurrency tests looped 50× normally and 20× under TSan.

**Bugs found on the way**
- Recovery read a record's size after moving its value out, so only one record replayed.
  Caught by the recovery tests.
- Crash test: the pipe filled at 16,384 acks and blocked the child. The parent now drains it
  while waiting.
- The flusher read `log_->size()` before taking the log lock. Caught by looping under TSan.

**Notes**
- `/tmp` is tmpfs (fsync is a no-op), so the crash test runs in the build dir (ext4). Even
  there, fdatasync takes ~5 µs: the VM's disk likely acks flushes from the host's cache.

**Blocked**
- Nothing. Open question for Day 4: the plan gives each shard a `std::shared_mutex`, which is
  slow on this VM.

**Next (Day 4)**
- Sharding (16 and 64 shards), rerunning concurrency and crash tests sharded, `compact()` with
  crash tests around the rename.


## Day 4 · done early, Thu Dec 17, 2026
**Done**
- Sharding: `BasicEngine<Mutex, Shards>` with 16 and 64 shards, one log. Built with both
  `std::shared_mutex` (the plan) and `std::mutex` (faster on this VM); Day 5's numbers decide
  which one the README recommends.
- `compact()`: tmp file, fdatasync, rename, directory fsync. Tested with SIGKILL before and after
  the rename, injected errors at both points, and `crash_test --compact` (200 runs × 4 modes).
- All engine, WAL, recovery, concurrency and crash tests run on every variant.
- `kv_bench` gained all engines, durability modes and latency percentiles; `bench/run_matrix.py`
  runs the Day 5 matrix and can be stopped and resumed.

**Bugs found on the way**
- Periodic flusher (from Day 3): it read "synced so far" when its thread first ran, so a write
  acked before that counted as synced and stayed unsynced until the next write. Now fixed in
  `open()`, with a regression test.
- The crash test ran in `/tmp` (tmpfs), although the Day 3 notes say it used ext4. It now runs in the
  build dir.
- So Day 3's "fdatasync takes ~5 µs on ext4" was wrong. It takes ~2.6 ms: `EveryWrite` manages
  ~400 writes/s.
- `open()` now fsyncs the log and its directory, so a new or just-renamed log can't lose its
  name on power loss.

**Blocked / to decide**
- `EveryWrite` with 1M ops at 50% reads needs ~22 min per run, ~26 h for all 72 runs. That doesn't
  fit before the deadline, so `run_matrix.py` leaves it out unless given `--include-slowest`.
- Known gap: if an append fails halfway (disk full), `put` throws, but its record stays in the
  LogWriter buffer and goes out with the next successful write.

**Next (Day 5)**
- Medians and plots from `bench/results/matrix.csv` (matplotlib isn't installed yet), `perf` profile,
  `kvcli`, README, install target, tag v1.0.0.
