#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <vector>

#include "dettrace/diverge.hpp"
#include "trace_fixture.hpp"

namespace {

using dettrace::CauseClass;
using dettrace::DivergenceReport;
using dettrace_test::make_trace;

const std::vector<std::string> kNames{"src", "a", "b", "root"};
const std::vector<std::vector<uint32_t>> kDeps{{}, {0}, {0}, {1, 2}};

DivergenceReport classify_pair(const std::vector<std::vector<double>>& values_a,
                               const std::vector<std::vector<double>>& values_b,
                               const std::vector<uint32_t>& slots_a = {},
                               const std::vector<uint32_t>& slots_b = {},
                               const std::vector<uint32_t>& flags = {}) {
  const dettrace::Trace a = make_trace(kNames, kDeps, values_a, slots_a, {}, flags, 11, 100, 0);
  const dettrace::Trace b = make_trace(kNames, kDeps, values_b, slots_b, {}, flags, 11, 200, 1);
  return dettrace::compare(a, b);
}

}  // namespace

TEST(CauseClassTest, UnorderedFloatReduction) {
  const DivergenceReport report = classify_pair({{1.0}, {2.0}, {3.0}, {1.0, 2.0}},
                                                {{1.0}, {2.0}, {3.0}, {1.0 + 1e-15, 2.0 + 2e-15}});
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 3u);
  EXPECT_EQ(report.cause, CauseClass::UnorderedFloatReduction);
  EXPECT_NE(report.detail.find("low mantissa"), std::string::npos);
}

TEST(CauseClassTest, ThreadInterleaving) {
  const std::vector<uint32_t> slots_a{0, 0, 0, 0};
  const std::vector<uint32_t> slots_b{0, 0, 0, 1};
  const std::vector<uint32_t> flags{0, 0, 0, 1};  // root declared shared-state
  const DivergenceReport report = classify_pair(
      {{1.0}, {2.0}, {3.0}, {4.0}}, {{1.0}, {2.0}, {3.0}, {123456.0}}, slots_a, slots_b, flags);
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 3u);
  EXPECT_EQ(report.cause, CauseClass::ThreadInterleaving);
  EXPECT_TRUE(report.thread_slot_differs);
}

TEST(CauseClassTest, UninitializedRead) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const DivergenceReport report =
      classify_pair({{1.0}, {2.0}, {3.0}, {4.0}}, {{1.0}, {2.0}, {3.0}, {nan}});
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 3u);
  EXPECT_EQ(report.cause, CauseClass::UninitializedRead);
}

TEST(CauseClassTest, InputNondeterminism) {
  // Root is the source itself, and the seed is identical in both traces.
  const DivergenceReport report =
      classify_pair({{1.0}, {2.0}, {3.0}, {5.0}}, {{9.0}, {2.0}, {3.0}, {5.0}});
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 0u);
  EXPECT_EQ(report.cause, CauseClass::InputNondeterminism);
}

TEST(CauseClassTest, UnknownWhenNoRuleMatches) {
  const DivergenceReport report =
      classify_pair({{1.0}, {2.0}, {3.0}, {4.0}}, {{1.0}, {2.0}, {3.0}, {4.0000004}});
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 3u);
  EXPECT_EQ(report.cause, CauseClass::Unknown);
}

TEST(CauseClassTest, CauseNamesAndSlugsAreStable) {
  EXPECT_STREQ(dettrace::cause_class_name(CauseClass::ThreadInterleaving), "ThreadInterleaving");
  EXPECT_STREQ(dettrace::cause_class_slug(CauseClass::ThreadInterleaving), "thread_interleaving");
  EXPECT_STREQ(dettrace::cause_class_name(CauseClass::UnorderedFloatReduction),
               "UnorderedFloatReduction");
  EXPECT_STREQ(dettrace::cause_class_name(CauseClass::UninitializedRead), "UninitializedRead");
  EXPECT_STREQ(dettrace::cause_class_name(CauseClass::InputNondeterminism), "InputNondeterminism");
  EXPECT_STREQ(dettrace::cause_class_name(CauseClass::Unknown), "Unknown");
}
