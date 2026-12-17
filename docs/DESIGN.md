# kv-engine — Design

A small embedded key-value storage engine in C++20: an in-memory hash table
made durable by a write-ahead log (WAL).

## API

```cpp
#include "kv/engine.h"

kv::Engine e;
e.put("user:1", "alice");                         // insert or overwrite
std::optional<std::string> v = e.get("user:1");   // nullopt if absent
bool removed = e.remove("user:1");                // false if absent
std::size_t n = e.size();
```

A default-constructed engine is purely in memory. `Engine::open(path, options)`
returns a `std::unique_ptr<Engine>` backed by a write-ahead log at `path`;
`options.durability` picks how far each write goes before it is acknowledged.

```cpp
auto db = kv::Engine::open("data/kv.log", {.durability = kv::Durability::EveryWrite});
db->put("k", "v");   // logged and fdatasync'ed, then applied in memory
```

## Keys and values

- Both are **arbitrary byte strings**: any bytes, including `'\0'`; empty is allowed.
- Inputs are `std::string_view`, so callers don't have to copy just to call the API.
- `get` returns an **owned** `std::string`. With locking added on Day 2, a
  returned view could dangle once another thread overwrites the key, so `get`
  copies under the lock instead.
- Size limit: lengths are stored as `u32` in the log, so a key or value can be at most 4 GiB − 1.

## Error model

| Situation | How it's reported |
|---|---|
| Key not found (`get`) | `std::nullopt` — expected, not an error |
| Removing a missing key | `false` |
| Can't open/create/write/fsync the log | exception (`std::system_error` carrying `errno`) |
| Torn or corrupt **tail** of the log on open | not an error: truncated and logged in the recovery stats |
| Out of memory | `std::bad_alloc` propagates |

Rule: if the caller expects it to happen as a normal outcome, it goes in the
return type. If something is broken (the environment), it's an exception.

## What "durable" will mean

A write is **acknowledged** once `put`/`remove` returns. The promise depends
on the durability mode:

| Mode | Survives process crash (`kill -9`) | Survives power loss / OS crash |
|---|---|---|
| `None` | yes, once written to the OS page cache | no: recent writes may be lost |
| `Periodic(ms)` | yes | loses at most about `ms` of acked writes |
| `EveryWrite` | yes | **yes**: `fsync` before returning |

- Recovery replays the log in order. It stops at the first short or bad-CRC
  record (a torn write) and truncates the file to that point, so data written
  after it but never acked is gone, as expected.
- Never: an acked `EveryWrite` write is missing after a restart, or a value
  that was never written shows up.
- Not guaranteed: protection against disk corruption in the middle of the file
  beyond detecting it, or multi-key transactions.

## Concurrency (Day 2)
- `BasicEngine<Mutex>` guards one `HashTable` with one lock. `Engine` uses
  `std::mutex`. `SharedEngine` uses `std::shared_mutex`: `get`/`size` take it
  shared, `put`/`remove` exclusive.
- `put` copies the value *before* locking, so that allocation
  happens outside the critical section.
- Every operation is linearizable: it takes effect at one instant while the lock is held.
- On the dev VM (glibc 2.43, KVM) `std::shared_mutex` is much slower than
  `std::mutex` and sometimes stalls for seconds; see BENCHMARKS.md.

