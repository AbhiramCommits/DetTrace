cmake_minimum_required(VERSION 3.16)
project(DetTrace VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(DETTRACE_TSAN "Build with ThreadSanitizer" OFF)
option(DETTRACE_ASAN "Build with AddressSanitizer and UBSan" OFF)
option(DETTRACE_BUILD_TESTS "Build the DetTrace test suite" ON)
option(DETTRACE_BUNDLED_GTEST "Use the vendored minimal assertion harness instead of GoogleTest" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(dettrace_flags INTERFACE)
target_compile_options(dettrace_flags INTERFACE -O2 -g -Wall -Wextra -Wpedantic)

if(DETTRACE_TSAN AND DETTRACE_ASAN)
  message(FATAL_ERROR "DETTRACE_TSAN and DETTRACE_ASAN are mutually exclusive")
endif()

if(DETTRACE_TSAN)
  target_compile_options(dettrace_flags INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(dettrace_flags INTERFACE -fsanitize=thread)
endif()

if(DETTRACE_ASAN)
  target_compile_options(dettrace_flags INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(dettrace_flags INTERFACE -fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(dettrace STATIC
  src/graph.cpp
  src/scheduler.cpp
  src/trace.cpp
  src/hash.cpp
  src/ops.cpp
  src/inject.cpp
  src/diverge.cpp
)
target_include_directories(dettrace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(dettrace PUBLIC Threads::Threads dettrace_flags)

add_executable(dettrace_run tools/dettrace_run.cpp)
target_link_libraries(dettrace_run PRIVATE dettrace)

add_executable(dettrace_diff tools/dettrace_diff.cpp)
target_link_libraries(dettrace_diff PRIVATE dettrace)

add_executable(dettrace_eval tools/dettrace_eval.cpp)
target_link_libraries(dettrace_eval PRIVATE dettrace)

if(DETTRACE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

install(TARGETS dettrace_run dettrace_diff dettrace_eval RUNTIME DESTINATION bin)
