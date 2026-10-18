#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dettrace/graph.hpp"

namespace dettrace {

enum class InjectionKind {
  None = 0,
  RaceOnSharedAccumulator,
  FloatReorderReduction,
  UninitializedBuffer,
  ThreadSlotJitter,
  InputNondeterminism,
};

struct InjectionSpec {
  std::string node_name;
  InjectionKind kind = InjectionKind::None;
  double probability = 1.0;
  uint64_t seed = 0;
};

InjectionKind parse_injection_kind(const std::string& text);
std::string injection_kind_name(InjectionKind kind);

// Parses "node=KIND[:probability]". KIND is one of: race, float_reorder,
// uninit, jitter, input_nondet (case-insensitive, hyphens allowed).
InjectionSpec parse_injection_spec(const std::string& text);

// Per-run injector. Construction decides (reproducibly) which specs fire for
// this run; the scheduler then calls before_node/after_node around the stage.
class Injector {
 public:
  struct Decision {
    bool active = false;
    InjectionKind kind = InjectionKind::None;
    uint64_t rng_seed = 0;
  };

  Injector(const Graph& graph, const std::vector<InjectionSpec>& specs, uint64_t run_seed,
           uint64_t run_id);

  Decision decision(uint32_t node_id) const;
  bool shared_state(uint32_t node_id) const;

  // May permute inputs (FloatReorderReduction) or sleep (ThreadSlotJitter).
  void before_node(const Decision& decision, NodeInputs* inputs, uint32_t node_id) const;

  // May perturb output values (race, uninitialized read, input nondeterminism).
  void after_node(const Decision& decision, NodeOutput* output, uint32_t node_id) const;

 private:
  uint64_t run_id_;
  std::vector<Decision> decisions_;
};

}  // namespace dettrace
