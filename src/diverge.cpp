#include "dettrace/diverge.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dettrace {

namespace {

struct Topology {
  size_t count = 0;
  std::vector<std::vector<uint32_t>> deps;
  std::vector<std::vector<uint32_t>> children;
  std::vector<uint32_t> order;
  std::vector<uint32_t> depth;
  std::vector<uint32_t> rank;
};

Topology build_topology(const Trace& trace) {
  Topology topo;
  topo.count = trace.header.node_count;
  topo.deps = trace.deps;
  topo.deps.resize(topo.count);
  topo.children.assign(topo.count, {});
  topo.depth.assign(topo.count, 0);
  topo.rank.assign(topo.count, 0);

  bool deps_usable = true;
  for (uint32_t id = 0; id < topo.count; ++id) {
    for (uint32_t parent : topo.deps[id]) {
      if (parent >= topo.count)
        deps_usable = false;
    }
  }

  if (!deps_usable) {
    topo.order.resize(topo.count);
    for (uint32_t id = 0; id < topo.count; ++id) {
      topo.order[id] = id;
      topo.rank[id] = id;
    }
    return topo;
  }

  std::vector<uint32_t> indegree(topo.count, 0);
  for (uint32_t id = 0; id < topo.count; ++id) {
    indegree[id] = static_cast<uint32_t>(topo.deps[id].size());
    for (uint32_t parent : topo.deps[id]) topo.children[parent].push_back(id);
  }

  using Entry = std::pair<std::string, uint32_t>;
  std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> ready;
  for (uint32_t id = 0; id < topo.count; ++id) {
    if (indegree[id] == 0)
      ready.emplace(trace.name_of(id), id);
  }
  while (!ready.empty()) {
    const uint32_t id = ready.top().second;
    ready.pop();
    topo.order.push_back(id);
    for (uint32_t child : topo.children[id]) {
      if (--indegree[child] == 0)
        ready.emplace(trace.name_of(child), child);
    }
  }
  if (topo.order.size() != topo.count) {
    // Corrupt dependency information: fall back to node id order rather than
    // failing the whole report.
    topo.order.resize(topo.count);
    for (uint32_t id = 0; id < topo.count; ++id) topo.order[id] = id;
  }
  for (uint32_t position = 0; position < topo.count; ++position) {
    topo.rank[topo.order[position]] = position;
  }
  for (uint32_t id : topo.order) {
    uint32_t depth = 0;
    for (uint32_t parent : topo.deps[id]) depth = std::max(depth, topo.depth[parent] + 1);
    topo.depth[id] = depth;
  }
  return topo;
}

std::vector<uint32_t> ancestors_of(uint32_t id, const Topology& topo) {
  std::vector<uint32_t> result;
  std::vector<uint8_t> seen(topo.count, 0);
  std::vector<uint32_t> stack = topo.deps[id];
  while (!stack.empty()) {
    const uint32_t current = stack.back();
    stack.pop_back();
    if (seen[current])
      continue;
    seen[current] = 1;
    result.push_back(current);
    for (uint32_t parent : topo.deps[current]) stack.push_back(parent);
  }
  std::sort(result.begin(), result.end(),
            [&](uint32_t a, uint32_t b) { return topo.rank[a] < topo.rank[b]; });
  return result;
}

std::vector<uint32_t> descendants_of(uint32_t id, const Topology& topo) {
  std::vector<uint32_t> result;
  std::vector<uint8_t> seen(topo.count, 0);
  std::vector<uint32_t> stack = topo.children[id];
  while (!stack.empty()) {
    const uint32_t current = stack.back();
    stack.pop_back();
    if (seen[current])
      continue;
    seen[current] = 1;
    result.push_back(current);
    for (uint32_t child : topo.children[current]) stack.push_back(child);
  }
  std::sort(result.begin(), result.end(),
            [&](uint32_t a, uint32_t b) { return topo.rank[a] < topo.rank[b]; });
  return result;
}

bool values_differ_only_in_low_bits(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.empty() || b.empty() || a.size() != b.size())
    return false;
  bool saw_difference = false;
  for (size_t i = 0; i < a.size(); ++i) {
    const double x = a[i];
    const double y = b[i];
    if (std::isnan(x) || std::isnan(y) || !std::isfinite(x) || !std::isfinite(y))
      return false;
    if (x == y)
      continue;
    if (std::signbit(x) != std::signbit(y))
      return false;
    saw_difference = true;
    const double scale = std::max(std::fabs(x), std::fabs(y));
    const double difference = std::fabs(x - y);
    if (scale < 1e-12) {
      if (difference >= 1e-12)
        return false;
    } else if (difference / scale >= 1e-9) {
      return false;
    }
  }
  return saw_difference;
}

