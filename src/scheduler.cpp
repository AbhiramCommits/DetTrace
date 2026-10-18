#include "dettrace/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

#include "dettrace/hash.hpp"
#include "dettrace/ops.hpp"

namespace dettrace {

namespace {

using Clock = std::chrono::steady_clock;

uint64_t hash_output(const NodeOutput& output) {
  uint64_t hash = hash_doubles(output.values);
  hash = hash_combine(hash, static_cast<uint64_t>(output.values.size()));
  hash = hash_combine(hash, hash_bytes(output.blob));
  hash = hash_combine(hash, static_cast<uint64_t>(output.blob.size()));
  return hash;
}

uint64_t source_input_hash(const Node& node, uint64_t seed) {
  uint64_t hash = hash_string(node.name);
  hash = hash_combine(hash, seed);
  hash = hash_combine(hash, node.id);
  return hash;
}

struct RunState {
  const Graph& graph;
  const RunConfig& config;
  size_t count;

  std::mutex mutex;
  std::condition_variable cv;
  std::priority_queue<std::pair<uint32_t, uint32_t>, std::vector<std::pair<uint32_t, uint32_t>>,
                      std::greater<std::pair<uint32_t, uint32_t>>>
      deterministic_ready;
  std::vector<uint32_t> nondeterministic_ready;

  std::vector<uint32_t> indegree;
  std::vector<uint32_t> completion_seq;
  std::vector<uint64_t> input_hash;
  std::vector<uint64_t> output_hash;
  std::vector<std::unique_ptr<NodeOutput>> outputs;
  std::vector<NodeRecord> records;

  std::atomic<uint32_t> completion_counter{0};
  uint32_t completed = 0;
  bool stop = false;
  std::exception_ptr first_error;
  Injector injector;

  Clock::time_point t0;

  RunState(const Graph& graph_in, const RunConfig& config_in)
      : graph(graph_in),
        config(config_in),
        count(graph_in.nodes().size()),
        indegree(count, 0),
        completion_seq(count, 0),
        input_hash(count, 0),
        output_hash(count, 0),
        outputs(count),
        records(count),
        injector(graph_in, config_in.injections, config_in.seed, config_in.run_id) {
    for (size_t i = 0; i < count; ++i) {
      indegree[i] = static_cast<uint32_t>(graph.nodes()[i].deps.size());
      records[i].node_id = static_cast<uint32_t>(i);
    }
    for (size_t i = 0; i < count; ++i) {
      if (indegree[i] == 0)
        push_ready(static_cast<uint32_t>(i));
    }
  }

  bool is_deterministic() const { return config.mode == Mode::Deterministic; }

  void push_ready(uint32_t id) {
    if (is_deterministic()) {
      deterministic_ready.emplace(graph.topo_rank()[id], id);
    } else {
      nondeterministic_ready.push_back(id);
    }
  }

  uint32_t pop_ready(Rng& rng) {
    if (is_deterministic()) {
      const auto entry = deterministic_ready.top();
      deterministic_ready.pop();
      return entry.second;
    }
    if (nondeterministic_ready.empty())
      throw std::runtime_error("ready queue underflow");
    const size_t index = static_cast<size_t>(rng.next_u64() % nondeterministic_ready.size());
    const uint32_t id = nondeterministic_ready[index];
    nondeterministic_ready[index] = nondeterministic_ready.back();
    nondeterministic_ready.pop_back();
    return id;
  }

  NodeInputs make_inputs(uint32_t id, uint32_t worker_slot) {
    const Node& node = graph.nodes()[id];
    std::vector<uint32_t> parents = node.deps;  // graph.validate() sorted ascending
    if (!is_deterministic()) {
      std::stable_sort(parents.begin(), parents.end(), [&](uint32_t a, uint32_t b) {
        if (completion_seq[a] != completion_seq[b])
          return completion_seq[a] < completion_seq[b];
        return a < b;
      });
    }

    NodeInputs inputs;
    inputs.run_seed = config.seed;
    inputs.node_seed = splitmix64(config.seed ^ (0x9e3779b97f4a7c15ULL * (id + 1)));
    inputs.node_id = id;
    inputs.thread_slot = worker_slot;
    inputs.mode = static_cast<uint32_t>(config.mode);
    inputs.parent_ids = parents;
    inputs.outputs.reserve(parents.size());
    for (uint32_t parent : parents) inputs.outputs.push_back(outputs[parent].get());
    return inputs;
  }

  uint64_t compute_input_hash(uint32_t id) {
    const Node& node = graph.nodes()[id];
    if (node.deps.empty())
      return source_input_hash(node, config.seed);
    uint64_t hash = 0x243f6a8885a308d3ULL;
    for (uint32_t parent : node.deps) hash = hash_combine(hash, output_hash[parent]);
    hash = hash_combine(hash, static_cast<uint64_t>(node.deps.size()));
    return hash;
  }

