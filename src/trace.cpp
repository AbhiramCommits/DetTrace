#include "dettrace/trace.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unordered_set>

#include "dettrace/hash.hpp"

namespace dettrace {

namespace {

constexpr uint64_t kMaxReasonableCount = 1ull << 28;

void put_u32(std::vector<uint8_t>& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xffu));
}

void put_u64(std::vector<uint8_t>& out, uint64_t value) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xffu));
}

void put_double(std::vector<uint8_t>& out, double value) {
  uint64_t bits = 0;
  static_assert(sizeof(bits) == sizeof(value), "double must be 64-bit");
  std::memcpy(&bits, &value, sizeof(bits));
  put_u64(out, bits);
}

uint32_t read_u32(const std::vector<uint8_t>& data, size_t* pos) {
  if (*pos + 4 > data.size())
    throw std::runtime_error("trace truncated while reading u32");
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) value |= static_cast<uint32_t>(data[*pos + i]) << (8 * i);
  *pos += 4;
  return value;
}

uint64_t read_u64(const std::vector<uint8_t>& data, size_t* pos) {
  if (*pos + 8 > data.size())
    throw std::runtime_error("trace truncated while reading u64");
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value |= static_cast<uint64_t>(data[*pos + i]) << (8 * i);
  *pos += 8;
  return value;
}

double read_double(const std::vector<uint8_t>& data, size_t* pos) {
  const uint64_t bits = read_u64(data, pos);
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

std::string read_string(const std::vector<uint8_t>& data, size_t* pos, uint32_t length) {
  if (*pos + length > data.size())
    throw std::runtime_error("trace truncated while reading string");
  std::string value(reinterpret_cast<const char*>(data.data() + *pos), length);
  *pos += length;
  return value;
}

void serialize_header(std::vector<uint8_t>& out, const TraceHeader& header) {
  out.insert(out.end(), header.magic, header.magic + 8);
  put_u32(out, header.version);
  put_u32(out, header.node_count);
  put_u64(out, header.run_id);
  put_u64(out, header.seed);
  put_u32(out, header.mode);
  put_u32(out, header.record_count);
  put_u64(out, header.records_fnv);
  put_u64(out, header.final_output_hash);
  out.insert(out.end(), header.graph_name, header.graph_name + kGraphNameBytes);
  put_u32(out, header.dep_count);
  put_u32(out, header.reserved32);
  put_u64(out, header.wall_ns);
  for (uint64_t value : header.reserved64) put_u64(out, value);
}

TraceHeader parse_header(const std::vector<uint8_t>& data, size_t* pos) {
  if (data.size() < kTraceHeaderSize)
    throw std::runtime_error("trace file shorter than header");
  TraceHeader header;
  std::memcpy(header.magic, data.data(), 8);
  *pos = 8;
  header.version = read_u32(data, pos);
  header.node_count = read_u32(data, pos);
  header.run_id = read_u64(data, pos);
  header.seed = read_u64(data, pos);
  header.mode = read_u32(data, pos);
  header.record_count = read_u32(data, pos);
  header.records_fnv = read_u64(data, pos);
  header.final_output_hash = read_u64(data, pos);
  std::memcpy(header.graph_name, data.data() + *pos, kGraphNameBytes);
  *pos += kGraphNameBytes;
  header.dep_count = read_u32(data, pos);
  header.reserved32 = read_u32(data, pos);
  header.wall_ns = read_u64(data, pos);
  for (uint64_t& value : header.reserved64) value = read_u64(data, pos);
  return header;
}

void validate_count(uint32_t count, const char* what) {
  if (static_cast<uint64_t>(count) > kMaxReasonableCount) {
    throw std::runtime_error(std::string("unreasonable ") + what + " count in trace");
  }
}

}  // namespace

std::vector<uint8_t> serialize_record(const NodeRecord& record) {
  std::vector<uint8_t> out;
  out.reserve(kNodeRecordSize);
  put_u32(out, record.node_id);
  put_u32(out, record.thread_slot);
  put_u64(out, record.input_hash);
  put_u64(out, record.output_hash);
  put_u64(out, record.start_ns);
  put_u64(out, record.end_ns);
  put_u32(out, record.seq);
  put_u32(out, record.pad);
  return out;
}

