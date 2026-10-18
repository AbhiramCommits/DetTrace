#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dettrace/trace.hpp"

namespace dettrace {

enum class CauseClass {
  ThreadInterleaving,
  UnorderedFloatReduction,
  UninitializedRead,
  InputNondeterminism,
  Unknown,
};

const char* cause_class_name(CauseClass cause);
const char* cause_class_slug(CauseClass cause);

struct HashClass {
  uint64_t final_hash = 0;
  std::vector<uint32_t> run_indices;
};

struct NodeDepth {
  uint32_t node_id = 0;
  uint32_t depth = 0;
  uint32_t distinct_hashes = 0;
};

struct DivergenceReport {
  bool divergent = false;
  uint32_t root_node_id = 0;
  std::string root_node_name;
  CauseClass cause = CauseClass::Unknown;
  bool thread_slot_differs = false;
  bool seq_differs = false;
  bool inputs_agree = true;

  uint32_t first_divergence_depth = 0;
  std::vector<uint32_t> agreed_ancestors;
  std::vector<uint32_t> contaminated_nodes;  // downstream nodes with differing outputs
  std::vector<uint32_t> differing_nodes;     // every node whose output differs
  std::vector<NodeDepth> per_node_first_divergence;

  std::vector<HashClass> hash_classes;
  uint32_t representative_a = 0;
  uint32_t representative_b = 0;
  uint64_t final_hash_a = 0;
  uint64_t final_hash_b = 0;
  uint32_t trace_count = 0;

  std::string detail;

  std::string to_text() const;
  std::string to_json() const;
};

// Localizes the divergence root between two traces. The root is the first node
// in canonical topological order whose output hash differs while every
// transitive ancestor agrees. A differing node below a differing ancestor is
// contaminated, not the root.
DivergenceReport compare(const Trace& a, const Trace& b);

// Groups runs by final output hash, picks representatives from two different
// classes, localizes the root, and reports per-node first-divergence depths.
// With fewer than two hash classes the result says "no divergence".
DivergenceReport bisect(const std::vector<Trace>& runs);

}  // namespace dettrace