bool values_look_like_garbage(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size())
    return true;
  for (size_t i = 0; i < a.size(); ++i) {
    const double x = a[i];
    const double y = b[i];
    if (std::isnan(x) || std::isnan(y))
      return true;
    if (!std::isfinite(x) || !std::isfinite(y))
      return true;
    if (std::fabs(x) > 1e100 || std::fabs(y) > 1e100)
      return true;
    if (x == y)
      continue;
    const double scale = std::max(std::fabs(x), std::fabs(y));
    if (scale > 0.0 && std::fabs(x - y) / scale > 1e-3)
      return true;
  }
  return false;
}

bool values_differ_wildly(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size())
    return true;
  for (size_t i = 0; i < a.size(); ++i) {
    const double x = a[i];
    const double y = b[i];
    if (std::isnan(x) || std::isnan(y))
      return true;
    if (!std::isfinite(x) || !std::isfinite(y))
      return true;
    if (x == y)
      continue;
    const double scale = std::max(std::fabs(x), std::fabs(y));
    if (scale == 0.0)
      continue;
    if (std::fabs(x - y) / scale > 1e-6)
      return true;
  }
  return false;
}

std::string hex64(uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << std::setw(16) << std::setfill('0') << value;
  return out.str();
}

std::string json_escape(const std::string& text) {
  std::ostringstream out;
  for (unsigned char c : text) {
    switch (c) {
      case '"':
        out << "\\\"";
        break;
      case '\\':
        out << "\\\\";
        break;
      case '\n':
        out << "\\n";
        break;
      case '\r':
        out << "\\r";
        break;
      case '\t':
        out << "\\t";
        break;
      default:
        if (c < 0x20) {
          out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c)
              << std::dec;
        } else {
          out << static_cast<char>(c);
        }
    }
  }
  return out.str();
}

void append_id_array(std::ostringstream& out, const std::vector<uint32_t>& ids) {
  out << "[";
  for (size_t i = 0; i < ids.size(); ++i) {
    if (i != 0)
      out << ", ";
    out << ids[i];
  }
  out << "]";
}

CauseClass classify(const Trace& a, const Trace& b, uint32_t root, const NodeRecord& ra,
                    const NodeRecord& rb, bool thread_slot_differs, bool seq_differs,
                    bool inputs_agree, std::string* evidence) {
  const bool is_source = a.deps[root].empty();
  const bool has_multiple_inputs = a.deps[root].size() > 1;
  const bool shared_state = (ra.pad & 1u) != 0 || (rb.pad & 1u) != 0;
  const bool thread_evidence = thread_slot_differs || seq_differs;

  const std::vector<double> empty;
  const std::vector<double>& va = root < a.values.size() ? a.values[root] : empty;
  const std::vector<double>& vb = root < b.values.size() ? b.values[root] : empty;

  const bool low_bits = values_differ_only_in_low_bits(va, vb);
  const bool garbage = values_look_like_garbage(va, vb);
  const bool wild = values_differ_wildly(va, vb);

  // Rule 1: same (agreeing) inputs, multiple input edges, and a difference
  // confined to the low mantissa bits. This is the signature of a floating
  // point reduction whose operands arrived in a different order.
  if (has_multiple_inputs && inputs_agree && low_bits) {
    *evidence =
        "same input hashes; >1 input edge; outputs differ only in low mantissa bits "
        "(relative difference < 1e-9)";
    return CauseClass::UnorderedFloatReduction;
  }

  // Rule 2: a shared-state node whose output changes wildly while its inputs
  // agree, with thread-slot or completion-order evidence. A race on a
  // read-modify-write accumulator produces exactly this pattern.
  if (shared_state && inputs_agree && wild) {
    *evidence =
        "shared-state node; same input hashes; wild output difference; thread/seq changed=" +
        std::string(thread_evidence ? "yes" : "no");
    return CauseClass::ThreadInterleaving;
  }

  // Rule 3: a source node with the same seed but a different output. The graph
  // input itself is not reproducible, independent of scheduling.
  if (is_source && a.header.seed == b.header.seed && inputs_agree) {
    *evidence = "root is a source node with an identical run seed; external input changed";
    return CauseClass::InputNondeterminism;
  }

  // Rule 4: non-source node, no shared-state evidence, and values that look
  // like uninitialized memory: non-finite, enormous, or differing in high bits.
  if (!is_source && !shared_state && inputs_agree && (garbage || wild)) {
    *evidence = "non-source node; same input hashes; non-finite/enormous/high-bit-different values";
    return CauseClass::UninitializedRead;
  }

  // A shared-state node can still be a race even if the interleaving evidence
  // is weak in this particular pair.
  if (shared_state && inputs_agree) {
    *evidence = "shared-state node with differing output";
    return CauseClass::ThreadInterleaving;
  }

  *evidence = "no classification rule matched the observed hashes/values";
  return CauseClass::Unknown;
}

}  // namespace

