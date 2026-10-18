from __future__ import annotations

import csv
from pathlib import Path
from typing import Dict, List, Sequence

import pytest

from analysis.anomaly import (
    fit_baseline,
    load_baseline,
    plot_top,
    save_baseline,
    score,
    write_csv,
)


def _trace(
    run_id: int,
    hashes: Sequence[int] = (0xAAAA, 0xBBBB, 0xCCCC),
    latencies_ns: Sequence[int] = (1_000_000, 1_000_000, 1_000_000),
    slots: Sequence[int] = (0, 1, 0),
) -> Dict:
    records = []
    for node_id, (output_hash, latency, slot) in enumerate(zip(hashes, latencies_ns, slots)):
        records.append(
            {
                "node_id": node_id,
                "thread_slot": slot,
                "input_hash": 0,
                "output_hash": output_hash,
                "start_ns": 10,
                "end_ns": 10 + latency,
                "seq": node_id,
                "pad": 0,
                "flags": 0,
                "shared_state": False,
                "latency_ns": latency,
            }
        )
    return {
        "header": {"graph_name": "synthetic", "run_id": run_id},
        "records": records,
        "names": ["source", "reducer", "out"],
        "deps": {},
        "values": {},
    }


def _clean_runs(count: int = 8) -> List[Dict]:
    runs = []
    for run in range(count):
        offset = (run % 3) * 1000
        runs.append(
            _trace(
                run,
                latencies_ns=(1_000_000 + offset, 1_100_000 + offset, 900_000 + offset),
                slots=(run % 2, run % 2, run % 2),
            )
        )
    return runs


def test_baseline_and_clean_scores_have_no_flags(tmp_path: Path) -> None:
    baseline = fit_baseline(_clean_runs(8))
    rows = score(_clean_runs(4), baseline)
    assert len(rows) == 3
    assert all(not row["flagged"] for row in rows)
    assert all(row["reason"] == "clean" for row in rows)

    path = tmp_path / "baseline.json"
    save_baseline(baseline, path)
    loaded = load_baseline(path)
    assert loaded["trace_count"] == 8
    assert loaded["nodes"]["1"]["expected_hash"] == "0x000000000000bbbb"


def test_planted_hash_anomaly_is_flagged_and_ranked_first() -> None:
    baseline = fit_baseline(_clean_runs(8))
    anomalous = [
        _trace(100, hashes=(0xAAAA, 0xDEAD, 0xCCCC)),
        _trace(101, hashes=(0xAAAA, 0xDEAD, 0xCCCC)),
    ]
    rows = score(anomalous, baseline)
    flagged = [row for row in rows if row["flagged"]]
    assert len(flagged) == 1
    assert flagged[0]["node"] == "reducer"
    assert flagged[0]["node_id"] == 1
    assert rows[0]["node"] == "reducer"
    assert "output hash differs" in flagged[0]["reason"]


def test_planted_latency_anomaly_is_flagged() -> None:
    baseline = fit_baseline(_clean_runs(8))
    anomalous = [
        _trace(200, latencies_ns=(1_000_000, 1_000_000, 8_000_000)),
        _trace(201, latencies_ns=(1_000_000, 1_000_000, 8_000_000)),
    ]
    rows = score(anomalous, baseline)
    flagged = [row for row in rows if row["flagged"]]
    assert len(flagged) == 1
    assert flagged[0]["node"] == "out"
    assert abs(flagged[0]["latency_z"]) > 3.5
    assert "latency robust z" in flagged[0]["reason"]


def test_thread_entropy_and_csv_output(tmp_path: Path) -> None:
    baseline = fit_baseline(_clean_runs(8))
    unstable = [
        _trace(300, slots=(0, 0, 0)),
        _trace(301, slots=(1, 1, 1)),
        _trace(302, slots=(0, 1, 0)),
    ]
    rows = score(unstable, baseline)
    reducer = next(row for row in rows if row["node"] == "reducer")
    assert reducer["thread_slots"] == 2
    assert reducer["thread_entropy"] > 0.5

    output = tmp_path / "anomalies.csv"
    write_csv(rows, output)
    with output.open(newline="", encoding="utf-8") as handle:
        header = next(csv.reader(handle))
    assert header[:6] == [
        "rank",
        "node_id",
        "node",
        "distinct_hashes",
        "hash_entropy",
        "latency_median_ms",
    ]


def test_plot_is_optional_but_writes_when_available(tmp_path: Path) -> None:
    baseline = fit_baseline(_clean_runs(8))
    rows = score([_trace(400, hashes=(0xAAAA, 0xDEAD, 0xCCCC))], baseline)
    output = tmp_path / "top10.png"
    wrote = plot_top(rows, output)
    if wrote:
        assert output.exists() and output.stat().st_size > 0
    else:  # pragma: no cover - only without matplotlib
        pytest.skip("matplotlib is not installed")
