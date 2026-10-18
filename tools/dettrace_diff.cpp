#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "dettrace/diverge.hpp"
#include "dettrace/trace.hpp"

namespace {

void usage() {
  std::printf(
      "dettrace_diff - localize the first divergence between trace files\n\n"
      "Usage:\n"
      "  dettrace_diff traces/*.dtt [--json report.json] [--quiet]\n\n"
      "Options:\n"
      "  --json FILE   also write the machine-readable report\n"
      "  --quiet       suppress the human-readable report\n"
      "  -h, --help    show this help\n\n"
      "With two or more traces, bisect() groups runs by final hash, compares\n"
      "representatives, and reports the root node and cause class.\n");
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::vector<std::string> paths;
    std::string json_path;
    bool quiet = false;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "-h" || arg == "--help") {
        usage();
        return 0;
      }
      if (arg == "--json") {
        if (i + 1 >= argc)
          throw std::runtime_error("--json requires a file path");
        json_path = argv[++i];
      } else if (arg == "--quiet") {
        quiet = true;
      } else if (!arg.empty() && arg[0] == '-') {
        throw std::runtime_error("unknown argument: " + arg);
      } else {
        paths.push_back(arg);
      }
    }

    if (paths.size() < 2) {
      throw std::runtime_error("need at least two trace files (got " +
                               std::to_string(paths.size()) + ")");
    }

    std::vector<dettrace::Trace> traces;
    traces.reserve(paths.size());
    for (const std::string& path : paths) traces.push_back(dettrace::TraceReader::load(path));

    const dettrace::DivergenceReport report = dettrace::bisect(traces);
    if (!quiet)
      std::printf("%s", report.to_text().c_str());

    if (!json_path.empty()) {
      std::ofstream out(json_path, std::ios::trunc);
      if (!out)
        throw std::runtime_error("cannot open JSON output: " + json_path);
      out << report.to_json();
      if (!out)
        throw std::runtime_error("failed while writing JSON output: " + json_path);
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "dettrace_diff: %s\n", error.what());
    return 1;
  }
}
