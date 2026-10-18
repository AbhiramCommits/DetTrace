#include "dettrace/inject.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "dettrace/hash.hpp"
#include "dettrace/ops.hpp"

namespace dettrace {

namespace {

std::string lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

void reorder_inputs(NodeInputs* inputs, uint64_t seed) {
  const size_t count = inputs->outputs.size();
  if (count < 2)
    return;
  Rng rng(seed);
  std::vector<size_t> order(count);
  for (size_t i = 0; i < count; ++i) order[i] = i;
  for (size_t i = count - 1; i > 0; --i) {
    const size_t j = static_cast<size_t>(rng.next_u64() % (i + 1));
    std::swap(order[i], order[j]);
  }
  bool identity = true;
  for (size_t i = 0; i < count; ++i) identity = identity && order[i] == i;
  if (identity) {
    // Guarantee an actual reorder for the injected run.
    std::rotate(order.begin(), order.begin() + 1, order.end());
  }
  std::vector<const NodeOutput*> outputs;
  std::vector<uint32_t> parents;
  outputs.reserve(count);
  parents.reserve(count);
  for (size_t index : order) {
    outputs.push_back(inputs->outputs[index]);
    if (index < inputs->parent_ids.size())
      parents.push_back(inputs->parent_ids[index]);
  }
  inputs->outputs = std::move(outputs);
  if (parents.size() == count)
    inputs->parent_ids = std::move(parents);
}

void inject_race(NodeOutput* output, uint64_t seed) {
  // A non-atomic read-modify-write accumulator touched by two threads. The
  // volatile qualification prevents the compiler from collapsing the loops;
  // it does not make the accesses atomic (that is the point of the injection).
  volatile double accumulator = static_cast<double>(seed % 97) * 0.5 + 1.0;
  std::atomic<bool> running{true};
  std::thread helper([&]() {
    while (running.load(std::memory_order_relaxed)) {
      accumulator = accumulator * 1.0000001192092896 + 0.5;
    }
  });
  for (int i = 0; i < 20000; ++i) {
    accumulator = accumulator + 0.25;
  }
  running.store(false, std::memory_order_relaxed);
  helper.join();
  const double final_value = accumulator;

  if (output->values.empty()) {
    output->values.push_back(final_value);
  } else {
    output->values[0] += final_value;
  }
}

__attribute__((noinline)) void dirty_stack(uint64_t seed) {
  volatile double buffer[128];
  for (size_t i = 0; i < 128; ++i) {
    const uint64_t bits = splitmix64(seed ^ (i + 1));
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(double));
    buffer[i] = value;
  }
}

__attribute__((noinline)) double read_uninitialized_stack(size_t index) {
  volatile double buffer[128];  // deliberately not initialized
  return buffer[index % 128];
}

void inject_uninitialized(NodeOutput* output, uint64_t seed, uint64_t run_id, uint32_t node_id) {
  // Pollute a stack frame with run-dependent bit patterns, return, then read a
  // same-sized uninitialized stack frame. The second read is a genuine read of
  // indeterminate memory and typically observes the previous frame's garbage.
  dirty_stack(seed ^ (run_id * 0x9e3779b97f4a7c15ULL) ^ (node_id + 1));
  const double garbage = read_uninitialized_stack(static_cast<size_t>(run_id * 7 + node_id * 13));

  if (output->values.empty()) {
    output->values.push_back(garbage);
  } else {
    output->values[output->values.size() / 2] = garbage;
  }
}

void inject_input_nondeterminism(NodeOutput* output, uint64_t run_id, uint32_t node_id) {
  const double delta = 1e-5 * static_cast<double>(run_id + 1);
  if (output->values.empty()) {
    output->values.push_back(delta);
    return;
  }
  for (size_t i = 0; i < output->values.size(); ++i) {
    output->values[i] += delta * (1.0 + 0.01 * static_cast<double>(i));
  }
  (void)node_id;
}

}  // namespace

InjectionKind parse_injection_kind(const std::string& text) {
  std::string key = lower(text);
  std::replace(key.begin(), key.end(), '-', '_');
  if (key == "race" || key == "race_on_shared_accumulator") {
    return InjectionKind::RaceOnSharedAccumulator;
  }
  if (key == "float_reorder" || key == "float_reorder_reduction" || key == "reorder") {
    return InjectionKind::FloatReorderReduction;
  }
  if (key == "uninit" || key == "uninitialized" || key == "uninitialized_buffer") {
    return InjectionKind::UninitializedBuffer;
  }
  if (key == "jitter" || key == "thread_slot_jitter")
    return InjectionKind::ThreadSlotJitter;
  if (key == "input_nondet" || key == "input_nondeterminism") {
    return InjectionKind::InputNondeterminism;
  }
  throw std::runtime_error("unknown injection kind: " + text);
}

