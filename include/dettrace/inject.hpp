#pragma once

#include <cstdint>
#include <string>
#include <vector>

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

}  // namespace dettrace
