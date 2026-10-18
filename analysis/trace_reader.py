"""Pure-stdlib reader for DetTrace binary traces.

The byte layout is specified in docs/trace_format.md. Only ``struct`` is used
for parsing, so this module has no runtime dependencies beyond Python itself.
"""

from __future__ import annotations

import os
import struct
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Union

MAGIC = b"DTTRACE1"
VERSION = 1
HEADER_SIZE = 128
RECORD_SIZE = 48

_HEADER = struct.Struct("<8sIIQQIIQQ32sIIQ3Q")
_RECORD = struct.Struct("<IIQQQQII")


class TraceFormatError(ValueError):
    """Raised for corrupt, truncated, or unsupported trace files."""


def fnv1a64(data: bytes) -> int:
    """FNV-1a 64-bit, matching src/hash.cpp."""
    value = 14695981039346656037
    for byte in data:
        value ^= byte
        value = (value * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return value


def _read_exact(data: bytes, offset: int, length: int, what: str) -> bytes:
    end = offset + length
    if end > len(data):
        raise TraceFormatError(f"trace truncated while reading {what}: need {length} bytes at {offset}")
    return data[offset:end]


def parse_trace_bytes(data: bytes, path: str = "<memory>") -> Dict[str, Any]:
    if len(data) < HEADER_SIZE:
        raise TraceFormatError(f"{path}: file shorter than {HEADER_SIZE}-byte header")

    (
        magic,
        version,
        node_count,
        run_id,
        seed,
        mode,
        record_count,
        records_fnv,
        final_output_hash,
        graph_name_raw,
        dep_count,
        reserved32,
        wall_ns,
        _reserved64_a,
        _reserved64_b,
        _reserved64_c,
    ) = _HEADER.unpack_from(data, 0)

    if magic != MAGIC:
        raise TraceFormatError(f"{path}: bad magic {magic!r} (expected {MAGIC!r})")
    if version != VERSION:
        raise TraceFormatError(f"{path}: unsupported trace version {version}")
    if record_count != node_count:
        raise TraceFormatError(
            f"{path}: record_count ({record_count}) != node_count ({node_count})"
        )
    if node_count > (1 << 28) or record_count > (1 << 28):
        raise TraceFormatError(f"{path}: unreasonable node/record count")

    graph_name = graph_name_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    header = {
        "magic": magic.decode("ascii"),
        "version": version,
        "node_count": node_count,
        "run_id": run_id,
        "seed": seed,
        "mode": mode,
        "mode_name": "det" if mode == 0 else "nondet",
        "record_count": record_count,
        "records_fnv": records_fnv,
        "final_output_hash": final_output_hash,
        "final_hash_hex": f"0x{final_output_hash:016x}",
        "graph_name": graph_name,
        "dep_count": dep_count,
        "reserved32": reserved32,
        "wall_ns": wall_ns,
    }

    offset = HEADER_SIZE
    block_length = record_count * RECORD_SIZE
    record_block = _read_exact(data, offset, block_length, "record block")
    offset += block_length

    actual_fnv = fnv1a64(record_block)
    if actual_fnv != records_fnv:
        raise TraceFormatError(
            f"{path}: record checksum mismatch (header 0x{records_fnv:016x}, "
            f"actual 0x{actual_fnv:016x})"
        )

    records: List[Dict[str, int]] = []
    previous_id: Optional[int] = None
    for index in range(record_count):
        (
            node_id,
            thread_slot,
            input_hash,
            output_hash,
            start_ns,
            end_ns,
            seq,
            pad,
        ) = _RECORD.unpack_from(record_block, index * RECORD_SIZE)
        if previous_id is not None and node_id <= previous_id:
            raise TraceFormatError(f"{path}: records are not strictly sorted by node_id")
        previous_id = node_id
        records.append(
            {
                "node_id": node_id,
                "thread_slot": thread_slot,
                "input_hash": input_hash,
                "output_hash": output_hash,
                "start_ns": start_ns,
                "end_ns": end_ns,
                "seq": seq,
                "pad": pad,
                "flags": pad,
                "shared_state": bool(pad & 1),
                "latency_ns": end_ns - start_ns if end_ns >= start_ns else 0,
            }
        )
    records_by_id = {record["node_id"]: record for record in records}

    deps: Dict[int, List[int]] = {}
    for node_id in range(node_count):
        raw = _read_exact(data, offset, 4, "dependency count")
        (parent_count,) = struct.unpack_from("<I", raw, 0)
        offset += 4
        if parent_count > (1 << 28):
            raise TraceFormatError(f"{path}: unreasonable dependency count")
        parent_bytes = _read_exact(data, offset, parent_count * 4, "dependency list")
        offset += parent_count * 4
        if parent_count:
            parents = list(struct.unpack_from(f"<{parent_count}I", parent_bytes, 0))
        else:
            parents = []
        for parent in parents:
            if parent >= node_count:
                raise TraceFormatError(f"{path}: dependency references node {parent}")
        deps[node_id] = parents

    values: Dict[int, List[float]] = {}
    for node_id in range(node_count):
        raw = _read_exact(data, offset, 4, "value count")
        (value_count,) = struct.unpack_from("<I", raw, 0)
        offset += 4
        if value_count > (1 << 28):
            raise TraceFormatError(f"{path}: unreasonable value count")
        value_bytes = _read_exact(data, offset, value_count * 8, "value block")
        offset += value_count * 8
        if value_count:
            values[node_id] = list(struct.unpack_from(f"<{value_count}d", value_bytes, 0))
        else:
            values[node_id] = []

    raw = _read_exact(data, offset, 4, "name table count")
    (name_count,) = struct.unpack_from("<I", raw, 0)
    offset += 4
    if name_count != node_count:
        raise TraceFormatError(
            f"{path}: name table count {name_count} does not match node_count {node_count}"
        )
    names: List[str] = [""] * node_count
    for _ in range(name_count):
        raw = _read_exact(data, offset, 8, "name entry header")
        node_id, length = struct.unpack_from("<II", raw, 0)
        offset += 8
        if node_id >= node_count:
            raise TraceFormatError(f"{path}: name table references node {node_id}")
        raw_name = _read_exact(data, offset, length, "name bytes")
        offset += length
        names[node_id] = raw_name.decode("utf-8", errors="replace")

    if offset != len(data):
        raise TraceFormatError(f"{path}: {len(data) - offset} trailing bytes after name table")

    return {
        "path": path,
        "header": header,
        "records": records,
        "records_by_id": records_by_id,
        "names": names,
        "deps": deps,
        "values": values,
    }


def read_trace(path: Union[str, os.PathLike]) -> Dict[str, Any]:
    trace_path = Path(path)
    try:
        data = trace_path.read_bytes()
    except OSError as error:
        raise TraceFormatError(f"cannot read trace {trace_path}: {error}") from error
    return parse_trace_bytes(data, str(trace_path))


def list_trace_files(directory: Union[str, os.PathLike]) -> List[Path]:
    root = Path(directory)
    if not root.exists():
        raise FileNotFoundError(f"trace directory does not exist: {root}")
    if root.is_file():
        return [root]
    return sorted(root.glob("*.dtt"))


def read_traces(paths: Iterable[Union[str, os.PathLike]]) -> List[Dict[str, Any]]:
    return [read_trace(path) for path in paths]


def read_trace_directory(directory: Union[str, os.PathLike]) -> List[Dict[str, Any]]:
    paths = list_trace_files(directory)
    if not paths:
        raise FileNotFoundError(f"no .dtt files found in {directory}")
    return read_traces(paths)


def output_hashes(trace: Dict[str, Any]) -> Dict[int, int]:
    return {record["node_id"]: record["output_hash"] for record in trace["records"]}


def node_names(trace: Dict[str, Any]) -> Dict[int, str]:
    return {node_id: name for node_id, name in enumerate(trace["names"])}
