add_executable(kv_tests
  engine_api_test.cpp
  hash_table_test.cpp
  hash_table_diff_test.cpp
  engine_concurrency_test.cpp
  log_format_test.cpp
  log_writer_test.cpp
  engine_wal_test.cpp
  recovery_test.cpp
)
target_link_libraries(kv_tests PRIVATE kv kv_warnings GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(kv_tests)

# Kill-and-recover integration test: a standalone binary, not a gtest.
add_executable(crash_test crash_test.cpp)
target_link_libraries(crash_test PRIVATE kv kv_warnings)
add_test(NAME crash_every_mutex COMMAND crash_test --runs=200 --durability=every --engine=mutex)
add_test(NAME crash_periodic_mutex COMMAND crash_test --runs=200 --durability=periodic --engine=mutex)
add_test(NAME crash_none_mutex COMMAND crash_test --runs=200 --durability=none --engine=mutex)
add_test(NAME crash_every_shared COMMAND crash_test --runs=50 --durability=every --engine=shared)
add_test(NAME crash_every_sharded16 COMMAND crash_test --runs=200 --durability=every --engine=sharded16)
add_test(NAME crash_every_sharded64 COMMAND crash_test --runs=200 --durability=every --engine=sharded64)
add_test(NAME crash_periodic_sharded16 COMMAND crash_test --runs=200 --durability=periodic --engine=sharded16)
add_test(NAME crash_none_sharded64 COMMAND crash_test --runs=200 --durability=none --engine=sharded64)
add_test(NAME crash_every_mutex16 COMMAND crash_test --runs=200 --durability=every --engine=mutex16)
add_test(NAME crash_every_mutex64 COMMAND crash_test --runs=200 --durability=every --engine=mutex64)
