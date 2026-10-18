#include "dettrace/ops.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dettrace/hash.hpp"

namespace dettrace {

Rng::Rng(uint64_t seed) : state_(seed == 0 ? 0x9e3779b97f4a7c15ULL : seed) {}

uint64_t Rng::next_u64() {
  return splitmix64(state_++);
}

double Rng::uniform() {
  return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
}

double Rng::uniform_signed() {
  return uniform() * 2.0 - 1.0;
}

double Rng::normal() {
  // Irwin-Hall with 12 uniforms: mean 0, variance 1, no libm calls.
  double sum = 0.0;
  for (int i = 0; i < 12; ++i) sum += uniform();
  return sum - 6.0;
}

uint32_t Rng::below(uint32_t bound) {
  if (bound == 0)
    throw std::runtime_error("Rng::below called with zero bound");
  return static_cast<uint32_t>(next_u64() % bound);
}

namespace {

const std::vector<double>& require_input(const NodeInputs& inputs, size_t index,
                                         const char* stage) {
  if (inputs.outputs.size() <= index || inputs.outputs[index] == nullptr) {
    throw std::runtime_error(std::string(stage) + ": missing input " + std::to_string(index));
  }
  return inputs.outputs[index]->values;
}

std::vector<double> make_taps(size_t n, double frequency) {
  std::vector<double> taps;
  taps.reserve(n);
  double norm = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const double x = static_cast<double>(i + 1);
    const double value = std::sin(x * frequency) + 0.5 * std::cos(x * frequency * 0.37) +
                         0.25 * std::sin(x * frequency * 0.11);
    taps.push_back(value);
    norm += std::fabs(value);
  }
  if (norm > 0.0) {
    for (double& tap : taps) tap /= norm;
  }
  return taps;
}

uint32_t add(Graph& graph, const std::string& name, NodeFn fn, const std::vector<uint32_t>& deps) {
  return graph.add_node(name, std::move(fn), deps);
}

NodeFn chain_stage(size_t index, const std::vector<double>& taps) {
  switch (index % 5) {
    case 0:
    case 1:
      return fir_filter(taps);
    case 2:
      return map_exp_clamp(0.01, 16.0);
    case 3:
      return stencil3();
    default:
      return map_scale(0.75 + 0.05 * static_cast<double>(index % 7));
  }
}

}  // namespace

NodeFn source_random(size_t n) {
  return [n](const NodeInputs& inputs) {
    Rng rng(inputs.node_seed);
    NodeOutput output;
    output.values.resize(n);
    for (size_t i = 0; i < n; ++i) output.values[i] = rng.uniform_signed();
    output.blob.resize(16);
    for (int i = 0; i < 8; ++i) {
      output.blob[static_cast<size_t>(i)] =
          static_cast<uint8_t>((inputs.node_seed >> (8 * i)) & 0xff);
      output.blob[static_cast<size_t>(8 + i)] =
          static_cast<uint8_t>((static_cast<uint64_t>(n) >> (8 * i)) & 0xff);
    }
    return output;
  };
}

NodeFn map_scale(double factor) {
  return [factor](const NodeInputs& inputs) {
    const std::vector<double>& values = require_input(inputs, 0, "map_scale");
    NodeOutput output;
    output.values.resize(values.size());
    for (size_t i = 0; i < values.size(); ++i) output.values[i] = values[i] * factor;
    output.blob = inputs.outputs[0]->blob;
    return output;
  };
}

NodeFn map_exp_clamp(double low, double high) {
  return [low, high](const NodeInputs& inputs) {
    const std::vector<double>& values = require_input(inputs, 0, "map_exp_clamp");
    NodeOutput output;
    output.values.resize(values.size());
    for (size_t i = 0; i < values.size(); ++i) {
      double value = std::exp(0.35 * values[i]);
      value = std::max(low, std::min(high, value));
      output.values[i] = value;
    }
    output.blob = inputs.outputs[0]->blob;
    return output;
  };
}

NodeFn fir_filter(std::vector<double> taps) {
  return [taps = std::move(taps)](const NodeInputs& inputs) {
    if (taps.empty())
      throw std::runtime_error("fir_filter: empty tap vector");
    const std::vector<double>& values = require_input(inputs, 0, "fir_filter");
    NodeOutput output;
    output.values.resize(values.size());
    for (size_t i = 0; i < values.size(); ++i) {
      double accumulator = 0.0;
      // Zero-padded FIR: taps beyond the available history are still visited
      // (they multiply implicit zeros). This intentionally keeps the stage
      // compute-bound so the benchmark pipelines take tens of milliseconds.
      for (size_t j = 0; j < taps.size(); ++j) {
        if (j <= i)
          accumulator += taps[j] * values[i - j];
      }
      output.values[i] = accumulator;
    }
    output.blob = inputs.outputs[0]->blob;
    return output;
  };
}

