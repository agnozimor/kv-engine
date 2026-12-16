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

Log format, recovery and compaction details are added here as
they are built (Days 3–4).