std::string injection_kind_name(InjectionKind kind) {
  switch (kind) {
    case InjectionKind::None:
      return "none";
    case InjectionKind::RaceOnSharedAccumulator:
      return "thread_interleaving";
    case InjectionKind::FloatReorderReduction:
      return "unordered_float_reduction";
    case InjectionKind::UninitializedBuffer:
      return "uninitialized_read";
    case InjectionKind::ThreadSlotJitter:
      return "thread_slot_jitter";
    case InjectionKind::InputNondeterminism:
      return "input_nondeterminism";
  }
  return "unknown";
}

InjectionSpec parse_injection_spec(const std::string& text) {
  const size_t equals = text.find('=');
  if (equals == std::string::npos || equals == 0) {
    throw std::runtime_error("invalid --inject value '" + text +
                             "' (expected node=KIND[:probability])");
  }
  InjectionSpec spec;
  spec.node_name = text.substr(0, equals);
  std::string rest = text.substr(equals + 1);
  const size_t colon = rest.find(':');
  if (colon != std::string::npos) {
    const std::string probability = rest.substr(colon + 1);
    rest = rest.substr(0, colon);
    try {
      spec.probability = std::stod(probability);
    } catch (const std::exception&) {
      throw std::runtime_error("invalid injection probability: " + probability);
    }
    if (spec.probability < 0.0 || spec.probability > 1.0) {
      throw std::runtime_error("injection probability must be in [0, 1]");
    }
  }
  spec.kind = parse_injection_kind(rest);
  return spec;
}

Injector::Injector(const Graph& graph, const std::vector<InjectionSpec>& specs, uint64_t run_seed,
                   uint64_t run_id)
    : run_id_(run_id) {
  (void)run_seed;
  decisions_.assign(graph.node_count(), Decision{});
  for (const InjectionSpec& spec : specs) {
    if (!graph.has_node(spec.node_name)) {
      throw std::runtime_error("injection references unknown node: " + spec.node_name);
    }
    const uint32_t node_id = graph.id_of(spec.node_name);
    if (decisions_[node_id].active)
      continue;  // first matching spec wins
    const uint64_t seed = splitmix64(spec.seed ^ splitmix64(run_id_ + 1) ^
                                     splitmix64(static_cast<uint64_t>(node_id) + 1));
    Rng rng(seed);
    const double draw = rng.uniform();
    if (spec.probability > 0.0 && draw < spec.probability) {
      decisions_[node_id].active = true;
      decisions_[node_id].kind = spec.kind;
      decisions_[node_id].rng_seed = splitmix64(seed ^ 0xa0761d6478bd642fULL);
    }
  }
}

Injector::Decision Injector::decision(uint32_t node_id) const {
  if (node_id >= decisions_.size())
    return Decision{};
  return decisions_[node_id];
}

bool Injector::shared_state(uint32_t node_id) const {
  return decision(node_id).active &&
         decision(node_id).kind == InjectionKind::RaceOnSharedAccumulator;
}

void Injector::before_node(const Decision& decision, NodeInputs* inputs, uint32_t node_id) const {
  if (!decision.active)
    return;
  switch (decision.kind) {
    case InjectionKind::FloatReorderReduction:
      reorder_inputs(inputs, decision.rng_seed ^ node_id);
      break;
    case InjectionKind::ThreadSlotJitter: {
      Rng rng(decision.rng_seed ^ node_id);
      const uint32_t microseconds = 50 + rng.below(1450);
      std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
      break;
    }
    default:
      break;
  }
}

void Injector::after_node(const Decision& decision, NodeOutput* output, uint32_t node_id) const {
  if (!decision.active)
    return;
  switch (decision.kind) {
    case InjectionKind::RaceOnSharedAccumulator:
      inject_race(output, decision.rng_seed ^ node_id);
      break;
    case InjectionKind::UninitializedBuffer:
      inject_uninitialized(output, decision.rng_seed, run_id_, node_id);
      break;
    case InjectionKind::InputNondeterminism:
      inject_input_nondeterminism(output, run_id_, node_id);
      break;
    default:
      break;
  }
}

}  // namespace dettrace