NodeFn stencil3() {
  return [](const NodeInputs& inputs) {
    const std::vector<double>& values = require_input(inputs, 0, "stencil3");
    NodeOutput output;
    output.values.resize(values.size());
    for (size_t i = 0; i < values.size(); ++i) {
      const double left = values[i == 0 ? 0 : i - 1];
      const double center = values[i];
      const double right = values[i + 1 < values.size() ? i + 1 : i];
      output.values[i] = 0.25 * left + 0.5 * center + 0.25 * right;
    }
    output.blob = inputs.outputs[0]->blob;
    return output;
  };
}

NodeFn sum_reduce() {
  return [](const NodeInputs& inputs) {
    if (inputs.outputs.empty())
      throw std::runtime_error("sum_reduce: no inputs");
    const size_t size = require_input(inputs, 0, "sum_reduce").size();
    for (size_t k = 1; k < inputs.outputs.size(); ++k) {
      if (require_input(inputs, k, "sum_reduce").size() != size) {
        throw std::runtime_error("sum_reduce: input sizes differ");
      }
    }
    NodeOutput output;
    output.values.assign(size, 0.0);
    // The order of this loop is the reduction order. In nondeterministic mode
    // the scheduler supplies inputs in completion order, so changing that
    // order changes the low bits (or more) of the result.
    for (size_t k = 0; k < inputs.outputs.size(); ++k) {
      const std::vector<double>& values = inputs.outputs[k]->values;
      for (size_t i = 0; i < size; ++i) output.values[i] += values[i];
    }
    return output;
  };
}

NodeFn dot_product() {
  return [](const NodeInputs& inputs) {
    const std::vector<double>& a = require_input(inputs, 0, "dot_product");
    const std::vector<double>& b =
        inputs.outputs.size() > 1 ? require_input(inputs, 1, "dot_product") : a;
    if (a.size() != b.size())
      throw std::runtime_error("dot_product: input sizes differ");
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
    NodeOutput output;
    output.values = {sum};
    return output;
  };
}

NodeFn concat() {
  return [](const NodeInputs& inputs) {
    if (inputs.outputs.empty())
      throw std::runtime_error("concat: no inputs");
    NodeOutput output;
    for (const NodeOutput* input : inputs.outputs) {
      if (input == nullptr)
        throw std::runtime_error("concat: null input");
      output.values.insert(output.values.end(), input->values.begin(), input->values.end());
      output.blob.insert(output.blob.end(), input->blob.begin(), input->blob.end());
    }
    return output;
  };
}

NodeFn sort_merge() {
  return [](const NodeInputs& inputs) {
    if (inputs.outputs.empty())
      throw std::runtime_error("sort_merge: no inputs");
    NodeOutput output;
    for (const NodeOutput* input : inputs.outputs) {
      if (input == nullptr)
        throw std::runtime_error("sort_merge: null input");
      output.values.insert(output.values.end(), input->values.begin(), input->values.end());
    }
    std::sort(output.values.begin(), output.values.end());
    return output;
  };
}

NodeFn matmul_block(size_t k) {
  return [k](const NodeInputs& inputs) {
    if (k == 0)
      throw std::runtime_error("matmul_block: k must be positive");
    const std::vector<double>& a = require_input(inputs, 0, "matmul_block");
    const std::vector<double>& b =
        inputs.outputs.size() > 1 ? require_input(inputs, 1, "matmul_block") : a;
    if (a.size() < k * k || b.size() < k * k) {
      throw std::runtime_error("matmul_block: input smaller than k*k");
    }
    NodeOutput output;
    output.values.assign(k * k, 0.0);
    for (size_t row = 0; row < k; ++row) {
      for (size_t inner = 0; inner < k; ++inner) {
        const double av = a[row * k + inner];
        for (size_t col = 0; col < k; ++col) {
          output.values[row * k + col] += av * b[inner * k + col];
        }
      }
    }
    return output;
  };
}

NodeFn histogram(size_t bins) {
  return [bins](const NodeInputs& inputs) {
    if (bins == 0)
      throw std::runtime_error("histogram: bins must be positive");
    const std::vector<double>& values = require_input(inputs, 0, "histogram");
    if (values.empty())
      throw std::runtime_error("histogram: empty input");
    double low = values[0];
    double high = values[0];
    for (double value : values) {
      low = std::min(low, value);
      high = std::max(high, value);
    }
    const double span = high > low ? high - low : 1.0;
    NodeOutput output;
    output.values.assign(bins, 0.0);
    for (double value : values) {
      size_t index = static_cast<size_t>((value - low) / span * static_cast<double>(bins));
      if (index >= bins)
        index = bins - 1;
      output.values[index] += 1.0;
    }
    const double scale = 1.0 / static_cast<double>(values.size());
    for (double& count : output.values) count *= scale;
    return output;
  };
}

