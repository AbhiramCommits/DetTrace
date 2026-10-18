#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "dettrace/graph.hpp"

namespace {

using dettrace::Graph;
using dettrace::NodeFn;
using dettrace::NodeInputs;
using dettrace::NodeOutput;

NodeFn constant(double value) {
  return [value](const NodeInputs&) {
    NodeOutput output;
    output.values = {value};
    return output;
  };
}

}  // namespace

TEST(GraphTest, CanonicalTopoOrderIsStableAndNameTied) {
  Graph graph;
  const uint32_t b = graph.add_node("beta", constant(2.0));
  const uint32_t a = graph.add_node("alpha", constant(1.0));
  const uint32_t c = graph.add_node("gamma", constant(3.0), {b, a});
  graph.validate();

  ASSERT_EQ(graph.node_count(), 3u);
  ASSERT_EQ(graph.topo_order().size(), 3u);
  EXPECT_EQ(graph.topo_order()[0], 1u);  // alpha before beta, both ready
  EXPECT_EQ(graph.topo_order()[1], 0u);
  EXPECT_EQ(graph.topo_order()[2], c);
  EXPECT_EQ(graph.topo_rank()[1], 0u);
  EXPECT_EQ(graph.topo_rank()[0], 1u);
  EXPECT_EQ(graph.topo_rank()[2], 2u);
}

TEST(GraphTest, InDegreeAndDependentsAreCorrect) {
  Graph graph;
  const uint32_t s0 = graph.add_node("s0", constant(1.0));
  const uint32_t s1 = graph.add_node("s1", constant(2.0));
  const uint32_t mid = graph.add_node("mid", constant(3.0), {s0, s1});
  const uint32_t out = graph.add_node("out", constant(4.0), {s0, mid});
  graph.validate();

  EXPECT_EQ(graph.node_count(), 4u);
  EXPECT_EQ(graph.edge_count(), 4u);
  EXPECT_EQ(graph.nodes()[s0].dependents.size(), 2u);
  EXPECT_EQ(graph.nodes()[s1].dependents.size(), 1u);
  EXPECT_EQ(graph.nodes()[mid].dependents.size(), 1u);
  EXPECT_EQ(graph.nodes()[out].dependents.size(), 0u);
  EXPECT_EQ(graph.nodes()[mid].deps.size(), 2u);
  EXPECT_TRUE(graph.nodes()[s0].is_source());
  EXPECT_FALSE(graph.nodes()[mid].is_source());
}

TEST(GraphTest, TerminalNodesFollowCanonicalOrder) {
  Graph graph;
  const uint32_t a = graph.add_node("a", constant(1.0));
  graph.add_node("z_out", constant(2.0), {a});
  graph.add_node("b_out", constant(3.0), {a});
  graph.validate();

  const std::vector<uint32_t> terminals = graph.terminal_nodes();
  ASSERT_EQ(terminals.size(), 2u);
  EXPECT_EQ(graph.nodes()[terminals[0]].name, "b_out");
  EXPECT_EQ(graph.nodes()[terminals[1]].name, "z_out");
}

TEST(GraphTest, DetectsCycles) {
  Graph graph;
  const uint32_t a = graph.add_node("a", constant(1.0));
  const uint32_t b = graph.add_node("b", constant(2.0), {a});
  graph.add_edge(b, a);  // close the loop: a -> b -> a
  EXPECT_THROW(graph.validate(), std::runtime_error);
}

TEST(GraphTest, RejectsDuplicateNamesAndDanglingEdges) {
  Graph graph;
  graph.add_node("a", constant(1.0));
  EXPECT_THROW(graph.add_node("a", constant(2.0)), std::runtime_error);
  EXPECT_THROW(graph.add_node("b", constant(3.0), {9}), std::runtime_error);
}

TEST(GraphTest, RejectsSelfEdgeAndDuplicateEdge) {
  Graph graph;
  const uint32_t a = graph.add_node("a", constant(1.0));
  const uint32_t b = graph.add_node("b", constant(2.0), {a});
  graph.add_edge(a, b);
  EXPECT_THROW(graph.validate(), std::runtime_error);

  Graph self;
  const uint32_t s = self.add_node("s", constant(1.0));
  self.add_edge(s, s);
  EXPECT_THROW(self.validate(), std::runtime_error);
}

TEST(GraphTest, IdLookupAndSharedStateFlag) {
  Graph graph;
  graph.add_node("a", constant(1.0));
  graph.add_node("b", constant(2.0), {0});
  graph.mark_shared_state("b");
  graph.validate();
  EXPECT_EQ(graph.id_of("a"), 0u);
  EXPECT_EQ(graph.id_of("b"), 1u);
  EXPECT_TRUE(graph.nodes()[1].shared_state);
  EXPECT_FALSE(graph.nodes()[0].shared_state);
  EXPECT_THROW(graph.id_of("missing"), std::runtime_error);
}
