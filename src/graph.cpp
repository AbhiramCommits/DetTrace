#include "dettrace/graph.hpp"

#include <algorithm>
#include <functional>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>

namespace dettrace {

uint32_t Graph::add_node(const std::string& name, NodeFn fn, const std::vector<uint32_t>& deps) {
  if (name.empty())
    throw std::runtime_error("node name must not be empty");
  if (name_to_id_.count(name) != 0)
    throw std::runtime_error("duplicate node name: " + name);
  if (!fn)
    throw std::runtime_error("node '" + name + "' has an empty function");

  std::set<uint32_t> unique;
  for (uint32_t dep : deps) {
    if (dep >= nodes_.size()) {
      throw std::runtime_error("node '" + name + "' depends on a node that does not exist yet");
    }
    if (!unique.insert(dep).second) {
      throw std::runtime_error("node '" + name + "' lists the same dependency twice");
    }
  }

  Node node;
  node.id = static_cast<uint32_t>(nodes_.size());
  node.name = name;
  node.fn = std::move(fn);
  node.deps.assign(unique.begin(), unique.end());
  nodes_.push_back(std::move(node));
  name_to_id_.emplace(name, nodes_.back().id);
  validated_ = false;
  return nodes_.back().id;
}

void Graph::add_edge(uint32_t parent, uint32_t child) {
  if (parent >= nodes_.size() || child >= nodes_.size()) {
    throw std::runtime_error("add_edge references an unknown node");
  }
  nodes_[child].deps.push_back(parent);
  validated_ = false;
}

void Graph::mark_shared_state(const std::string& name) {
  nodes_[id_of(name)].shared_state = true;
}

uint32_t Graph::id_of(const std::string& name) const {
  const auto it = name_to_id_.find(name);
  if (it == name_to_id_.end())
    throw std::runtime_error("unknown node: " + name);
  return it->second;
}

bool Graph::has_node(const std::string& name) const {
  return name_to_id_.count(name) != 0;
}

size_t Graph::edge_count() const {
  size_t edges = 0;
  for (const Node& node : nodes_) edges += node.deps.size();
  return edges;
}

std::vector<uint32_t> Graph::terminal_nodes() const {
  std::vector<uint32_t> terminals;
  for (uint32_t id : topo_) {
    if (nodes_[id].dependents.empty())
      terminals.push_back(id);
  }
  return terminals;
}

void Graph::validate() {
  const size_t count = nodes_.size();
  if (count == 0)
    throw std::runtime_error("graph has no nodes");

  for (Node& node : nodes_) node.dependents.clear();

  for (size_t child = 0; child < count; ++child) {
    Node& node = nodes_[child];
    if (node.id != child)
      throw std::runtime_error("graph node ids are not contiguous");
    if (node.name.empty())
      throw std::runtime_error("graph contains a node with an empty name");
    std::sort(node.deps.begin(), node.deps.end());
    for (size_t i = 0; i < node.deps.size(); ++i) {
      const uint32_t parent = node.deps[i];
      if (parent >= count) {
        throw std::runtime_error("node '" + node.name + "' has a dangling dependency");
      }
      if (parent == child)
        throw std::runtime_error("node '" + node.name + "' depends on itself");
      if (i > 0 && node.deps[i - 1] == parent) {
        throw std::runtime_error("node '" + node.name + "' has a duplicate dependency");
      }
      nodes_[parent].dependents.push_back(static_cast<uint32_t>(child));
    }
  }

  for (Node& node : nodes_) std::sort(node.dependents.begin(), node.dependents.end());

  // DFS coloring: white = unvisited, gray = on the current stack, black = done.
  std::vector<uint8_t> color(count, 0);
  std::function<void(uint32_t)> visit = [&](uint32_t id) {
    color[id] = 1;
    for (uint32_t parent : nodes_[id].deps) {
      if (color[parent] == 1) {
        throw std::runtime_error("cycle detected in graph at node '" + nodes_[id].name + "'");
      }
      if (color[parent] == 0)
        visit(parent);
    }
    color[id] = 2;
  };
  for (uint32_t id = 0; id < count; ++id) {
    if (color[id] == 0)
      visit(id);
  }

  // Kahn's algorithm with a name-ordered ready set: stable canonical order.
  std::vector<uint32_t> indegree(count, 0);
  for (const Node& node : nodes_) {
    indegree[node.id] = static_cast<uint32_t>(node.deps.size());
  }
  using Entry = std::pair<std::string, uint32_t>;
  std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> ready;
  for (const Node& node : nodes_) {
    if (indegree[node.id] == 0)
      ready.emplace(node.name, node.id);
  }

  topo_.clear();
  topo_.reserve(count);
  while (!ready.empty()) {
    const Entry entry = ready.top();
    ready.pop();
    const uint32_t id = entry.second;
    topo_.push_back(id);
    for (uint32_t child : nodes_[id].dependents) {
      if (--indegree[child] == 0)
        ready.emplace(nodes_[child].name, child);
    }
  }
  if (topo_.size() != count)
    throw std::runtime_error("cycle detected in graph");

  rank_.assign(count, 0);
  for (uint32_t position = 0; position < count; ++position) rank_[topo_[position]] = position;
  validated_ = true;
}

}  // namespace dettrace