const char* cause_class_name(CauseClass cause) {
  switch (cause) {
    case CauseClass::ThreadInterleaving:
      return "ThreadInterleaving";
    case CauseClass::UnorderedFloatReduction:
      return "UnorderedFloatReduction";
    case CauseClass::UninitializedRead:
      return "UninitializedRead";
    case CauseClass::InputNondeterminism:
      return "InputNondeterminism";
    case CauseClass::Unknown:
      return "Unknown";
  }
  return "Unknown";
}

const char* cause_class_slug(CauseClass cause) {
  switch (cause) {
    case CauseClass::ThreadInterleaving:
      return "thread_interleaving";
    case CauseClass::UnorderedFloatReduction:
      return "unordered_float_reduction";
    case CauseClass::UninitializedRead:
      return "uninitialized_read";
    case CauseClass::InputNondeterminism:
      return "input_nondeterminism";
    case CauseClass::Unknown:
      return "unknown";
  }
  return "unknown";
}

std::string DivergenceReport::to_text() const {
  std::ostringstream out;
  if (!divergent) {
    out << "No divergence across " << trace_count << " run";
    if (trace_count != 1)
      out << "s";
    out << " (all final hashes agree";
    if (!hash_classes.empty())
      out << ": " << hex64(hash_classes.front().final_hash);
    out << ").\n";
    if (!detail.empty())
      out << detail << "\n";
    return out.str();
  }

  out << "Divergence report\n";
  out << "  run A: final_hash=" << hex64(final_hash_a) << "\n";
  out << "  run B: final_hash=" << hex64(final_hash_b) << "\n";
  out << "  root: node " << root_node_id << " \"" << root_node_name << "\"\n";
  out << "  cause: " << cause_class_name(cause) << "\n";
  out << "  first divergence depth: " << first_divergence_depth << "\n";
  out << "  inputs agree: " << (inputs_agree ? "yes" : "no") << "\n";
  out << "  thread_slot differs: " << (thread_slot_differs ? "yes" : "no") << "\n";
  out << "  completion seq differs: " << (seq_differs ? "yes" : "no") << "\n";
  out << "  ancestors that agreed: " << agreed_ancestors.size() << "\n";
  out << "  contaminated downstream nodes: " << contaminated_nodes.size() << " [";
  for (size_t i = 0; i < contaminated_nodes.size(); ++i) {
    if (i != 0)
      out << ", ";
    out << contaminated_nodes[i];
  }
  out << "]\n";
  out << "  differing nodes: " << differing_nodes.size() << " [";
  for (size_t i = 0; i < differing_nodes.size(); ++i) {
    if (i != 0)
      out << ", ";
    out << differing_nodes[i];
  }
  out << "]\n";
  if (!per_node_first_divergence.empty()) {
    out << "  per-node first divergence depth:\n";
    for (const NodeDepth& node : per_node_first_divergence) {
      out << "    node " << node.node_id << ": depth " << node.depth << " (" << node.distinct_hashes
          << " hash classes)\n";
    }
  }
  if (hash_classes.size() > 1) {
    out << "  hash classes over " << trace_count << " runs:\n";
    for (const HashClass& group : hash_classes) {
      out << "    " << hex64(group.final_hash) << ": " << group.run_indices.size() << " run(s)\n";
    }
  }
  if (!detail.empty())
    out << "  evidence: " << detail << "\n";
  return out.str();
}

