#include "dettrace/inject.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>

namespace dettrace {

namespace {

std::string lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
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

}  // namespace dettrace
