#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <vector>

#include "dettrace/diverge.hpp"
#include "dettrace/graph.hpp"
#include "dettrace/inject.hpp"
#include "dettrace/ops.hpp"
#include "dettrace/scheduler.hpp"
#include "trace_fixture.hpp"

namespace {

using dettrace::CauseClass;
using dettrace::DivergenceReport;
using dettrace::Graph;
using dettrace::InjectionKind;
using dettrace::InjectionSpec;
using dettrace::Mode;
using dettrace::NodeFn;
using dettrace::RunConfig;
using dettrace::Scheduler;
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

NodeFn constant_source(double value) {
  return [value](const dettrace::NodeInputs&) {
    dettrace::NodeOutput output;
    output.values.assign(64, value);
    return output;
  };
}

// Large values make three-operand summation order-sensitive in the low
// mantissa bits while keeping the relative difference below 1e-9.
Graph reorder_graph() {
  Graph graph;
  graph.set_name("injected_reorder");
  const uint32_t a = graph.add_node("src_a", constant_source(1.0e16));
  const uint32_t b = graph.add_node("src_b", constant_source(1.0));
  const uint32_t c = graph.add_node("src_c", constant_source(1.0));
  const uint32_t reduce = graph.add_node("reduce", dettrace::sum_reduce(), {a, b, c});
  graph.add_node("out", dettrace::sum_reduce(), {reduce});
  graph.validate();
  return graph;
}

Graph random_graph() {
  Graph graph;
  graph.set_name("injected_random");
  const uint32_t a = graph.add_node("src_a", dettrace::source_random(64));
  const uint32_t b = graph.add_node("src_b", dettrace::source_random(64));
  const uint32_t c = graph.add_node("src_c", dettrace::source_random(64));
  const uint32_t reduce = graph.add_node("reduce", dettrace::sum_reduce(), {a, b, c});
  graph.add_node("out", dettrace::sum_reduce(), {reduce});
  graph.validate();
  return graph;
}

std::vector<dettrace::Trace> injected_runs(const Graph& graph, InjectionKind kind,
                                           const std::string& node, uint32_t runs = 8) {
  std::vector<dettrace::Trace> traces;
  for (uint32_t run = 0; run < runs; ++run) {
    RunConfig config;
    config.mode = Mode::Deterministic;
    config.threads = 4;
    config.seed = 100;
    config.run_id = run;
    config.injections.push_back(InjectionSpec{node, kind, 1.0, 100});
    Scheduler scheduler(graph, config);
    traces.push_back(scheduler.run().trace);
  }
  return traces;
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

TEST(CauseClassTest, InjectedFloatReorderIsUnorderedFloatReduction) {
  const DivergenceReport report = dettrace::bisect(
      injected_runs(reorder_graph(), InjectionKind::FloatReorderReduction, "reduce"));
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_name, "reduce");
  EXPECT_EQ(report.cause, CauseClass::UnorderedFloatReduction);
}

TEST(CauseClassTest, InjectedRaceIsThreadInterleaving) {
#ifdef DETTRACE_TEST_TSAN
  GTEST_SKIP() << "the race injection intentionally trips ThreadSanitizer";
#else
  const DivergenceReport report = dettrace::bisect(
      injected_runs(random_graph(), InjectionKind::RaceOnSharedAccumulator, "reduce"));
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_name, "reduce");
  EXPECT_EQ(report.cause, CauseClass::ThreadInterleaving);
#endif
}

TEST(CauseClassTest, InjectedUninitializedBufferIsUninitializedRead) {
  const DivergenceReport report =
      dettrace::bisect(injected_runs(random_graph(), InjectionKind::UninitializedBuffer, "out"));
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_name, "out");
  EXPECT_EQ(report.cause, CauseClass::UninitializedRead);
}

TEST(CauseClassTest, InjectedInputNondeterminismIsInputNondeterminism) {
  const DivergenceReport report =
      dettrace::bisect(injected_runs(random_graph(), InjectionKind::InputNondeterminism, "src_a"));
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_name, "src_a");
  EXPECT_EQ(report.cause, CauseClass::InputNondeterminism);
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
