include(FetchContent)

if(DETTRACE_BUNDLED_GTEST)
  add_library(dettrace_gtest STATIC ${CMAKE_SOURCE_DIR}/third_party/minigtest/gtest_main.cpp)
  target_include_directories(dettrace_gtest PUBLIC ${CMAKE_SOURCE_DIR}/third_party/minigtest)
  set(DETTRACE_GTEST_LIBS dettrace_gtest)
else()
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(googletest)
  set(DETTRACE_GTEST_LIBS GTest::gtest GTest::gtest_main)
endif()

add_executable(dettrace_tests
  test_trace_format.cpp
  test_graph.cpp
  test_ops.cpp
  test_scheduler.cpp
  test_diverge.cpp
  test_cause_class.cpp
)
target_link_libraries(dettrace_tests PRIVATE dettrace ${DETTRACE_GTEST_LIBS})

if(DETTRACE_TSAN)
  target_compile_definitions(dettrace_tests PRIVATE DETTRACE_TEST_TSAN=1)
endif()

if(DETTRACE_BUNDLED_GTEST)
  add_test(NAME dettrace_tests COMMAND dettrace_tests)
else()
  include(GoogleTest)
  gtest_discover_tests(dettrace_tests)
endif()
