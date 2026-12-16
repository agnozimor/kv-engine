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
- `put`/`remove` take the data lock, then the log lock; they append the record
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

Results on the dev VM (200 runs each, ~3,100 acked puts per run):

| Mode | Failed runs | Acked writes lost |
|---|---|---|
| `EveryWrite` | 0 | 0 |
| `None` | 0 | 0 |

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
- `fdatasync` costs ~5 µs on this VM's ext4 disk, too fast for a real flush.
  The virtual disk most likely acknowledges flushes from the host's cache, so
  on this VM `EveryWrite`'s power-loss promise depends on the hypervisor.
  (`/tmp` is tmpfs here, where fsync is a no-op. The crash test therefore runs
  in its working directory.)

Log format, recovery and compaction details are added here as
they are built (Days 3–4).
