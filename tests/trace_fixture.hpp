#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "dettrace/hash.hpp"
#include "dettrace/trace.hpp"

namespace dettrace_test {

// Builds a synthetic, internally consistent trace. Output hashes are derived
// from the supplied values, and input hashes are derived from parent output
// hashes, so the result can be fed to compare()/bisect() directly.
inline dettrace::Trace make_trace(const std::vector<std::string>& names,
                                  const std::vector<std::vector<uint32_t>>& deps,
                                  const std::vector<std::vector<double>>& values,
                                  const std::vector<uint32_t>& thread_slots = {},
                                  const std::vector<uint32_t>& seqs = {},
                                  const std::vector<uint32_t>& flags = {}, uint64_t seed = 1,
                                  uint64_t final_hash = 0, uint64_t run_id = 0, uint32_t mode = 0) {
  dettrace::Trace trace;
  const uint32_t count = static_cast<uint32_t>(names.size());
  trace.header.node_count = count;
  trace.header.record_count = count;
  trace.header.seed = seed;
  trace.header.run_id = run_id;
  trace.header.mode = mode;
  trace.header.final_output_hash = final_hash;
  std::snprintf(trace.header.graph_name, sizeof(trace.header.graph_name), "synthetic");

  trace.names = names;
  trace.deps = deps;
  trace.values = values;
  trace.records.resize(count);

  for (uint32_t id = 0; id < count; ++id) {
    auto& record = trace.records[id];
    record.node_id = id;
    record.thread_slot = id < thread_slots.size() ? thread_slots[id] : id;
    record.seq = id < seqs.size() ? seqs[id] : id;
    record.pad = id < flags.size() ? flags[id] : 0;
    record.output_hash = dettrace::hash_doubles(values[id]);

    uint64_t input_hash = 0;
    if (deps[id].empty()) {
      input_hash = dettrace::hash_string(names[id]);
      input_hash = dettrace::hash_combine(input_hash, seed);
    } else {
      input_hash = 0x243f6a8885a308d3ULL;
      for (uint32_t parent : deps[id]) {
        input_hash = dettrace::hash_combine(input_hash, trace.records[parent].output_hash);
      }
    }
    record.input_hash = input_hash;
  }
  return trace;
}

}  // namespace dettrace_test
