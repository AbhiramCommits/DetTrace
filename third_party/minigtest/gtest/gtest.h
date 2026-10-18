#pragma once

// Minimal GoogleTest-compatible assertion harness used only when
// -DDETTRACE_BUNDLED_GTEST=ON is selected (e.g. an offline machine where the
// FetchContent download of GoogleTest is unavailable). It implements the small
// macro surface used by this repository: TEST, EXPECT_*, ASSERT_*, GTEST_SKIP.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace minigtest {

struct TestCase {
  const char* suite;
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

inline int& failure_count() {
  static int failures = 0;
  return failures;
}

inline void report_failure(const char* file, int line, const char* expression) {
  ++failure_count();
  std::fprintf(stderr, "%s:%d: failure: %s\n", file, line, expression);
}

inline void skip() {}

struct SkipStream {
  template <typename T>
  SkipStream& operator<<(const T&) {
    return *this;
  }
};

struct Registrar {
  Registrar(const char* suite, const char* name, void (*fn)()) {
    registry().push_back(TestCase{suite, name, fn});
  }
};

template <typename A, typename B>
inline void check_eq(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a == b)) report_failure(file, line, expression);
}

template <typename A, typename B>
inline void check_ne(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a != b)) report_failure(file, line, expression);
}

template <typename A, typename B>
inline void check_lt(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a < b)) report_failure(file, line, expression);
}

template <typename A, typename B>
inline void check_le(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a <= b)) report_failure(file, line, expression);
}

template <typename A, typename B>
inline void check_gt(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a > b)) report_failure(file, line, expression);
}

template <typename A, typename B>
inline void check_ge(const A& a, const B& b, const char* expression, const char* file, int line) {
  if (!(a >= b)) report_failure(file, line, expression);
}

inline void check_true(bool value, const char* expression, const char* file, int line) {
  if (!value) report_failure(file, line, expression);
}

inline void check_false(bool value, const char* expression, const char* file, int line) {
  if (value) report_failure(file, line, expression);
}

inline void check_streq(const char* a, const char* b, const char* expression, const char* file,
                        int line) {
  if (a == nullptr || b == nullptr || std::strcmp(a, b) != 0) {
    report_failure(file, line, expression);
  }
}

inline void check_near(double a, double b, double epsilon, const char* expression, const char* file,
                       int line) {
  if (!(std::fabs(a - b) <= epsilon)) report_failure(file, line, expression);
}

inline int run_all(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int failed_tests = 0;
  int ran = 0;
  for (const TestCase& test : registry()) {
    const std::string full = std::string(test.suite) + "." + test.name;
    if (filter != nullptr && full.find(filter) == std::string::npos) continue;
    ++ran;
    const int before = failure_count();
    std::fprintf(stderr, "[ RUN      ] %s\n", full.c_str());
    test.fn();
    if (failure_count() == before) {
      std::fprintf(stderr, "[       OK ] %s\n", full.c_str());
    } else {
      std::fprintf(stderr, "[  FAILED  ] %s\n", full.c_str());
      ++failed_tests;
    }
  }
  std::fprintf(stderr, "[==========] %d test(s) ran, %d failed\n", ran, failed_tests);
  return failed_tests == 0 ? 0 : 1;
}

}  // namespace minigtest

#define TEST(Suite, Name)                                                   \
  static void Suite##_##Name##_Test();                                      \
  static ::minigtest::Registrar Suite##_##Name##_registrar(#Suite, #Name,   \
                                                            &Suite##_##Name##_Test); \
  static void Suite##_##Name##_Test()

#define EXPECT_EQ(a, b) \
  ::minigtest::check_eq((a), (b), #a " == " #b, __FILE__, __LINE__)
#define EXPECT_NE(a, b) \
  ::minigtest::check_ne((a), (b), #a " != " #b, __FILE__, __LINE__)
#define EXPECT_LT(a, b) \
  ::minigtest::check_lt((a), (b), #a " < " #b, __FILE__, __LINE__)
#define EXPECT_LE(a, b) \
  ::minigtest::check_le((a), (b), #a " <= " #b, __FILE__, __LINE__)
#define EXPECT_GT(a, b) \
  ::minigtest::check_gt((a), (b), #a " > " #b, __FILE__, __LINE__)
#define EXPECT_GE(a, b) \
  ::minigtest::check_ge((a), (b), #a " >= " #b, __FILE__, __LINE__)
#define EXPECT_TRUE(value) ::minigtest::check_true(static_cast<bool>(value), #value, __FILE__, __LINE__)
#define EXPECT_FALSE(value) \
  ::minigtest::check_false(static_cast<bool>(value), #value, __FILE__, __LINE__)
#define EXPECT_STREQ(a, b) \
  ::minigtest::check_streq((a), (b), #a " streq " #b, __FILE__, __LINE__)
#define EXPECT_NEAR(a, b, epsilon) \
  ::minigtest::check_near((a), (b), (epsilon), #a " ~= " #b, __FILE__, __LINE__)
#define EXPECT_DOUBLE_EQ(a, b) \
  ::minigtest::check_near((a), (b), 0.0, #a " == " #b, __FILE__, __LINE__)

#define EXPECT_THROW(statement, exception_type)                                  \
  do {                                                                           \
    bool minigtest_caught = false;                                               \
    try {                                                                        \
      statement;                                                                 \
    } catch (const exception_type&) {                                            \
      minigtest_caught = true;                                                   \
    } catch (...) {                                                              \
    }                                                                            \
    ::minigtest::check_true(minigtest_caught, "expected exception " #exception_type, __FILE__, \
                            __LINE__);                                           \
  } while (0)

#define ASSERT_EQ(a, b)                                                          \
  do {                                                                          \
    if (!((a) == (b))) {                                                        \
      ::minigtest::report_failure(__FILE__, __LINE__, #a " == " #b);            \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_NE(a, b)                                                          \
  do {                                                                          \
    if (!((a) != (b))) {                                                        \
      ::minigtest::report_failure(__FILE__, __LINE__, #a " != " #b);            \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_GT(a, b)                                                          \
  do {                                                                          \
    if (!((a) > (b))) {                                                         \
      ::minigtest::report_failure(__FILE__, __LINE__, #a " > " #b);             \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_GE(a, b)                                                          \
  do {                                                                          \
    if (!((a) >= (b))) {                                                        \
      ::minigtest::report_failure(__FILE__, __LINE__, #a " >= " #b);            \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_LT(a, b)                                                          \
  do {                                                                          \
    if (!((a) < (b))) {                                                         \
      ::minigtest::report_failure(__FILE__, __LINE__, #a " < " #b);             \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_TRUE(value)                                                       \
  do {                                                                          \
    if (!static_cast<bool>(value)) {                                            \
      ::minigtest::report_failure(__FILE__, __LINE__, #value);                  \
      return;                                                                   \
    }                                                                           \
  } while (0)
#define ASSERT_FALSE(value)                                                      \
  do {                                                                          \
    if (static_cast<bool>(value)) {                                             \
      ::minigtest::report_failure(__FILE__, __LINE__, "!" #value);              \
      return;                                                                   \
    }                                                                           \
  } while (0)

#define GTEST_SKIP() \
  if (true) {        \
    ::minigtest::skip(); \
    return;          \
  } else             \
    ::minigtest::SkipStream()