uint64_t checksum_records(const std::vector<NodeRecord>& records) {
  std::vector<uint8_t> bytes;
  bytes.reserve(records.size() * kNodeRecordSize);
  for (const NodeRecord& record : records) {
    const std::vector<uint8_t> encoded = serialize_record(record);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
  }
  return fnv1a64(bytes.data(), bytes.size());
}

const NodeRecord* Trace::find(uint32_t node_id) const {
  const auto it =
      std::lower_bound(records.begin(), records.end(), node_id,
                       [](const NodeRecord& record, uint32_t id) { return record.node_id < id; });
  if (it == records.end() || it->node_id != node_id)
    return nullptr;
  return &*it;
}

std::string Trace::name_of(uint32_t node_id) const {
  if (node_id < names.size())
    return names[node_id];
  return "node_" + std::to_string(node_id);
}

TraceWriter::TraceWriter(std::string path) : path_(std::move(path)) {}

void TraceWriter::set_header(const TraceHeader& header) {
  header_ = header;
}

void TraceWriter::append(const NodeRecord& record) {
  records_.push_back(record);
}

void TraceWriter::set_name(uint32_t node_id, const std::string& name) {
  if (names_.size() <= node_id)
    names_.resize(static_cast<size_t>(node_id) + 1);
  names_[node_id] = name;
}

void TraceWriter::set_deps(uint32_t node_id, const std::vector<uint32_t>& parents) {
  if (deps_.size() <= node_id)
    deps_.resize(static_cast<size_t>(node_id) + 1);
  deps_[node_id] = parents;
}

void TraceWriter::set_values(uint32_t node_id, const std::vector<double>& values) {
  if (values_.size() <= node_id)
    values_.resize(static_cast<size_t>(node_id) + 1);
  values_[node_id] = values;
}

void TraceWriter::write() {
  if (written_)
    throw std::runtime_error("TraceWriter::write called more than once");
  written_ = true;

  std::sort(records_.begin(), records_.end(),
            [](const NodeRecord& a, const NodeRecord& b) { return a.node_id < b.node_id; });
  for (size_t i = 0; i < records_.size(); ++i) {
    if (records_[i].node_id != i) {
      throw std::runtime_error("trace records must cover node ids 0..N-1 contiguously");
    }
  }

  const uint32_t count = static_cast<uint32_t>(records_.size());
  if (header_.node_count == 0)
    header_.node_count = count;
  if (header_.node_count != count) {
    throw std::runtime_error("header node_count does not match appended records");
  }
  header_.record_count = count;
  header_.records_fnv = checksum_records(records_);

  if (names_.size() < count)
    names_.resize(count);
  if (deps_.size() < count)
    deps_.resize(count);
  if (values_.size() < count)
    values_.resize(count);

  std::vector<uint8_t> bytes;
  bytes.reserve(kTraceHeaderSize + records_.size() * kNodeRecordSize);

  serialize_header(bytes, header_);
  for (const NodeRecord& record : records_) {
    const std::vector<uint8_t> encoded = serialize_record(record);
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
  }

  uint32_t dep_count = 0;
  for (uint32_t id = 0; id < count; ++id) {
    const auto& parents = deps_[id];
    put_u32(bytes, static_cast<uint32_t>(parents.size()));
    for (uint32_t parent : parents) {
      put_u32(bytes, parent);
      ++dep_count;
    }
  }
  header_.dep_count = dep_count;
  // The header was already serialized; patch the dep_count field in place.
  std::vector<uint8_t> patched;
  patched.reserve(4);
  put_u32(patched, dep_count);
  std::memcpy(bytes.data() + 88, patched.data(), 4);

  for (uint32_t id = 0; id < count; ++id) {
    const auto& values = values_[id];
    put_u32(bytes, static_cast<uint32_t>(values.size()));
    for (double value : values) put_double(bytes, value);
  }

  // Name table is the last section, as required by the format contract.
  put_u32(bytes, count);
  for (uint32_t id = 0; id < count; ++id) {
    const std::string& name = names_[id];
    put_u32(bytes, id);
    put_u32(bytes, static_cast<uint32_t>(name.size()));
    bytes.insert(bytes.end(), name.begin(), name.end());
  }

  std::ofstream out(path_, std::ios::binary | std::ios::trunc);
  if (!out)
    throw std::runtime_error("cannot open trace file for writing: " + path_);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (!out)
    throw std::runtime_error("failed while writing trace file: " + path_);
}

