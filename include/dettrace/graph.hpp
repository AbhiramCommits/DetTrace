#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dettrace {

struct NodeOutput {
  std::vector<double> values;
  std::vector<uint8_t> blob;
};

// Inputs handed to a node. `outputs` and `parent_ids` are ordered canonically
// (ascending parent node id) in deterministic mode and in completion order in
// nondeterministic mode. Node functions must therefore not assume that a
// reduction receives its operands in a fixed order unless the scheduler is in
// deterministic mode.
struct NodeInputs {
  std::vector<const NodeOutput*> outputs;
  std::vector<uint32_t> parent_ids;
  uint64_t run_seed = 0;
  uint64_t node_seed = 0;
  uint32_t node_id = 0;
  uint32_t thread_slot = 0;
  uint32_t mode = 0;
};

using NodeFn = std::function<NodeOutput(const NodeInputs&)>;

struct Node {
  uint32_t id = 0;
  std::string name;
  NodeFn fn;
  std::vector<uint32_t> deps;
  std::vector<uint32_t> dependents;
  bool shared_state = false;

  bool is_source() const { return deps.empty(); }
};

// A validated DAG. add_node() only accepts already-created parents, so ordinary
// construction cannot create a cycle; add_edge() exists for edge injection and
// for tests that need to prove cycle detection works.
class Graph {
 public:
  uint32_t add_node(const std::string& name, NodeFn fn, const std::vector<uint32_t>& deps = {});

  void add_edge(uint32_t parent, uint32_t child);
  void mark_shared_state(const std::string& name);
  void set_name(const std::string& name) { name_ = name; }
  const std::string& name() const { return name_; }

  // Throws std::runtime_error on cycles, dangling edges, self edges, duplicate
  // names, or duplicate edges. Recomputes in-degrees, dependents, and the
  // canonical topological order (ties broken by node name).
  void validate();
  bool validated() const { return validated_; }

  const std::vector<Node>& nodes() const { return nodes_; }
  const std::vector<uint32_t>& topo_order() const { return topo_; }
  const std::vector<uint32_t>& topo_rank() const { return rank_; }
  std::vector<uint32_t> terminal_nodes() const;

  uint32_t id_of(const std::string& name) const;
  bool has_node(const std::string& name) const;
  size_t node_count() const { return nodes_.size(); }
  size_t edge_count() const;

 private:
  std::vector<Node> nodes_;
  std::unordered_map<std::string, uint32_t> name_to_id_;
  std::string name_;
  std::vector<uint32_t> topo_;
  std::vector<uint32_t> rank_;
  bool validated_ = false;
};

}  // namespace dettrace