Graph build_wide_fanout() {
  static const std::vector<double> taps = make_taps(16384, 0.017);

  Graph graph;
  graph.set_name("wide_fanout");
  std::vector<uint32_t> sources;
  for (int i = 0; i < 4; ++i) {
    sources.push_back(add(graph, "src_" + std::to_string(i), source_random(2048), {}));
  }

  std::vector<uint32_t> layer1;
  for (int i = 0; i < 8; ++i) {
    std::vector<uint32_t> deps{sources[static_cast<size_t>(i % 4)]};
    NodeFn fn = (i % 2 == 0) ? fir_filter(taps) : map_exp_clamp(0.01, 8.0);
    layer1.push_back(add(graph, "l1_" + std::to_string(i), std::move(fn), deps));
  }

  std::vector<uint32_t> layer2;
  for (int i = 0; i < 8; ++i) {
    std::vector<uint32_t> deps{layer1[static_cast<size_t>(i)]};
    NodeFn fn = (i < 4) ? fir_filter(taps) : stencil3();
    layer2.push_back(add(graph, "l2_" + std::to_string(i), std::move(fn), deps));
  }

  std::vector<uint32_t> layer3;
  for (int i = 0; i < 8; ++i) {
    std::vector<uint32_t> deps{layer2[static_cast<size_t>(i)],
                               layer2[static_cast<size_t>((i + 1) % 8)]};
    if (i < 4)
      deps.push_back(layer2[static_cast<size_t>((i + 4) % 8)]);
    layer3.push_back(add(graph, "l3_sum_" + std::to_string(i), sum_reduce(), deps));
  }

  std::vector<uint32_t> layer4;
  for (int i = 0; i < 6; ++i) {
    std::vector<uint32_t> deps{layer3[static_cast<size_t>((i * 2) % 8)]};
    NodeFn fn = (i < 3) ? fir_filter(taps) : map_scale(0.5 + 0.1 * i);
    layer4.push_back(add(graph, "l4_" + std::to_string(i), std::move(fn), deps));
  }

  std::vector<uint32_t> layer5;
  layer5.push_back(add(graph, "l5_sum_0", sum_reduce(), {layer4[0], layer4[1]}));
  layer5.push_back(add(graph, "l5_sum_1", sum_reduce(), {layer4[2], layer4[3]}));
  layer5.push_back(add(graph, "l5_sum_2", sum_reduce(), {layer4[0], layer4[2]}));
  layer5.push_back(add(graph, "l5_sum_3", sum_reduce(), {layer4[1], layer4[3]}));

  add(graph, "out_0", sum_reduce(), {layer5[0], layer5[1]});
  add(graph, "out_1", sum_reduce(), {layer5[2], layer5[3]});

  graph.validate();
  return graph;
}

Graph build_deep_chain() {
  static const std::vector<double> taps = make_taps(12288, 0.013);

  Graph graph;
  graph.set_name("deep_chain");

  const uint32_t a_source = add(graph, "a_src", source_random(1024), {});
  std::vector<uint32_t> a{a_source};
  for (int i = 0; i < 28; ++i) {
    a.push_back(add(graph, "a_" + std::to_string(i), chain_stage(static_cast<size_t>(i), taps),
                    {a.back()}));
  }

  const uint32_t b_source = add(graph, "b_src", source_random(1024), {});
  std::vector<uint32_t> b{b_source};
  for (int i = 0; i < 28; ++i) {
    b.push_back(add(graph, "b_" + std::to_string(i), chain_stage(static_cast<size_t>(i), taps),
                    {b.back()}));
  }

  // Equal-depth joins are the interesting part of the deep graph: which branch
  // wins the race to each join changes the floating-point reduction order.
  const uint32_t cross0 = add(graph, "cross_0", sum_reduce(), {a[9], b[9], a[8]});
  const uint32_t cross1 = add(graph, "cross_1", sum_reduce(), {a[19], b[19], b[18]});
  const uint32_t cross2 = add(graph, "cross_2", sum_reduce(), {a[28], b[28], b[27]});
  add(graph, "out_final", sum_reduce(), {cross0, cross1, cross2});

  graph.validate();
  return graph;
}

Graph build_graph(const std::string& name) {
  if (name == "wide_fanout")
    return build_wide_fanout();
  if (name == "deep_chain")
    return build_deep_chain();
  throw std::runtime_error("unknown graph: " + name);
}

std::vector<std::string> graph_names() {
  return {"wide_fanout", "deep_chain"};
}

}  // namespace dettrace