std::string DivergenceReport::to_json() const {
  std::ostringstream out;
  out << "{\n";
  out << "  \"divergent\": " << (divergent ? "true" : "false") << ",\n";
  out << "  \"trace_count\": " << trace_count << ",\n";
  out << "  \"root_node_id\": " << (divergent ? std::to_string(root_node_id) : "null") << ",\n";
  out << "  \"root_node_name\": \"" << json_escape(root_node_name) << "\",\n";
  out << "  \"cause\": \"" << cause_class_name(cause) << "\",\n";
  out << "  \"cause_slug\": \"" << cause_class_slug(cause) << "\",\n";
  out << "  \"thread_slot_differs\": " << (thread_slot_differs ? "true" : "false") << ",\n";
  out << "  \"seq_differs\": " << (seq_differs ? "true" : "false") << ",\n";
  out << "  \"inputs_agree\": " << (inputs_agree ? "true" : "false") << ",\n";
  out << "  \"first_divergence_depth\": " << first_divergence_depth << ",\n";
  out << "  \"final_hash_a\": \"" << hex64(final_hash_a) << "\",\n";
  out << "  \"final_hash_b\": \"" << hex64(final_hash_b) << "\",\n";
  out << "  \"representative_a\": " << representative_a << ",\n";
  out << "  \"representative_b\": " << representative_b << ",\n";
  out << "  \"agreed_ancestor_ids\": ";
  append_id_array(out, agreed_ancestors);
  out << ",\n";
  out << "  \"contaminated_ids\": ";
  append_id_array(out, contaminated_nodes);
  out << ",\n";
  out << "  \"differing_ids\": ";
  append_id_array(out, differing_nodes);
  out << ",\n";
  out << "  \"per_node_first_divergence\": [";
  for (size_t i = 0; i < per_node_first_divergence.size(); ++i) {
    if (i != 0)
      out << ", ";
    const NodeDepth& node = per_node_first_divergence[i];
    out << "{\"node_id\": " << node.node_id << ", \"depth\": " << node.depth
        << ", \"distinct_hashes\": " << node.distinct_hashes << "}";
  }
  out << "],\n";
  out << "  \"hash_classes\": [";
  for (size_t i = 0; i < hash_classes.size(); ++i) {
    if (i != 0)
      out << ", ";
    out << "{\"final_hash\": \"" << hex64(hash_classes[i].final_hash)
        << "\", \"count\": " << hash_classes[i].run_indices.size() << ", \"runs\": ";
    append_id_array(out, hash_classes[i].run_indices);
    out << "}";
  }
  out << "],\n";
  out << "  \"evidence\": \"" << json_escape(detail) << "\"\n";
  out << "}\n";
  return out.str();
}