## Write path and lock order (Day 3)
- `put`/`remove` take the data lock (the key's shard lock), then the log lock; they append the record
  (and flush it as the durability mode requires), release the log lock, then
  apply the change to the hash table. **Rule: data lock first, log lock
  second, never the reverse.** Any code that needs both must take them in this
  order. If two threads took them in opposite orders, each could hold one and
  wait forever for the other (deadlock).
- Code that needs only the log (the `Periodic` flusher) takes only the log lock.
- Log before memory: if the append throws (disk full, I/O error), the table
  is unchanged, so memory never holds a write the log lacks.
- `remove` of an absent key returns `false` and logs nothing.
- Readers never touch the log.

## Crash test (Day 3)
`tests/crash_test` forks a child that writes `k0, k1, …` and reports each
acknowledged index through a pipe. The parent kills it with `SIGKILL` at a
random moment (0–30 ms), reopens the log, and checks that every acked key is
present and that nothing past "last acked + 1" appears. That one record may be
in the log before its ack reaches the pipe. ctest runs 200 runs per mode.

Results on the dev VM (Dec 17, on ext4; every engine variant, 200 runs each except
50 for `SharedEngine`):

| Mode | Window before the kill | Avg acked puts per run | Failed runs | Acked writes lost |
|---|---|---|---|---|
| `EveryWrite` (6 variants) | 0–100 ms | ~20 | 0 | 0 |
| `None` (mutex, 64 shards) | 0–30 ms | ~380 | 0 | 0 |
| `Periodic` (mutex, 16 shards) | 0–30 ms | ~290 | 0 | 0 |
| `EveryWrite` + `compact()` loop | 0–300 ms | 17–29 | 0 | 0 |
| `None`/`Periodic` + `compact()` loop | 0–100 ms | 975–1,646 | 0 | 0 |

With `--compact`, a second thread calls `compact()` all the time. 71–94% of those
runs recovered from a log that had been compacted.

- `None` loses nothing on `kill -9`, as designed: each `put` has `write()`n its
  record into the kernel page cache before returning, and the page cache
  belongs to the OS, not the process. It would lose recent writes on power loss
  or an OS crash, which this test can't simulate.
- Buffering in the process (`FlushPolicy::None`) is *not* safe against
  `kill -9`. With `Durability::None` temporarily mapped to it, 19 of 20 runs
  lost acked keys. That shows the test catches real loss.
- Torn tails are rare under `SIGKILL`. The signal takes effect between
  syscalls, so a single `write()` is never half-done. Truncation matters for
  power loss and for records split across several writes.
- `fdatasync` costs ~2.6 ms on this VM's ext4 disk, so `EveryWrite` manages about
  400 writes/s. Whether the host really puts a flushed write on its disk is up to the hypervisor.
- The test works in its current directory (the build dir), because `/tmp` is tmpfs here
  and fsync does nothing on tmpfs. (Until Dec 17 it did run in `/tmp`, and
  this document wrongly gave ~5 µs as the ext4 cost.)

## Log format (Day 3)
One file, append-only. Each record, little-endian:

```
crc32 (u32) | type (u8: 1=PUT, 2=DELETE) | key_len (u32) | val_len (u32) | key | value
```

- The CRC-32 (IEEE, same as zlib) covers everything after the CRC field, so
  a flipped bit in the type, the lengths or the payload is caught.
- The 13-byte header comes before the payload, so a reader knows a record's
  full length before reading it. A corrupt length that points past the end
  of the file is rejected without allocating.
- A DELETE has `val_len = 0`.

## Recovery rules (Day 3)
1. `open` reads the log from offset 0 and decodes records one after another.
2. Each valid record is applied in order: PUT inserts or overwrites, DELETE erases.
3. At the first record that is short (torn write) or fails its CRC or type
   check, replay **stops**. Nothing after it is trusted, even if later bytes
   happen to look valid, because the order of writes matters.
4. The file is truncated to the end of the last good record and fsynced, so
   new appends follow valid data and the cut survives another crash.
5. `open` then fsyncs the log and its directory. After a crash the recovered records
   may be only in the page cache, and the name of a new or just-renamed file
   lives in the directory, which is made durable separately.
6. `recovery_stats()` reports records applied, bytes kept and truncated, and
   the time taken.

So a corrupt byte in the *middle* of the file also loses every later record.
Detecting that is guaranteed; repairing it is not (see "Not guaranteed" above).

## Durability modes (Day 3)
| Mode | What `put`/`remove` does before returning | LogWriter policy |
|---|---|---|
| `None` | `write()` the record (into the page cache) | `Flush` |
| `EveryWrite` | `write()` then `fdatasync()` | `Fsync` |
| `Periodic` | `write()`; a background thread `fdatasync`s every `sync_interval` (default 100 ms) | `Flush` |

- `fdatasync` is `fsync` minus metadata that isn't needed to read the data
  back (such as mtime). Appending changes the file size, which it does persist.
- The `Periodic` flusher is a `std::jthread`. It takes only the log lock, and
  only to read how much has been written. The `fdatasync` itself runs with no
  lock held, so writers aren't stalled while the disk flushes. It skips the
  sync when nothing new was written.
- What the flusher counts as already synced is fixed by `open`, before the thread
  starts. (It used to be read by the thread itself, so a write acked before the
  thread first ran was taken for synced.)
- If a background `fdatasync` fails, the flusher stops and stores the error.
  The next `put`/`remove` throws it. After a failed fsync the kernel may have
  dropped the dirty pages, so carrying on silently could lose acked data.
- **Clean shutdown:** the destructor stops the flusher (waking it at once via
  its `stop_token`), then fdatasyncs the log in every mode. Everything acked
  before destruction is then durable.

## Sharded locking (Day 4)
- `BasicEngine<Mutex, Shards>` splits the data into `Shards` hash tables (1, 16
  or 64), each with its own lock. A key's hash picks its shard, so threads
  working on different shards don't wait for each other.
- Aliases: `ShardedEngine<N>` uses a `std::shared_mutex` per shard,
  `ShardedMutexEngine<N>` a `std::mutex`. Both exist because `shared_mutex` is
  slow on the dev VM; the benchmarks compare them.
- The shard comes from the hash's **top** bits. `HashTable` picks buckets with the
  low bits. If both used the low bits, every key in a shard would agree on
  them and only 1/16 or 1/64 of that shard's buckets would ever be used.
- Each shard is aligned to a 64-byte cache line, so two shards' locks never
  share one. (When they do, writing one lock slows down cores using the other:
  "false sharing".)
- **There is one log and one log mutex.** Lock order: shard lock, then log lock.
  Code that needs several shards (`size`) locks them in increasing
  index. Writers hold only one shard, so no cycle is possible.
- With a log, writers on different shards still queue for the log lock, and under
  `EveryWrite` they queue for the `fdatasync` too. Sharding mainly helps reads and the
  in-memory engine. (Databases batch several writers into one fsync, "group
  commit"; this engine doesn't.)
- Two writes to the same key reach the log and the table in the same order,
  because the shard lock is held across both steps. Writes to different shards may be
  applied to memory in a different order than logged; that is harmless, since
  they touch different keys.
- `size()` locks all shards at once, so it is an exact snapshot, not a sum of
  counts taken at different moments.

## Compaction (Day 4)
The log grows with every write, even when the same keys are overwritten.
`compact()` rewrites it as one PUT per live key:

1. Read-lock every shard in index order, then take the log lock. This blocks writers.
   Readers carry on if the lock type is `std::shared_mutex`, otherwise they wait too.
2. Write all live keys to `<log>.tmp`, and `fdatasync` it.
3. `rename()` it over the log. This is atomic: the name points at the old
   file or the new one, never at a mix.
4. Keep appending to the new file, then `fsync` the directory, which makes the rename itself durable.

| Crash or error | What the next `open` finds |
|---|---|
| Before the rename | The old log, untouched, plus a stale `.tmp`, which `open` deletes |
| After the rename | The new log |

- Both logs recover to the same data. `compaction_test` checks this with a
  `SIGKILL` at each point, and `crash_test --compact` with kills at random moments.
- The order matters. Renaming before the `fdatasync` could, after a power cut, leave
  the log's name on a file whose contents never reached the disk.
- If `compact()` throws before the rename (disk full, say), the old log stays in use
  and nothing is lost. If the directory fsync fails *after* the rename, the
  name might refer to the old file after power loss, so new writes could
  vanish. The engine then refuses writes until it is reopened.
- The flusher may be syncing the old file when it is replaced. The log is held by
  `shared_ptr`, so the file stays open until that sync is done.
- **Blocking writers for the whole compaction is a simplification.** A production
  engine would avoid the pause, for example by writing new records to a
  second log while the snapshot is written (Redis does this), or by splitting the log into
  segments and merging old ones in the background (Bitcask, LSM trees).
- Nothing triggers compaction automatically; the caller decides when.
