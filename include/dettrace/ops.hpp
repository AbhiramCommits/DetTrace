#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "dettrace/graph.hpp"

namespace dettrace {

// Small deterministic PRNG used by stages and by the scheduler. It is not
// std::mt19937 because its output must be identical on every platform/standard
// library implementation we support.
class Rng {
 public:
  explicit Rng(uint64_t seed);

  uint64_t next_u64();
  double uniform();         // [0, 1)
  double uniform_signed();  // [-1, 1)
  double normal();          // Irwin-Hall approximation, deterministic
  uint32_t below(uint32_t bound);

 private:
  uint64_t state_;
};

// Stage factories. A stage receives zero or more upstream outputs and returns
// a new output. Unless documented otherwise, stages validate input sizes.
NodeFn source_random(size_t n);
NodeFn map_scale(double factor);
NodeFn map_exp_clamp(double low, double high);
NodeFn fir_filter(std::vector<double> taps);
NodeFn stencil3();
NodeFn sum_reduce();   // element-wise sum in the order the scheduler supplies
NodeFn dot_product();  // scalar dot product of the first two inputs
NodeFn concat();
NodeFn sort_merge();
NodeFn matmul_block(size_t k);
NodeFn histogram(size_t bins);

// Benchmark pipeline builders.
Graph build_wide_fanout();
Graph build_deep_chain();
Graph build_graph(const std::string& name);
std::vector<std::string> graph_names();

}  // namespace dettrace
