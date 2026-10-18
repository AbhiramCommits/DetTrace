# DetTrace binary trace format (version 1)

Every run of a graph writes exactly one `.dtt` file. All integers are unsigned
little-endian. All floating point values are IEEE-754 binary64, stored as their
8-byte little-endian bit pattern. There is no compression and no external
schema/IDL: this document is the complete specification, and
`analysis/trace_reader.py` implements a mirror parser with `struct`.

## File layout

| Section | Size | Notes |
|---|---|---|
| Header | 128 bytes | fixed |
| Node records | `record_count * 48` bytes | sorted by ascending `node_id` |
| Dependency table | variable | one entry per node, in `node_id` order |
| Value section | variable | one entry per node, in `node_id` order |
| Name table | variable | **last section in the file** |

`record_count` must equal `node_count`, and node ids must be contiguous
`0 .. node_count-1`. Readers must reject files that violate either rule.

## Header (128 bytes)

| Offset | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `char[8]` | `magic` | ASCII `DTTRACE1` (no NUL terminator) |
| 8 | `uint32` | `version` | currently `1` |
| 12 | `uint32` | `node_count` | number of graph nodes / records |
| 16 | `uint64` | `run_id` | run index, unique within an output directory |
| 24 | `uint64` | `seed` | run seed supplied on the command line |
| 32 | `uint32` | `mode` | `0` = deterministic, `1` = nondeterministic |
| 36 | `uint32` | `record_count` | number of 48-byte node records |
| 40 | `uint64` | `records_fnv` | FNV-1a 64 of the serialized record block |
| 48 | `uint64` | `final_output_hash` | hash of terminal node outputs in canonical order |
| 56 | `char[32]` | `graph_name` | NUL-padded graph name (`wide_fanout`, `deep_chain`, ...) |
| 88 | `uint32` | `dep_count` | total number of dependency edges in the file |
| 92 | `uint32` | `reserved32` | zero |
| 96 | `uint64` | `wall_ns` | measured wall-clock duration of the run |
| 104 | `uint64[3]` | `reserved64` | zero |

The checksum covers **only the serialized record block** (section 2), not the
header, dependencies, values, or names. This makes the record block cheap to
verify independently and lets the Python reader reproduce the C++ checksum
exactly.

## Node record (48 bytes each)

| Offset within record | Type | Field | Meaning |
|---:|---|---|---|
| 0 | `uint32` | `node_id` | graph node id, ascending in the file |
| 4 | `uint32` | `thread_slot` | worker index (0-based) that executed the node |
| 8 | `uint64` | `input_hash` | FNV-1a of upstream output hashes in canonical parent order |
| 16 | `uint64` | `output_hash` | FNV-1a of the node's output values and blob |
| 24 | `uint64` | `start_ns` | start timestamp, nanoseconds since run start |
| 32 | `uint64` | `end_ns` | end timestamp, nanoseconds since run start |
| 40 | `uint32` | `seq` | completion order; deterministic mode uses canonical topo order |
| 44 | `uint32` | `pad` | flags: bit 0 = node declared shared-state, other bits zero |

`input_hash` for a source node is a hash of the node name and the run seed, so
two runs with the same seed have identical source input hashes. The record
checksum is computed over the records **after** sorting by `node_id`, i.e. over
the bytes that are actually written.

## Dependency table

For each node id in ascending order:

```
uint32 parent_count
uint32 parent_id[parent_count]
```

Parents are listed in ascending id order. `dep_count` in the header is the sum
of all `parent_count` values.

## Value section

The classifier needs raw outputs (not just hashes) to distinguish a low-mantissa
reordering difference from a wild race. For each node id in ascending order:

```
uint32 value_count
double value[value_count]     // raw little-endian IEEE-754 bits
```

`value_count` is the length of the node's `NodeOutput::values` vector. Binary
blobs are covered by `output_hash` but are not stored separately.

## Name table (last section)

```
uint32 name_count                       // must equal node_count
repeat name_count times:
    uint32 node_id                      // 0 .. node_count-1
    uint32 byte_length
    char   utf8[byte_length]            // not NUL terminated
```

## Checksum algorithm

FNV-1a 64-bit with offset basis `14695981039346656037` and prime
`1099511628211`, applied byte-by-byte to the concatenation of the serialized
record block:

```text
h = 14695981039346656037
for byte b in record_bytes:
    h ^= b
    h *= 1099511628211
```

The Python reader raises `TraceFormatError` when `records_fnv` does not match.

## Determinism contract

- Records are always sorted by `node_id`, so byte comparison of the record
  block is meaningful.
- `seq` is the only field whose meaning changes with mode: canonical topo order
  in deterministic mode, actual completion order in nondeterministic mode.
- Timestamps and `thread_slot` are diagnostic metadata and are not part of any
  output hash.
