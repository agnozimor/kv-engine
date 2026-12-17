# KV Storage Engine (C++20) — Sprint Plan to v1.0.0

Deadline: **Sat Dec 19, 2026** — tag `v1.0.0`. Nothing is cut; every item below ships.
Machine: Ubuntu VM, 8 vCPUs, 15 GiB (was 6 CPUs until Dec 16). Crash test needs `fork` and `kill -9` (Linux only).
Rule: a day is finished when its "Done when" line is true and CI is green.

## Day 1 · Tue Dec 15 · Tooling and design
- [x] Repo with `include/`, `src/`, `tests/`, `bench/`, `examples/`, top-level `CMakeLists.txt` (C++20, `-Wall -Wextra -Wpedantic -Werror`) — already exists
- [x] GoogleTest via `FetchContent`; tests wired into `ctest` — already exists
- [x] CMake options `ENABLE_ASAN`, `ENABLE_UBSAN`, `ENABLE_TSAN` — already exist
- [x] `.clang-format` and `.clang-tidy`
- [x] GitHub Actions: gcc + clang on Ubuntu, Debug + Release, running `ctest`; separate ASan+UBSan job
- [x] `docs/DESIGN.md` (one page): API, key/value types, error model, what "durable" will mean
- [x] API: `put(std::string_view key, std::string_view value)`, `get(key) -> std::optional<std::string>`, `remove(key) -> bool`, `size()`
**Done when:** tests pass in CI on both compilers, and DESIGN.md is committed.

## Day 2 · Wed Dec 16 · Hash table, thread-safe engine, first benchmark
Hash table
- [x] `HashTable`: separate chaining, power-of-two buckets, resize at load factor 0.75
- [x] `put`, `get`, `erase`, `size`, plus `for_each` (needed for snapshots later)
- [x] Move semantics for values; no copies on lookup via `std::string_view`
- [x] Unit tests: insert, overwrite, delete missing key, empty key/value, 1 MB value, binary bytes incl. `\0`
- [x] Resize test: 100,000 keys, all still readable
- [x] Differential test: 100,000 random ops (fixed seed) vs `std::unordered_map`, compare after every op, 5 seeds
- [x] ASan + UBSan locally and in CI
Engine
- [x] `Engine` wraps table behind one `std::mutex`
- [x] Second variant with `std::shared_mutex`; both behind a template or flag
- [x] Concurrency tests: 8 threads disjoint keys; 8 threads on 100 shared keys; final state matches a model (loop 20–50 times)
- [x] TSan job in CI
Benchmark
- [x] `bench/` harness: flags for threads, ops, read ratio, key count, seed; reports ops/sec
- [x] Baseline: 100,000 ops at 1/2/4/8 threads, 50% and 95% reads
- [x] `BENCHMARKS.md` with machine spec (CPU, cores, RAM, OS, compiler, flags) and numbers
**Done when:** differential test passes for 5 seeds, TSan clean in CI, BENCHMARKS.md has a mutex vs shared_mutex table.

## Day 3 · Thu Dec 17 · Log format, WAL, recovery, crash test, durability modes
Log format
- [x] Layout: `crc32 (u32) | type (u8: PUT/DELETE) | key_len (u32) | val_len (u32) | key | value`, little-endian, CRC over everything after the CRC field
- [x] `encode(record) -> bytes`, `decode(bytes) -> std::optional<Record>` (empty on short/corrupt)
- [x] Tests: round-trip, flipped bit fails CRC, truncated returns empty, zero-length key/value
- [x] `LogWriter` appending records with flush policy (`None`, `Flush`, `Fsync`)
WAL
- [x] `Engine::open(path, options)` creates/opens the log
- [x] Write path: append to log, then apply to memory, both under the lock
- [x] Lock order rule in DESIGN.md: data lock first, log lock second, never reverse
Recovery
- [x] On open: read records in order, check CRC, apply
- [x] Stop at first short/corrupt record (torn tail); truncate file to last good offset
- [x] Log recovery stats: records applied, bytes truncated, time
- [x] Tests: N ops → destroy → reopen → compare with model; deletes replay; empty file; tail truncated by 1, 5, 13 bytes; corrupted byte mid-file
Crash test
- [x] Integration binary: parent `fork`s child writing `k0, k1, …` with `Fsync`, printing each acknowledged index to a pipe
- [x] Parent sends `SIGKILL` at random moment, reopens, checks every acked key present and nothing unwritten appears
- [x] Loop 200 times with random delays
- [x] Repeat with `None` durability; document losses (page cache survives process kill, not power loss)
Durability modes
- [x] `Durability::None | EveryWrite | Periodic(ms)` with background flusher for `Periodic`; clean shutdown in destructor
- [x] DESIGN.md: log format and recovery rules
**Done when:** 200 kill-and-recover runs pass with `EveryWrite`; all earlier tests pass under ASan and TSan.

## Day 4 · Fri Dec 18 · Sharding and compaction
Sharded locking
- [x] N shards (16 and 64), each with own `std::shared_mutex` and table; shard by key hash — also built with `std::mutex`, since `shared_mutex` is slow on this VM
- [x] One log + one log mutex; shard lock then log lock
- [x] Rerun all concurrency tests and crash test against sharded version
Compaction
- [x] `compact()`: write live keys to `log.tmp`, `fsync`, `rename` over old log, `fsync` the directory
- [x] Block writers during compaction (note in DESIGN.md that production would avoid this)
- [x] Test: crash before rename keeps old log; after rename keeps new; both recover to same state
Evening
- [ ] Start full benchmark runs in the background (see Day 5)
**Done when:** sharded version passes all concurrency + crash tests; compaction crash tests pass.

## Day 5 · Sat Dec 19 · Benchmarks and release
Benchmarks
- [ ] 100k and 1M ops; 1/2/4/8 threads; 50%/95% reads; global lock vs 16 vs 64 shards; `None` vs `Periodic` vs `EveryWrite`
- [ ] 3 runs per config, report median; note 8 threads > 6 cores (oversubscription) — on the 8-vCPU VM, note instead that 8 threads = 8 vCPUs
- [ ] Latency: per-thread vectors, merge, report p50/p99/p99.9
- [ ] Plot throughput vs threads (Python); commit PNGs
- [ ] One `perf` profile; fix biggest hotspot, record before/after
Release
- [ ] `examples/kvcli.cpp` REPL (`put`, `get`, `del`, `compact`)
- [ ] README: what it is, architecture diagram, API example, log format, guarantees/non-guarantees, benchmark charts + machine spec, build/test commands
- [ ] CMake install target for `find_package`
- [ ] Tag `v1.0.0`
**Done when:** v1.0.0 tagged, CI green, README shows 1M-op benchmark and crash-test result.