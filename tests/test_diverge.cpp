#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "dettrace/diverge.hpp"
#include "trace_fixture.hpp"

namespace {

using dettrace::DivergenceReport;
using dettrace_test::make_trace;

const std::vector<std::string> kNames{"src", "a", "b", "join", "out"};
const std::vector<std::vector<uint32_t>> kDeps{{}, {0}, {0}, {1, 2}, {3}};

dettrace::Trace base_trace(uint64_t final_hash = 100, uint64_t run_id = 0) {
  return make_trace(kNames, kDeps, {{1.0}, {2.0}, {3.0}, {5.0}, {6.0}}, {}, {}, {}, 7, final_hash,
                    run_id);
}

}  // namespace

TEST(DivergeTest, FindsRootWhenDownstreamAlsoDiffers) {
  const dettrace::Trace a = base_trace(100, 0);
  const dettrace::Trace b =
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, {}, {}, {}, 7, 200, 1);

  const DivergenceReport report = dettrace::compare(a, b);
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 2u);
  EXPECT_EQ(report.root_node_name, "b");
  EXPECT_EQ(report.first_divergence_depth, 1u);
  ASSERT_EQ(report.contaminated_nodes.size(), 2u);
  EXPECT_EQ(report.contaminated_nodes[0], 3u);
  EXPECT_EQ(report.contaminated_nodes[1], 4u);
  ASSERT_EQ(report.agreed_ancestors.size(), 1u);
  EXPECT_EQ(report.agreed_ancestors[0], 0u);
  EXPECT_EQ(report.thread_slot_differs, false);
  EXPECT_EQ(report.seq_differs, false);
}

TEST(DivergeTest, RealRootIsUpstreamEvenWhenEveryDownstreamNodeDiffers) {
  const dettrace::Trace a = base_trace(100, 0);
  // Both a and everything downstream of it change; b is unchanged.
  const dettrace::Trace b =
      make_trace(kNames, kDeps, {{1.0}, {9.0}, {3.0}, {12.0}, {13.0}}, {}, {}, {}, 7, 300, 1);

  const DivergenceReport report = dettrace::compare(a, b);
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 1u);
  EXPECT_EQ(report.root_node_name, "a");
  EXPECT_EQ(report.first_divergence_depth, 1u);
  ASSERT_EQ(report.differing_nodes.size(), 3u);  // a, join, out
}

TEST(DivergeTest, IdenticalTracesReportNoDivergence) {
  const dettrace::Trace a = base_trace(100, 0);
  const dettrace::Trace b = base_trace(100, 1);
  const DivergenceReport report = dettrace::compare(a, b);
  EXPECT_FALSE(report.divergent);
  EXPECT_EQ(report.differing_nodes.size(), 0u);
  EXPECT_NE(report.to_text().find("No divergence"), std::string::npos);
}

TEST(DivergeTest, BisectGroupsHashClassesAndReportsDepths) {
  std::vector<dettrace::Trace> runs;
  runs.push_back(base_trace(100, 0));
  runs.push_back(base_trace(100, 1));
  runs.push_back(
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, {}, {}, {}, 7, 200, 2));
  runs.push_back(
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, {}, {}, {}, 7, 200, 3));
  runs.push_back(
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, {}, {}, {}, 7, 200, 4));

  const DivergenceReport report = dettrace::bisect(runs);
  ASSERT_TRUE(report.divergent);
  EXPECT_EQ(report.root_node_id, 2u);
  EXPECT_EQ(report.trace_count, 5u);
  ASSERT_EQ(report.hash_classes.size(), 2u);
  EXPECT_EQ(report.hash_classes[0].run_indices.size(), 2u);
  EXPECT_EQ(report.hash_classes[1].run_indices.size(), 3u);
  EXPECT_EQ(report.per_node_first_divergence.size(), 3u);
  EXPECT_EQ(report.per_node_first_divergence[0].node_id, 2u);
  EXPECT_EQ(report.per_node_first_divergence[0].depth, 1u);
}

TEST(DivergeTest, BisectWithOneClassSaysNoDivergence) {
  std::vector<dettrace::Trace> runs;
  for (uint64_t run = 0; run < 4; ++run) runs.push_back(base_trace(100, run));
  const DivergenceReport report = dettrace::bisect(runs);
  EXPECT_FALSE(report.divergent);
  EXPECT_EQ(report.trace_count, 4u);
  EXPECT_NE(report.to_text().find("No divergence across 4 runs"), std::string::npos);
}

TEST(DivergeTest, ReportsThreadSlotAndSequenceDifferences) {
  const dettrace::Trace a = base_trace(100, 0);
  std::vector<uint32_t> slots{0, 0, 1, 0, 0};
  std::vector<uint32_t> seqs{0, 1, 0, 3, 4};
  const dettrace::Trace b =
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, slots, seqs, {}, 7, 200, 1);
  const DivergenceReport report = dettrace::compare(a, b);
  ASSERT_TRUE(report.divergent);
  EXPECT_TRUE(report.thread_slot_differs);
  EXPECT_TRUE(report.seq_differs);
}

TEST(DivergeTest, JsonContainsRootCauseAndHashes) {
  const dettrace::Trace a = base_trace(100, 0);
  const dettrace::Trace b =
      make_trace(kNames, kDeps, {{1.0}, {2.0}, {4.0}, {6.0}, {7.0}}, {}, {}, {}, 7, 200, 1);
  const std::string json = dettrace::compare(a, b).to_json();
  EXPECT_NE(json.find("\"divergent\": true"), std::string::npos);
  EXPECT_NE(json.find("\"root_node_id\": 2"), std::string::npos);
  EXPECT_NE(json.find("\"root_node_name\": \"b\""), std::string::npos);
  EXPECT_NE(json.find("\"cause\": "), std::string::npos);
  EXPECT_NE(json.find("\"hash_classes\""), std::string::npos);
}
