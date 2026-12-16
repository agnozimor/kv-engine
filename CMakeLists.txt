cmake_minimum_required(VERSION 3.20)
project(kv_engine VERSION 0.1.0 LANGUAGES CXX)

# C++20, no compiler-specific extensions
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# --- Sanitizer switches (all off by default) ---
option(ENABLE_ASAN  "AddressSanitizer: memory errors" OFF)
option(ENABLE_UBSAN "UndefinedBehaviorSanitizer" OFF)
option(ENABLE_TSAN  "ThreadSanitizer: data races" OFF)

if(ENABLE_TSAN AND ENABLE_ASAN)
  message(FATAL_ERROR "TSan and ASan cannot be used together")
endif()

set(SANITIZERS "")
if(ENABLE_ASAN)
  list(APPEND SANITIZERS address)
endif()
if(ENABLE_UBSAN)
  list(APPEND SANITIZERS undefined)
endif()
if(ENABLE_TSAN)
  list(APPEND SANITIZERS thread)
endif()
if(SANITIZERS)
  list(JOIN SANITIZERS "," SAN_LIST)
  add_compile_options(-fsanitize=${SAN_LIST} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=${SAN_LIST})
endif()

# --- Strict warnings, applied only to our own code ---
add_library(kv_warnings INTERFACE)
target_compile_options(kv_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

# --- The kv library ---
add_library(kv STATIC src/engine.cpp src/hash_table.cpp src/log_format.cpp src/log_writer.cpp src/recovery.cpp)
target_include_directories(kv PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(kv PRIVATE kv_warnings)

# --- GoogleTest, downloaded at configure time ---
include(FetchContent)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(googletest)

enable_testing()
add_subdirectory(tests)
add_subdirectory(bench)