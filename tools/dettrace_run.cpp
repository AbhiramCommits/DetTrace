#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "dettrace/graph.hpp"
#include "dettrace/inject.hpp"
#include "dettrace/ops.hpp"
#include "dettrace/scheduler.hpp"
#include "dettrace/trace.hpp"

namespace {

using dettrace::Graph;
using dettrace::InjectionSpec;
using dettrace::Mode;
using dettrace::RunConfig;
using dettrace::RunResult;
using dettrace::Scheduler;
using dettrace::Trace;
using dettrace::TraceWriter;

struct Options {
  std::string graph = "wide_fanout";
  Mode mode = Mode::Deterministic;
  uint32_t threads = 4;
  uint32_t runs = 1;
  uint64_t seed = 1;
  std::string out_dir = "traces";
  std::vector<InjectionSpec> injections;
  bool help = false;
};

void usage() {
  std::printf(
      "dettrace_run - execute a DetTrace graph and write one binary trace per run\n\n"
      "Usage:\n"
      "  dettrace_run [options]\n\n"
      "Options:\n"
      "  --graph NAME       wide_fanout | deep_chain (default: wide_fanout)\n"
      "  --mode MODE        det | nondet (default: det)\n"
      "  --threads N        thread-pool width (default: 4)\n"
      "  --runs K           number of runs (default: 1)\n"
      "  --seed S           run seed (default: 1)\n"
      "  --out-dir DIR      trace output directory (default: traces)\n"
      "  --inject SPEC      node=KIND[:probability], repeatable\n"
      "                     KIND: race | float_reorder | uninit | jitter | input_nondet\n"
      "  -h, --help         show this help\n\n"
      "Output: one .dtt file per run plus a final output hash line per run.\n");
}

uint64_t parse_u64(const std::string& text, const char* option) {
  try {
    size_t consumed = 0;
    const unsigned long long value = std::stoull(text, &consumed, 0);
    if (consumed != text.size())
      throw std::invalid_argument("trailing");
    return value;
  } catch (const std::exception&) {
    throw std::runtime_error(std::string("invalid value for ") + option + ": " + text);
  }
}

Options parse_args(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto next = [&](const char* name) -> std::string {
      if (i + 1 >= argc)
        throw std::runtime_error(std::string("missing value for ") + name);
      return argv[++i];
    };
    if (arg == "-h" || arg == "--help") {
      options.help = true;
    } else if (arg == "--graph") {
      options.graph = next("--graph");
    } else if (arg == "--mode") {
      options.mode = dettrace::parse_mode(next("--mode"));
    } else if (arg == "--threads") {
      options.threads = static_cast<uint32_t>(parse_u64(next("--threads"), "--threads"));
      if (options.threads == 0)
        throw std::runtime_error("--threads must be >= 1");
    } else if (arg == "--runs") {
      options.runs = static_cast<uint32_t>(parse_u64(next("--runs"), "--runs"));
      if (options.runs == 0)
        throw std::runtime_error("--runs must be >= 1");
    } else if (arg == "--seed") {
      options.seed = parse_u64(next("--seed"), "--seed");
    } else if (arg == "--out-dir") {
      options.out_dir = next("--out-dir");
    } else if (arg == "--inject") {
      InjectionSpec spec = dettrace::parse_injection_spec(next("--inject"));
      if (spec.seed == 0)
        spec.seed = options.seed;
      options.injections.push_back(spec);
    } else {
      throw std::runtime_error("unknown argument: " + arg);
    }
  }
  return options;
}

void write_trace(const std::string& path, const Trace& trace) {
  TraceWriter writer(path);
  writer.set_header(trace.header);
  for (const auto& record : trace.records) writer.append(record);
  for (size_t id = 0; id < trace.names.size(); ++id) {
    writer.set_name(static_cast<uint32_t>(id), trace.names[id]);
    if (id < trace.deps.size())
      writer.set_deps(static_cast<uint32_t>(id), trace.deps[id]);
    if (id < trace.values.size())
      writer.set_values(static_cast<uint32_t>(id), trace.values[id]);
  }
  writer.write();
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const Options options = parse_args(argc, argv);
    if (options.help) {
      usage();
      return 0;
    }

    Graph graph = dettrace::build_graph(options.graph);
    std::filesystem::create_directories(options.out_dir);

    std::set<uint64_t> hash_classes;
    std::printf("graph=%s mode=%s threads=%u runs=%u seed=%" PRIu64 " nodes=%zu edges=%zu\n",
                graph.name().c_str(), dettrace::mode_name(options.mode).c_str(), options.threads,
                options.runs, options.seed, graph.node_count(), graph.edge_count());

    for (uint32_t run = 0; run < options.runs; ++run) {
      RunConfig config;
      config.mode = options.mode;
      config.threads = options.threads;
      config.seed = options.seed;
      config.run_id = run;
      config.injections = options.injections;

      Scheduler scheduler(graph, config);
      RunResult result = scheduler.run();
      hash_classes.insert(result.final_output_hash);

      char filename[256];
      std::snprintf(filename, sizeof(filename), "%s_%s_%" PRIu64 "_run%03u.dtt",
                    graph.name().c_str(), dettrace::mode_name(options.mode).c_str(), options.seed,
                    run);
      const std::string path = (std::filesystem::path(options.out_dir) / filename).string();
      write_trace(path, result.trace);

      std::printf("run %u final_hash=%016" PRIx64 " wall_ms=%.3f records=%u trace=%s\n", run,
                  result.final_output_hash, static_cast<double>(result.wall_ns) / 1.0e6,
                  result.trace.header.record_count, path.c_str());
    }

    std::printf("summary graph=%s mode=%s threads=%u runs=%u distinct_hashes=%zu\n",
                graph.name().c_str(), dettrace::mode_name(options.mode).c_str(), options.threads,
                options.runs, hash_classes.size());
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "dettrace_run: %s\n", error.what());
    return 1;
  }
}
