add_executable(kv_tests
  engine_api_test.cpp
  hash_table_test.cpp
  hash_table_diff_test.cpp
  engine_concurrency_test.cpp
  log_format_test.cpp
  log_writer_test.cpp
  engine_wal_test.cpp
  recovery_test.cpp
  compaction_test.cpp
)
target_link_libraries(kv_tests PRIVATE kv kv_warnings GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(kv_tests)

# Kill-and-recover integration test: a standalone binary, not a gtest.
# An fdatasync takes milliseconds on a real disk, so EveryWrite runs get up to
# 100 ms before the kill; otherwise most would die after only a few puts.
add_executable(crash_test crash_test.cpp)
target_link_libraries(crash_test PRIVATE kv kv_warnings)
add_test(NAME crash_every_mutex COMMAND crash_test --runs=200 --max-delay-ms=100 --durability=every --engine=mutex)
add_test(NAME crash_periodic_mutex COMMAND crash_test --runs=200 --durability=periodic --engine=mutex)
add_test(NAME crash_none_mutex COMMAND crash_test --runs=200 --durability=none --engine=mutex)
add_test(NAME crash_every_shared COMMAND crash_test --runs=50 --max-delay-ms=100 --durability=every --engine=shared)
add_test(NAME crash_every_sharded16 COMMAND crash_test --runs=200 --max-delay-ms=100 --durability=every --engine=sharded16)
add_test(NAME crash_every_sharded64 COMMAND crash_test --runs=200 --max-delay-ms=100 --durability=every --engine=sharded64)
add_test(NAME crash_periodic_sharded16 COMMAND crash_test --runs=200 --durability=periodic --engine=sharded16)
add_test(NAME crash_none_sharded64 COMMAND crash_test --runs=200 --durability=none --engine=sharded64)
add_test(NAME crash_every_mutex16 COMMAND crash_test --runs=200 --max-delay-ms=100 --durability=every --engine=mutex16)
add_test(NAME crash_every_mutex64 COMMAND crash_test --runs=200 --max-delay-ms=100 --durability=every --engine=mutex64)
# The same, with compact() running all the time.
add_test(NAME crash_compact_every_mutex COMMAND crash_test --compact --runs=200 --max-delay-ms=300 --durability=every --engine=mutex)
add_test(NAME crash_compact_every_sharded16 COMMAND crash_test --compact --runs=200 --max-delay-ms=300 --durability=every --engine=sharded16)
add_test(NAME crash_compact_none_sharded64 COMMAND crash_test --compact --runs=200 --max-delay-ms=100 --durability=none --engine=sharded64)
add_test(NAME crash_compact_periodic_mutex64 COMMAND crash_test --compact --runs=200 --max-delay-ms=100 --durability=periodic --engine=mutex64)
# These spend their time in fsync. Run together they would starve each other,
# and each run would be killed after very few writes; so one at a time.
set_tests_properties(
  crash_every_mutex
  crash_every_shared
  crash_every_sharded16
  crash_every_sharded64
  crash_every_mutex16
  crash_every_mutex64
  crash_compact_every_mutex
  crash_compact_every_sharded16
  crash_compact_none_sharded64
  crash_compact_periodic_mutex64
  PROPERTIES RESOURCE_LOCK disk)
