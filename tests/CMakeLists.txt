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
