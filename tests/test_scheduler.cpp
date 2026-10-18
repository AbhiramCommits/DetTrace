#include <gtest/gtest.h>

#include <set>
#include <vector>

#include "dettrace/graph.hpp"
#include "dettrace/inject.hpp"
#include "dettrace/ops.hpp"
#include "dettrace/scheduler.hpp"
#include "dettrace/trace.hpp"

namespace {

using dettrace::Graph;
using dettrace::Mode;
using dettrace::RunConfig;
using dettrace::RunResult;
using dettrace::Scheduler;

RunResult run_once(const Graph& graph, Mode mode, uint32_t threads, uint64_t seed,
                   uint64_t run_id = 0,
                   const std::vector<dettrace::InjectionSpec>& injections = {}) {
  RunConfig config;
  config.mode = mode;
  config.threads = threads;
  config.seed = seed;
  config.run_id = run_id;
  config.injections = injections;
  Scheduler scheduler(graph, config);
  return scheduler.run();
}

}  // namespace

TEST(SchedulerTest, DeterministicHashesAcrossThreadWidths) {
  const Graph graph = dettrace::build_wide_fanout();
  std::set<uint64_t> hashes;
  for (uint32_t threads : {1u, 2u, 4u, 8u}) {
    for (uint64_t run = 0; run < 10; ++run) {
      hashes.insert(run_once(graph, Mode::Deterministic, threads, 42, run).final_output_hash);
    }
  }
  EXPECT_EQ(hashes.size(), 1u);
}

TEST(SchedulerTest, DeterministicSeqIsCanonicalOrder) {
  const Graph graph = dettrace::build_wide_fanout();
  const RunResult result = run_once(graph, Mode::Deterministic, 4, 7);
  ASSERT_EQ(result.trace.records.size(), graph.node_count());
  std::set<uint32_t> seen;
  for (const auto& record : result.trace.records) {
    EXPECT_EQ(record.seq, graph.topo_rank()[record.node_id]);
    EXPECT_LT(record.end_ns, result.wall_ns + 1);
    EXPECT_LE(record.start_ns, record.end_ns);
    seen.insert(record.seq);
  }
  EXPECT_EQ(seen.size(), graph.node_count());
}

TEST(SchedulerTest, NondeterministicModeProducesMultipleHashClasses) {
  const Graph graph = dettrace::build_deep_chain();
  std::set<uint64_t> hashes;
  for (uint64_t run = 0; run < 12; ++run) {
    hashes.insert(run_once(graph, Mode::Nondeterministic, 8, 99, run).final_output_hash);
  }
  EXPECT_GT(hashes.size(), 1u);
  EXPECT_LE(hashes.size(), 12u);
}

TEST(SchedulerTest, NondeterministicInjectedGraphHasMultipleHashClasses) {
  const Graph graph = dettrace::build_wide_fanout();
  const std::vector<dettrace::InjectionSpec> injections{
      {"l3_sum_0", dettrace::InjectionKind::FloatReorderReduction, 1.0, 42}};
  std::set<uint64_t> hashes;
  for (uint64_t run = 0; run < 10; ++run) {
    hashes.insert(
        run_once(graph, Mode::Nondeterministic, 8, 42, run, injections).final_output_hash);
  }
  EXPECT_GT(hashes.size(), 1u);
}

TEST(SchedulerTest, NondeterministicSeqIsACompletionPermutation) {
  const Graph graph = dettrace::build_wide_fanout();
  const RunResult result = run_once(graph, Mode::Nondeterministic, 4, 3);
  std::set<uint32_t> seqs;
  for (const auto& record : result.trace.records) seqs.insert(record.seq);
  EXPECT_EQ(seqs.size(), graph.node_count());
  EXPECT_EQ(*seqs.begin(), 0u);
  EXPECT_EQ(*seqs.rbegin(), graph.node_count() - 1);
}

TEST(SchedulerTest, TraceCarriesNamesDependenciesAndValues) {
  const Graph graph = dettrace::build_wide_fanout();
  const RunResult result = run_once(graph, Mode::Deterministic, 2, 5);
  ASSERT_EQ(result.trace.names.size(), graph.node_count());
  ASSERT_EQ(result.trace.values.size(), graph.node_count());
  for (size_t id = 0; id < graph.node_count(); ++id) {
    EXPECT_EQ(result.trace.names[id], graph.nodes()[id].name);
    EXPECT_EQ(result.trace.deps[id], graph.nodes()[id].deps);
    EXPECT_FALSE(result.trace.values[id].empty());
  }
  EXPECT_EQ(result.trace.header.final_output_hash, result.final_output_hash);
  EXPECT_EQ(result.trace.header.seed, 5u);
  EXPECT_EQ(result.trace.header.node_count, graph.node_count());
}

TEST(SchedulerTest, SameSeedDifferentModeSharesSourceOutputs) {
  const Graph graph = dettrace::build_wide_fanout();
  const RunResult det = run_once(graph, Mode::Deterministic, 1, 11);
  const RunResult nondet = run_once(graph, Mode::Nondeterministic, 1, 11);
  // Sources use (run_seed, node_id), so their outputs do not depend on mode.
  for (uint32_t id = 0; id < graph.node_count(); ++id) {
    if (!graph.nodes()[id].is_source())
      continue;
    EXPECT_EQ(det.trace.records[id].output_hash, nondet.trace.records[id].output_hash);
  }
}
