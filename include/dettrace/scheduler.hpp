#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dettrace/graph.hpp"
#include "dettrace/inject.hpp"
#include "dettrace/trace.hpp"

namespace dettrace {

enum class Mode : uint32_t { Deterministic = 0, Nondeterministic = 1 };

struct RunConfig {
  Mode mode = Mode::Deterministic;
  uint32_t threads = 1;
  uint64_t seed = 1;
  uint64_t run_id = 0;
  std::vector<InjectionSpec> injections;
};

struct RunResult {
  Trace trace;
  uint64_t final_output_hash = 0;
  uint64_t wall_ns = 0;
};

std::string mode_name(Mode mode);
Mode parse_mode(const std::string& text);

class Scheduler {
 public:
  Scheduler(const Graph& graph, RunConfig config);
  RunResult run();

 private:
  const Graph& graph_;
  RunConfig config_;
};

}  // namespace dettrace
