#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "dettrace/hash.hpp"
#include "dettrace/ops.hpp"

namespace {

using dettrace::NodeFn;
using dettrace::NodeInputs;
using dettrace::NodeOutput;

NodeOutput make_output(std::vector<double> values) {
  NodeOutput output;
  output.values = std::move(values);
  return output;
}

// Owns the NodeOutput objects so NodeInputs can hold stable pointers into them.
struct InputSet {
  std::vector<NodeOutput> storage;
  NodeInputs inputs;

  InputSet(std::initializer_list<NodeOutput> outputs) : storage(outputs) {
    for (const NodeOutput& output : storage) inputs.outputs.push_back(&output);
    inputs.node_seed = 12345;
  }
};

}  // namespace

TEST(OpsTest, SourceIsSeededAndDeterministic) {
  const NodeFn source = dettrace::source_random(32);
  NodeInputs inputs;
  inputs.node_seed = 777;
  const NodeOutput first = source(inputs);
  const NodeOutput second = source(inputs);
  EXPECT_EQ(first.values, second.values);
  EXPECT_EQ(first.values.size(), 32u);

  NodeInputs other;
  other.node_seed = 778;
  EXPECT_NE(source(other).values, first.values);
}

TEST(OpsTest, MapScaleAndExpClamp) {
  InputSet set{make_output({1.0, -2.0, 0.5})};
  const NodeOutput scaled = dettrace::map_scale(2.5)(set.inputs);
  EXPECT_EQ(scaled.values, (std::vector<double>{2.5, -5.0, 1.25}));

  const NodeOutput clamped = dettrace::map_exp_clamp(0.5, 1.5)(set.inputs);
  EXPECT_NEAR(clamped.values[0], std::exp(0.35), 1e-15);
  EXPECT_NEAR(clamped.values[1], 0.5, 1e-15);
  EXPECT_NEAR(clamped.values[2], std::exp(0.175), 1e-15);
}

TEST(OpsTest, FirFilterMatchesReference) {
  const std::vector<double> taps{0.5, 0.25, 0.125};
  InputSet set{make_output({1.0, 2.0, 3.0, 4.0})};
  const NodeOutput output = dettrace::fir_filter(taps)(set.inputs);
  ASSERT_EQ(output.values.size(), 4u);
  EXPECT_DOUBLE_EQ(output.values[0], 0.5);
  EXPECT_DOUBLE_EQ(output.values[1], 2.0 * 0.5 + 1.0 * 0.25);
  EXPECT_DOUBLE_EQ(output.values[2], 3.0 * 0.5 + 2.0 * 0.25 + 1.0 * 0.125);
  EXPECT_DOUBLE_EQ(output.values[3], 4.0 * 0.5 + 3.0 * 0.25 + 2.0 * 0.125);
}

TEST(OpsTest, StencilAndReductions) {
  InputSet set{make_output({1.0, 2.0, 3.0, 4.0})};
  const NodeOutput stencil = dettrace::stencil3()(set.inputs);
  EXPECT_DOUBLE_EQ(stencil.values[0], 0.25 * 1.0 + 0.5 * 1.0 + 0.25 * 2.0);
  EXPECT_DOUBLE_EQ(stencil.values[3], 0.25 * 3.0 + 0.5 * 4.0 + 0.25 * 4.0);

  InputSet reduce_set{make_output({1.0, 2.0}), make_output({10.0, 20.0}),
                      make_output({100.0, 200.0})};
  const NodeOutput sum = dettrace::sum_reduce()(reduce_set.inputs);
  EXPECT_EQ(sum.values, (std::vector<double>{111.0, 222.0}));

  InputSet dot_set{make_output({1.0, 2.0}), make_output({10.0, 20.0})};
  const NodeOutput dot = dettrace::dot_product()(dot_set.inputs);
  ASSERT_EQ(dot.values.size(), 1u);
  EXPECT_DOUBLE_EQ(dot.values[0], 50.0);
}

TEST(OpsTest, ConcatSortMergeMatmulHistogram) {
  InputSet concat_set{make_output({3.0, 1.0}), make_output({2.0, 4.0})};
  const NodeOutput cat = dettrace::concat()(concat_set.inputs);
  EXPECT_EQ(cat.values, (std::vector<double>{3.0, 1.0, 2.0, 4.0}));

  const NodeOutput sorted = dettrace::sort_merge()(concat_set.inputs);
  EXPECT_EQ(sorted.values, (std::vector<double>{1.0, 2.0, 3.0, 4.0}));

  InputSet matmul_set{make_output({1.0, 2.0, 3.0, 4.0}), make_output({5.0, 6.0, 7.0, 8.0})};
  const NodeOutput product = dettrace::matmul_block(2)(matmul_set.inputs);
  EXPECT_EQ(product.values, (std::vector<double>{19.0, 22.0, 43.0, 50.0}));

  InputSet hist_set{make_output({0.0, 0.25, 0.75, 1.0})};
  const NodeOutput hist = dettrace::histogram(2)(hist_set.inputs);
  ASSERT_EQ(hist.values.size(), 2u);
  EXPECT_DOUBLE_EQ(hist.values[0], 0.5);
  EXPECT_DOUBLE_EQ(hist.values[1], 0.5);
}

TEST(OpsTest, ReductionOrderChangesBits) {
  InputSet forward_set{make_output({1.0e16}), make_output({1.0}), make_output({-1.0e16})};
  InputSet reordered_set{make_output({1.0e16}), make_output({-1.0e16}), make_output({1.0})};
  const NodeOutput forward = dettrace::sum_reduce()(forward_set.inputs);
  const NodeOutput reordered = dettrace::sum_reduce()(reordered_set.inputs);
  EXPECT_EQ(forward.values[0], 0.0);
  EXPECT_EQ(reordered.values[0], 1.0);
  EXPECT_NE(dettrace::hash_doubles(forward.values), dettrace::hash_doubles(reordered.values));
}