  void worker(uint32_t slot, Rng rng) {
    const auto now_ns = [&](Clock::time_point when) {
      return static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(when - t0).count());
    };

    for (;;) {
      uint32_t id = 0;
      NodeInputs inputs;
      uint64_t in_hash = 0;
      {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] {
          return stop || !(is_deterministic() ? deterministic_ready.empty()
                                              : nondeterministic_ready.empty());
        });
        if (stop)
          return;
        id = pop_ready(rng);
        inputs = make_inputs(id, slot);
        in_hash = compute_input_hash(id);
      }

      const Injector::Decision injection = injector.decision(id);
      injector.before_node(injection, &inputs, id);

      const auto start = Clock::now();
      NodeOutput output;
      try {
        output = graph.nodes()[id].fn(inputs);
        injector.after_node(injection, &output, id);
      } catch (...) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!first_error)
          first_error = std::current_exception();
        stop = true;
        cv.notify_all();
        return;
      }
      const auto end = Clock::now();

      const uint64_t out_hash = hash_output(output);
      uint32_t seq = 0;
      if (is_deterministic()) {
        seq = graph.topo_rank()[id];
      } else {
        seq = completion_counter.fetch_add(1, std::memory_order_relaxed);
      }

      {
        std::lock_guard<std::mutex> lock(mutex);
        auto owned = std::make_unique<NodeOutput>(std::move(output));
        outputs[id] = std::move(owned);
        output_hash[id] = out_hash;
        input_hash[id] = in_hash;
        completion_seq[id] = seq;

        NodeRecord& record = records[id];
        record.node_id = id;
        record.thread_slot = slot;
        record.input_hash = in_hash;
        record.output_hash = out_hash;
        record.start_ns = now_ns(start);
        record.end_ns = now_ns(end);
        record.seq = seq;
        record.pad = (graph.nodes()[id].shared_state || injector.shared_state(id)) ? 1u : 0u;

        ++completed;
        for (uint32_t child : graph.nodes()[id].dependents) {
          if (--indegree[child] == 0)
            push_ready(child);
        }
        if (completed == count)
          stop = true;
        cv.notify_all();
      }
    }
  }
};

}  // namespace

std::string mode_name(Mode mode) {
  return mode == Mode::Deterministic ? "det" : "nondet";
}

Mode parse_mode(const std::string& text) {
  if (text == "det" || text == "deterministic")
    return Mode::Deterministic;
  if (text == "nondet" || text == "nondeterministic")
    return Mode::Nondeterministic;
  throw std::runtime_error("unknown mode: " + text + " (expected det or nondet)");
}

Scheduler::Scheduler(const Graph& graph, RunConfig config)
    : graph_(graph), config_(std::move(config)) {
  if (!graph_.validated())
    throw std::runtime_error("scheduler requires a validated graph");
  if (config_.threads == 0)
    throw std::runtime_error("thread count must be at least 1");
}

RunResult Scheduler::run() {
  RunState state(graph_, config_);
  state.t0 = Clock::now();

  std::vector<std::thread> workers;
  workers.reserve(config_.threads);
  for (uint32_t slot = 0; slot < config_.threads; ++slot) {
    const uint64_t rng_seed =
        splitmix64(config_.seed ^ (0xd1b54a32d192ed03ULL * (static_cast<uint64_t>(slot) + 1)));
    workers.emplace_back([&state, slot, rng_seed]() { state.worker(slot, Rng(rng_seed)); });
  }
  for (std::thread& worker : workers) worker.join();

  if (state.first_error)
    std::rethrow_exception(state.first_error);

  const auto finish = Clock::now();
  const uint64_t wall_ns = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(finish - state.t0).count());

  RunResult result;
  result.wall_ns = wall_ns;
  result.trace.header.node_count = static_cast<uint32_t>(graph_.node_count());
  result.trace.header.record_count = static_cast<uint32_t>(graph_.node_count());
  result.trace.header.run_id = config_.run_id;
  result.trace.header.seed = config_.seed;
  result.trace.header.mode = static_cast<uint32_t>(config_.mode);
  result.trace.header.wall_ns = wall_ns;
  std::strncpy(result.trace.header.graph_name, graph_.name().c_str(),
               sizeof(result.trace.header.graph_name) - 1);
  result.trace.records = state.records;

  uint64_t final_hash = 0;
  for (uint32_t id : graph_.terminal_nodes()) {
    final_hash = hash_combine(final_hash, state.output_hash[id]);
  }
  result.trace.header.final_output_hash = final_hash;
  result.final_output_hash = final_hash;

  result.trace.names.resize(state.count);
  result.trace.deps.resize(state.count);
  result.trace.values.resize(state.count);
  for (size_t id = 0; id < state.count; ++id) {
    result.trace.names[id] = graph_.nodes()[id].name;
    result.trace.deps[id] = graph_.nodes()[id].deps;
    result.trace.values[id] = state.outputs[id] ? state.outputs[id]->values : std::vector<double>{};
  }
  return result;
}

}  // namespace dettrace
