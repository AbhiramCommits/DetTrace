#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dettrace {

constexpr uint32_t kTraceVersion = 1;
constexpr size_t kTraceHeaderSize = 128;
constexpr size_t kNodeRecordSize = 48;
constexpr size_t kGraphNameBytes = 32;

// Fixed 48-byte per-node record. See docs/trace_format.md for byte offsets.
struct NodeRecord {
  uint32_t node_id = 0;
  uint32_t thread_slot = 0;
  uint64_t input_hash = 0;
  uint64_t output_hash = 0;
  uint64_t start_ns = 0;  // nanoseconds since run start
  uint64_t end_ns = 0;    // nanoseconds since run start
  uint32_t seq = 0;       // completion order (det: canonical order)
  uint32_t pad = 0;
};

// Fixed 128-byte file header. The required fields from the project brief are
// the first 40 bytes; the remaining fields carry integrity, summary, and
// section metadata used by the diff/analysis tools.
struct TraceHeader {
  char magic[8] = {'D', 'T', 'T', 'R', 'A', 'C', 'E', '1'};
  uint32_t version = kTraceVersion;
  uint32_t node_count = 0;
  uint64_t run_id = 0;
  uint64_t seed = 0;
  uint32_t mode = 0;  // 0 = deterministic, 1 = nondeterministic
  uint32_t record_count = 0;
  uint64_t records_fnv = 0;        // FNV-1a of the serialized record block
  uint64_t final_output_hash = 0;  // hash of terminal outputs in canonical order
  char graph_name[kGraphNameBytes] = {};
  uint32_t dep_count = 0;  // total number of dependency edges
  uint32_t reserved32 = 0;
  uint64_t wall_ns = 0;
  uint64_t reserved64[3] = {0, 0, 0};
};

static_assert(sizeof(NodeRecord) == kNodeRecordSize, "NodeRecord must stay 48 bytes");
static_assert(sizeof(TraceHeader) == kTraceHeaderSize, "TraceHeader must stay 128 bytes");
static_assert(offsetof(NodeRecord, node_id) == 0, "trace layout changed");
static_assert(offsetof(NodeRecord, thread_slot) == 4, "trace layout changed");
static_assert(offsetof(NodeRecord, input_hash) == 8, "trace layout changed");
static_assert(offsetof(NodeRecord, output_hash) == 16, "trace layout changed");
static_assert(offsetof(NodeRecord, start_ns) == 24, "trace layout changed");
static_assert(offsetof(NodeRecord, end_ns) == 32, "trace layout changed");
static_assert(offsetof(NodeRecord, seq) == 40, "trace layout changed");
static_assert(offsetof(TraceHeader, records_fnv) == 40, "trace layout changed");
static_assert(offsetof(TraceHeader, final_output_hash) == 48, "trace layout changed");
static_assert(offsetof(TraceHeader, graph_name) == 56, "trace layout changed");
static_assert(offsetof(TraceHeader, dep_count) == 88, "trace layout changed");
static_assert(offsetof(TraceHeader, wall_ns) == 96, "trace layout changed");

// In-memory representation of a trace file. `deps` and `values` are indexed by
// node id. `values` is the raw output vector of each node, retained so that the
// cause classifier can compare magnitudes and mantissa bits.
struct Trace {
  TraceHeader header;
  std::vector<NodeRecord> records;
  std::vector<std::string> names;
  std::vector<std::vector<uint32_t>> deps;
  std::vector<std::vector<double>> values;

  const NodeRecord* find(uint32_t node_id) const;
  std::string name_of(uint32_t node_id) const;
};

// Append-only writer. Records are sorted by node_id on write. The name table is
// the final section of the file. write() must be called exactly once.
class TraceWriter {
 public:
  explicit TraceWriter(std::string path);

  void set_header(const TraceHeader& header);
  void append(const NodeRecord& record);
  void set_name(uint32_t node_id, const std::string& name);
  void set_deps(uint32_t node_id, const std::vector<uint32_t>& parents);
  void set_values(uint32_t node_id, const std::vector<double>& values);

  // Serializes and writes the file. Throws std::runtime_error on I/O errors or
  // inconsistent metadata (e.g. duplicate node ids).
  void write();

  const std::string& path() const { return path_; }

 private:
  std::string path_;
  TraceHeader header_;
  std::vector<NodeRecord> records_;
  std::vector<std::string> names_;
  std::vector<std::vector<uint32_t>> deps_;
  std::vector<std::vector<double>> values_;
  bool written_ = false;
};

class TraceReader {
 public:
  // Throws std::runtime_error with a descriptive message on corruption,
  // truncation, bad magic/version, or checksum mismatch.
  static Trace load(const std::string& path);

  // Non-throwing variant.
  static bool load(const std::string& path, Trace* out, std::string* error);
};

// Helpers shared by the writer and tests.
std::vector<uint8_t> serialize_record(const NodeRecord& record);
uint64_t checksum_records(const std::vector<NodeRecord>& records);

}  // namespace dettrace