DivergenceReport compare(const Trace& a, const Trace& b) {
  if (a.header.node_count != b.header.node_count) {
    throw std::runtime_error("cannot compare traces with different node counts");
  }
  if (a.header.node_count == 0)
    throw std::runtime_error("cannot compare empty traces");

  DivergenceReport report;
  report.trace_count = 2;
  report.final_hash_a = a.header.final_output_hash;
  report.final_hash_b = b.header.final_output_hash;

  const Topology topo = build_topology(a);

  uint32_t root = 0;
  bool found_root = false;
  std::vector<uint32_t> differing;
  for (uint32_t id : topo.order) {
    const NodeRecord* ra = a.find(id);
    const NodeRecord* rb = b.find(id);
    if (ra == nullptr || rb == nullptr) {
      throw std::runtime_error("trace is missing record for node " + std::to_string(id));
    }
    if (ra->output_hash != rb->output_hash) {
      differing.push_back(id);
      if (!found_root) {
        bool ancestors_agree = true;
        const std::vector<uint32_t> ancestors = ancestors_of(id, topo);
        for (uint32_t ancestor : ancestors) {
          const NodeRecord* aa = a.find(ancestor);
          const NodeRecord* ab = b.find(ancestor);
          if (aa == nullptr || ab == nullptr || aa->output_hash != ab->output_hash) {
            ancestors_agree = false;
            break;
          }
        }
        if (ancestors_agree) {
          root = id;
          found_root = true;
          report.agreed_ancestors = ancestors;
        }
      }
    }
  }

  report.differing_nodes = differing;
  report.hash_classes.push_back({a.header.final_output_hash, {0}});
  report.hash_classes.push_back({b.header.final_output_hash, {1}});

  if (!found_root) {
    report.divergent = false;
    report.detail = "all node output hashes agree";
    return report;
  }

  report.divergent = true;
  report.root_node_id = root;
  report.root_node_name = a.name_of(root);
  report.first_divergence_depth = topo.depth[root];

  const NodeRecord* ra = a.find(root);
  const NodeRecord* rb = b.find(root);
  report.thread_slot_differs = ra->thread_slot != rb->thread_slot;
  report.seq_differs = ra->seq != rb->seq;
  report.inputs_agree = ra->input_hash == rb->input_hash;

  const std::vector<uint32_t> descendants = descendants_of(root, topo);
  for (uint32_t id : descendants) {
    const NodeRecord* da = a.find(id);
    const NodeRecord* db = b.find(id);
    if (da != nullptr && db != nullptr && da->output_hash != db->output_hash) {
      report.contaminated_nodes.push_back(id);
    }
  }

  for (uint32_t id : differing) {
    report.per_node_first_divergence.push_back({id, topo.depth[id], 1});
  }

  report.detail.clear();
  report.cause = classify(a, b, root, *ra, *rb, report.thread_slot_differs, report.seq_differs,
                          report.inputs_agree, &report.detail);
  return report;
}

DivergenceReport bisect(const std::vector<Trace>& runs) {
  DivergenceReport report;
  report.trace_count = static_cast<uint32_t>(runs.size());
  if (runs.size() < 2) {
    report.detail = "need at least two traces to bisect";
    return report;
  }

  for (const Trace& run : runs) {
    if (run.header.node_count != runs.front().header.node_count) {
      throw std::runtime_error("bisect requires traces with the same node count");
    }
  }

  std::map<uint64_t, std::vector<uint32_t>> groups;
  for (uint32_t i = 0; i < runs.size(); ++i) {
    groups[runs[i].header.final_output_hash].push_back(i);
  }

  for (const auto& entry : groups) {
    report.hash_classes.push_back({entry.first, entry.second});
  }

  const Topology topo = build_topology(runs.front());
  for (uint32_t id = 0; id < topo.count; ++id) {
    std::set<uint64_t> hashes;
    for (const Trace& run : runs) {
      const NodeRecord* record = run.find(id);
      if (record != nullptr)
        hashes.insert(record->output_hash);
    }
    if (hashes.size() > 1) {
      report.per_node_first_divergence.push_back(
          {id, topo.depth[id], static_cast<uint32_t>(hashes.size())});
    }
  }

  if (groups.size() == 1) {
    report.divergent = false;
    report.final_hash_a = groups.begin()->first;
    report.final_hash_b = groups.begin()->first;
    report.detail = "all runs produced the same final output hash";
    return report;
  }

  // Pick representatives from the two largest hash classes (ties: lower hash).
  std::vector<std::pair<size_t, uint64_t>> order;
  order.reserve(groups.size());
  for (const auto& entry : groups) order.emplace_back(entry.second.size(), entry.first);
  std::sort(order.begin(), order.end(), [](const auto& left, const auto& right) {
    if (left.first != right.first)
      return left.first > right.first;
    return left.second < right.second;
  });

  report.representative_a = groups[order[0].second].front();
  report.representative_b = groups[order[1].second].front();

  DivergenceReport pair = compare(runs[report.representative_a], runs[report.representative_b]);
  pair.trace_count = static_cast<uint32_t>(runs.size());
  pair.hash_classes = report.hash_classes;
  pair.per_node_first_divergence = report.per_node_first_divergence;
  pair.representative_a = report.representative_a;
  pair.representative_b = report.representative_b;

  std::ostringstream detail;
  if (!pair.detail.empty())
    detail << pair.detail;
  if (groups.size() > 2) {
    if (!detail.str().empty())
      detail << "; ";
    detail << groups.size() << " hash classes over " << runs.size()
           << " runs; representative pair shown";
  }
  pair.detail = detail.str();
  return pair;
}

}  // namespace dettrace