Trace TraceReader::load(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open trace file: " + path);
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (!in.good() && !in.eof())
    throw std::runtime_error("failed while reading trace file: " + path);

  size_t pos = 0;
  Trace trace;
  trace.header = parse_header(data, &pos);

  if (std::memcmp(trace.header.magic, "DTTRACE1", 8) != 0) {
    throw std::runtime_error("bad trace magic (expected DTTRACE1)");
  }
  if (trace.header.version != kTraceVersion) {
    throw std::runtime_error("unsupported trace version " + std::to_string(trace.header.version));
  }
  validate_count(trace.header.record_count, "record");
  validate_count(trace.header.node_count, "node");
  if (trace.header.record_count != trace.header.node_count) {
    throw std::runtime_error("record_count and node_count differ in trace header");
  }

  const size_t record_bytes = static_cast<size_t>(trace.header.record_count) * kNodeRecordSize;
  if (pos + record_bytes > data.size())
    throw std::runtime_error("trace truncated in record block");

  trace.records.resize(trace.header.record_count);
  for (uint32_t i = 0; i < trace.header.record_count; ++i) {
    NodeRecord& record = trace.records[i];
    record.node_id = read_u32(data, &pos);
    record.thread_slot = read_u32(data, &pos);
    record.input_hash = read_u64(data, &pos);
    record.output_hash = read_u64(data, &pos);
    record.start_ns = read_u64(data, &pos);
    record.end_ns = read_u64(data, &pos);
    record.seq = read_u32(data, &pos);
    record.pad = read_u32(data, &pos);
    if (i > 0 && trace.records[i - 1].node_id >= record.node_id) {
      throw std::runtime_error("trace records are not strictly sorted by node_id");
    }
  }

  const uint64_t actual_fnv = checksum_records(trace.records);
  if (actual_fnv != trace.header.records_fnv) {
    throw std::runtime_error("trace record checksum mismatch (file corrupt or truncated)");
  }

  const uint32_t count = trace.header.node_count;
  trace.deps.assign(count, {});
  for (uint32_t id = 0; id < count; ++id) {
    const uint32_t parents = read_u32(data, &pos);
    validate_count(parents, "dependency");
    trace.deps[id].reserve(parents);
    for (uint32_t j = 0; j < parents; ++j) {
      const uint32_t parent = read_u32(data, &pos);
      if (parent >= count)
        throw std::runtime_error("dependency references out-of-range node id");
      trace.deps[id].push_back(parent);
    }
  }

  trace.values.assign(count, {});
  for (uint32_t id = 0; id < count; ++id) {
    const uint32_t value_count = read_u32(data, &pos);
    validate_count(value_count, "value");
    trace.values[id].resize(value_count);
    for (uint32_t j = 0; j < value_count; ++j) trace.values[id][j] = read_double(data, &pos);
  }

  const uint32_t name_count = read_u32(data, &pos);
  if (name_count != count)
    throw std::runtime_error("name table count does not match node count");
  trace.names.assign(count, {});
  for (uint32_t i = 0; i < name_count; ++i) {
    const uint32_t id = read_u32(data, &pos);
    const uint32_t length = read_u32(data, &pos);
    if (id >= count)
      throw std::runtime_error("name table references out-of-range node id");
    trace.names[id] = read_string(data, &pos, length);
  }

  if (pos != data.size())
    throw std::runtime_error("trailing bytes after trace name table");
  return trace;
}

bool TraceReader::load(const std::string& path, Trace* out, std::string* error) {
  try {
    *out = load(path);
    return true;
  } catch (const std::exception& exception) {
    if (error != nullptr)
      *error = exception.what();
    return false;
  }
}

}  // namespace dettrace
