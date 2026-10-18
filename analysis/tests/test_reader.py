from __future__ import annotations

import re
import subprocess
from pathlib import Path

import pytest

from analysis.trace_reader import TraceFormatError, parse_trace_bytes, read_trace

ROOT = Path(__file__).resolve().parents[2]
DETTRACE_RUN = ROOT / "build" / "dettrace_run"


def _make_trace(tmp_path: Path) -> Path:
    if not DETTRACE_RUN.exists():
        pytest.skip("build/dettrace_run is not available")
    out_dir = tmp_path / "traces"
    result = subprocess.run(
        [
            str(DETTRACE_RUN),
            "--graph",
            "wide_fanout",
            "--mode",
            "det",
            "--threads",
            "2",
            "--runs",
            "1",
            "--seed",
            "123",
            "--out-dir",
            str(out_dir),
        ],
        check=True,
        capture_output=True,
        text=True,
    )
    match = re.search(r"final_hash=([0-9a-f]{16})", result.stdout)
    assert match, result.stdout
    traces = sorted(out_dir.glob("*.dtt"))
    assert len(traces) == 1
    return traces[0]


def test_reader_matches_cpp_writer(tmp_path: Path) -> None:
    path = _make_trace(tmp_path)
    trace = read_trace(path)
    header = trace["header"]

    assert header["magic"] == "DTTRACE1"
    assert header["version"] == 1
    assert header["graph_name"] == "wide_fanout"
    assert header["node_count"] == 40
    assert header["record_count"] == 40
    assert header["mode"] == 0
    assert header["seed"] == 123
    assert header["records_fnv"] != 0
    assert header["final_hash_hex"].startswith("0x")

    assert len(trace["records"]) == 40
    assert [record["node_id"] for record in trace["records"]] == list(range(40))
    assert trace["names"][0] == "src_0"
    assert len(trace["deps"]) == 40
    assert trace["deps"][0] == []
    assert len(trace["values"]) == 40
    assert all(len(values) > 0 for values in trace["values"].values())
    assert len(trace["values"][0]) == 2048

    final_hash = int(header["final_hash_hex"], 16)
    assert final_hash == header["final_output_hash"]


def test_reader_verifies_checksum(tmp_path: Path) -> None:
    path = _make_trace(tmp_path)
    data = bytearray(path.read_bytes())
    data[128 + 10] ^= 0x5A
    with pytest.raises(TraceFormatError, match="checksum"):
        parse_trace_bytes(bytes(data), "corrupt")


def test_reader_rejects_truncation_and_bad_magic(tmp_path: Path) -> None:
    path = _make_trace(tmp_path)
    data = path.read_bytes()
    with pytest.raises(TraceFormatError, match="truncated"):
        parse_trace_bytes(data[:-16], "truncated")
    bad = bytearray(data)
    bad[0] = ord("X")
    with pytest.raises(TraceFormatError, match="magic"):
        parse_trace_bytes(bytes(bad), "bad-magic")
