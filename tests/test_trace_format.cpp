#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "dettrace/hash.hpp"
#include "dettrace/trace.hpp"

namespace {

using dettrace::NodeRecord;
using dettrace::Trace;
using dettrace::TraceHeader;
using dettrace::TraceReader;
using dettrace::TraceWriter;

std::string temp_path(const std::string& stem) {
  static int counter = 0;
  const std::filesystem::path dir = std::filesystem::temp_directory_path();
  return (dir / ("dettrace_" + stem + "_" + std::to_string(++counter) + ".dtt")).string();
}

TraceHeader make_header() {
  TraceHeader header;
  header.node_count = 5;
  header.record_count = 5;
  header.run_id = 7;
  header.seed = 123456789;
  header.mode = 0;
  header.final_output_hash = 0xdeadbeefcafef00dULL;
  header.wall_ns = 424242;
  std::strncpy(header.graph_name, "tiny", sizeof(header.graph_name) - 1);
  return header;
}

std::string write_fixture(const std::string& path, bool reverse = false) {
  TraceWriter writer(path);
  TraceHeader header = make_header();
  writer.set_header(header);
  const std::vector<uint32_t> ids =
      reverse ? std::vector<uint32_t>{4, 3, 2, 1, 0} : std::vector<uint32_t>{0, 1, 2, 3, 4};
  for (uint32_t id : ids) {
    NodeRecord record;
    record.node_id = id;
    record.thread_slot = id % 3;
    record.input_hash = 0x1000 + id;
    record.output_hash = 0x2000 + id * 17;
    record.start_ns = 100 + id * 10;
    record.end_ns = 150 + id * 10;
    record.seq = id;
    writer.append(record);
    writer.set_name(id, "stage_" + std::to_string(id));
    writer.set_values(id, {static_cast<double>(id), static_cast<double>(id) * 0.5, -0.0});
  }
  writer.set_deps(0, {});
  writer.set_deps(1, {0});
  writer.set_deps(2, {0});
  writer.set_deps(3, {1, 2});
  writer.set_deps(4, {3});
  writer.write();
  return path;
}

std::vector<uint8_t> read_all(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

void write_all(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

TEST(HashTest, FnvKnownVector) {
  const char* text = "hello";
  EXPECT_EQ(dettrace::fnv1a64(text, 5), 0xa430d84680aabd0bULL);
}

TEST(HashTest, DoublesAreOrderSensitive) {
  std::vector<double> a{1.0, 2.0, 3.0, 4.0};
  std::vector<double> b{4.0, 3.0, 2.0, 1.0};
  EXPECT_NE(dettrace::hash_doubles(a), dettrace::hash_doubles(b));
  EXPECT_EQ(dettrace::hash_doubles(a), dettrace::hash_doubles(a));
}

TEST(TraceFormatTest, RoundTripsFiveRecordsByteIdentically) {
  const std::string path = write_fixture(temp_path("roundtrip"));
  const Trace trace = TraceReader::load(path);
  ASSERT_EQ(trace.records.size(), 5u);
  ASSERT_EQ(trace.names.size(), 5u);
  EXPECT_EQ(trace.header.magic[0], 'D');
  EXPECT_EQ(trace.header.version, dettrace::kTraceVersion);
  EXPECT_EQ(trace.header.run_id, 7u);
  EXPECT_EQ(trace.header.seed, 123456789u);
  EXPECT_EQ(trace.header.mode, 0u);
  EXPECT_EQ(trace.header.final_output_hash, 0xdeadbeefcafef00dULL);
  EXPECT_STREQ(trace.header.graph_name, "tiny");
  EXPECT_EQ(trace.header.records_fnv, dettrace::checksum_records(trace.records));
  EXPECT_EQ(trace.header.dep_count, 5u);

  for (uint32_t id = 0; id < 5; ++id) {
    const NodeRecord* record = trace.find(id);
    ASSERT_NE(record, nullptr);
    EXPECT_EQ(record->node_id, id);
    EXPECT_EQ(record->thread_slot, id % 3);
    EXPECT_EQ(record->input_hash, 0x1000 + id);
    EXPECT_EQ(record->output_hash, 0x2000 + id * 17);
    EXPECT_EQ(record->start_ns, 100 + id * 10);
    EXPECT_EQ(record->end_ns, 150 + id * 10);
    EXPECT_EQ(record->seq, id);
    EXPECT_EQ(trace.name_of(id), "stage_" + std::to_string(id));
  }
  ASSERT_EQ(trace.values.size(), 5u);
  EXPECT_EQ(trace.values[3].size(), 3u);
  EXPECT_EQ(std::memcmp(trace.values[3].data(), std::vector<double>{3.0, 1.5, -0.0}.data(), 24), 0);
  ASSERT_EQ(trace.deps[3].size(), 2u);
  EXPECT_EQ(trace.deps[3][0], 1u);
  EXPECT_EQ(trace.deps[3][1], 2u);
}

TEST(TraceFormatTest, RecordsAreSortedOnWrite) {
  const std::string path = write_fixture(temp_path("sorted"), true);
  const Trace trace = TraceReader::load(path);
  for (uint32_t id = 0; id < 5; ++id) {
    EXPECT_EQ(trace.records[id].node_id, id);
  }
}

TEST(TraceFormatTest, RejectsChecksumMismatch) {
  const std::string path = write_fixture(temp_path("checksum"));
  std::vector<uint8_t> bytes = read_all(path);
  ASSERT_GT(bytes.size(), 140u);
  bytes[130] ^= 0x5a;  // inside the first 48-byte record
  const std::string corrupted = temp_path("corrupt");
  write_all(corrupted, bytes);
  EXPECT_THROW((void)TraceReader::load(corrupted), std::runtime_error);
}

TEST(TraceFormatTest, RejectsTruncatedFile) {
  const std::string path = write_fixture(temp_path("truncated"));
  std::vector<uint8_t> bytes = read_all(path);
  bytes.resize(bytes.size() - 12);
  const std::string truncated = temp_path("trunc");
  write_all(truncated, bytes);
  EXPECT_THROW((void)TraceReader::load(truncated), std::runtime_error);
}

TEST(TraceFormatTest, RejectsBadMagic) {
  const std::string path = write_fixture(temp_path("magic"));
  std::vector<uint8_t> bytes = read_all(path);
  bytes[0] = 'X';
  const std::string bad = temp_path("badmagic");
  write_all(bad, bytes);
  EXPECT_THROW((void)TraceReader::load(bad), std::runtime_error);
}

TEST(TraceFormatTest, NonThrowingLoadReportsError) {
  Trace trace;
  std::string error;
  EXPECT_FALSE(TraceReader::load("/nonexistent/path/for/dettrace.dtt", &trace, &error));
  EXPECT_FALSE(error.empty());
}
