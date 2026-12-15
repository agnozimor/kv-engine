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
