"""Statistical anomaly detection over DetTrace runs.

The detectors are deliberately simple and explainable:

* output-hash entropy / distinct-hash count detects semantic divergence,
* latency median/MAD robust z-scores detect timing drift against a baseline,
* normalized thread-slot entropy detects unstable worker assignment.

All functions operate on the dictionaries returned by trace_reader.
"""

from __future__ import annotations

import csv
import json
import math
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple, Union

import numpy as np

try:  # SciPy is a hard requirement for the statistics layer, but keep a
    # graceful fallback so the reader/CLI remain usable in minimal installs.
    from scipy import stats as scipy_stats

    _HAVE_SCIPY = True
except Exception:  # pragma: no cover - exercised only without SciPy
    scipy_stats = None
    _HAVE_SCIPY = False

from .trace_reader import read_trace_directory


def _entropy(counts: Iterable[int]) -> float:
    values = np.asarray([c for c in counts if c > 0], dtype=float)
    total = values.sum()
    if total <= 0 or values.size <= 1:
        return 0.0
    probabilities = values / total
    return float(-np.sum(probabilities * np.log2(probabilities)))


def _median_mad(values: Sequence[float]) -> Tuple[float, float]:
    if not values:
        return 0.0, 0.0
    array = np.asarray(values, dtype=float)
    median = float(np.median(array))
    mad = float(np.median(np.abs(array - median)))
    return median, mad


def _latency_scale(median_ms: float, mad_ms: float) -> float:
    # A floor prevents a perfectly stable baseline from turning ordinary
    # scheduler jitter into a 20-sigma anomaly.
    return max(mad_ms, 0.10 * abs(median_ms), 0.05)


def _node_series(traces: Sequence[Dict[str, Any]]):
    series = {
        "hashes": defaultdict(list),
        "latencies_ms": defaultdict(list),
        "slots": defaultdict(list),
        "names": {},
    }
    for trace in traces:
        names = trace.get("names", [])
        for record in trace["records"]:
            node_id = int(record["node_id"])
            series["hashes"][node_id].append(int(record["output_hash"]))
            latency_ns = int(record.get("latency_ns", record["end_ns"] - record["start_ns"]))
            series["latencies_ms"][node_id].append(max(0.0, latency_ns / 1e6))
            series["slots"][node_id].append(int(record["thread_slot"]))
            if node_id < len(names):
                series["names"][node_id] = names[node_id]
    return series


def fit_baseline(traces: Sequence[Dict[str, Any]]) -> Dict[str, Any]:
    """Learn per-node expected hashes and latency median/MAD.

    ``traces`` should be a set of known-good deterministic runs. The returned
    dictionary is JSON-serializable and is what ``score`` consumes.
    """
    if not traces:
        raise ValueError("fit_baseline requires at least one trace")
    series = _node_series(traces)
    nodes: Dict[str, Any] = {}
    for node_id in sorted(series["hashes"]):
        hashes = series["hashes"][node_id]
        expected_hash = Counter(hashes).most_common(1)[0][0]
        latencies = series["latencies_ms"][node_id]
        median_ms, mad_ms = _median_mad(latencies)
        scale_ms = _latency_scale(median_ms, mad_ms)
        nodes[str(node_id)] = {
            "node_id": node_id,
            "name": series["names"].get(node_id, f"node_{node_id}"),
            "expected_hash": f"0x{expected_hash:016x}",
            "expected_hash_int": expected_hash,
            "latency_median_ms": median_ms,
            "latency_mad_ms": mad_ms,
            "latency_scale_ms": scale_ms,
            "latency_samples_ms": [float(value) for value in latencies],
            "thread_slot_counts": {str(k): int(v) for k, v in sorted(Counter(
                series["slots"][node_id]).items())},
        }
    graph_name = traces[0].get("header", {}).get("graph_name", "")
    return {
        "version": 1,
        "graph_name": graph_name,
        "trace_count": len(traces),
        "threshold": 3.5,
        "nodes": nodes,
    }


def save_baseline(baseline: Dict[str, Any], path: Union[str, Path]) -> None:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(baseline, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def load_baseline(path: Union[str, Path]) -> Dict[str, Any]:
    return json.loads(Path(path).read_text(encoding="utf-8"))


def _parse_expected_hash(value: Any) -> Optional[int]:
    if value is None:
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        return int(value, 16) if value.startswith("0x") else int(value)
    return int(value)


def score(
    traces: Sequence[Dict[str, Any]],
    baseline: Dict[str, Any],
    threshold: float = 3.5,
) -> List[Dict[str, Any]]:
    """Score traces against a baseline and return a ranked list of node rows."""
    if not traces:
        return []
    series = _node_series(traces)
    baseline_nodes = baseline.get("nodes", {})
    rows: List[Dict[str, Any]] = []

    all_nodes = sorted(set(series["hashes"]) | {int(key) for key in baseline_nodes})
    for node_id in all_nodes:
        hashes = series["hashes"].get(node_id, [])
        latencies = series["latencies_ms"].get(node_id, [])
        slots = series["slots"].get(node_id, [])
        node_key = str(node_id)
        base = baseline_nodes.get(node_key)
        name = series["names"].get(node_id, base.get("name") if base else f"node_{node_id}")

        hash_counts = Counter(hashes)
        distinct_hashes = len(hash_counts)
        hash_entropy = _entropy(hash_counts.values())

        slot_counts = Counter(slots)
        slot_entropy = _entropy(slot_counts.values())
        slot_denominator = math.log2(max(2, len(slot_counts))) if slot_counts else 1.0
        thread_entropy = slot_entropy / slot_denominator if slot_denominator > 0 else 0.0

        if latencies:
            median_obs, _ = _median_mad(latencies)
        else:
            median_obs = 0.0

        expected_hash: Optional[int] = None
        latency_z = 0.0
        p_value = 1.0
        if base is None:
            reasons = ["node missing from baseline"]
        else:
            expected_hash = _parse_expected_hash(base.get("expected_hash"))
            base_median = float(base.get("latency_median_ms", 0.0))
            base_mad = float(base.get("latency_mad_ms", 0.0))
            scale = float(base.get("latency_scale_ms", _latency_scale(base_median, base_mad)))
            if scale <= 0:
                scale = _latency_scale(base_median, base_mad)
            latency_z = 0.6745 * (median_obs - base_median) / scale

            base_samples = np.asarray(base.get("latency_samples_ms", []), dtype=float)
            if _HAVE_SCIPY and latencies and base_samples.size >= 2:
                try:
                    result = scipy_stats.mannwhitneyu(
                        np.asarray(latencies, dtype=float),
                        base_samples,
                        alternative="two-sided",
                    )
                    p_value = float(result.pvalue)
                except Exception:  # pragma: no cover - degenerate samples
                    p_value = 1.0

            reasons = []
            hash_differs = bool(hashes) and any(value != expected_hash for value in hashes)
            if hash_differs:
                reasons.append(
                    f"output hash differs from baseline "
                    f"({distinct_hashes} hash classes across {len(hashes)} runs)"
                )
            if abs(latency_z) > threshold:
                reasons.append(f"latency robust z={latency_z:.2f} exceeds {threshold:.2f}")
        hash_differs = bool(hashes) and expected_hash is not None and any(
            value != expected_hash for value in hashes
        )

        rows.append(
            {
                "node_id": node_id,
                "node": name,
                "distinct_hashes": distinct_hashes,
                "hash_entropy": hash_entropy,
                "latency_median_ms": median_obs,
                "latency_z": float(latency_z),
                "latency_pvalue": p_value,
                "thread_entropy": float(thread_entropy),
                "thread_slots": len(slot_counts),
                "baseline_hash": f"0x{expected_hash:016x}" if expected_hash is not None else "",
                "hash_differs": bool(hash_differs),
                "flagged": bool(reasons),
                "reason": "; ".join(reasons) if reasons else "clean",
            }
        )

    rows.sort(
        key=lambda row: (
            not row["flagged"],
            not row["hash_differs"],
            -row["distinct_hashes"],
            -abs(row["latency_z"]),
            -row["thread_entropy"],
            row["node_id"],
        )
    )
    for rank, row in enumerate(rows, start=1):
        row["rank"] = rank
    return rows


def write_csv(rows: Sequence[Dict[str, Any]], path: Union[str, Path]) -> None:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    columns = [
        "rank",
        "node_id",
        "node",
        "distinct_hashes",
        "hash_entropy",
        "latency_median_ms",
        "latency_z",
        "latency_pvalue",
        "thread_entropy",
        "thread_slots",
        "baseline_hash",
        "hash_differs",
        "flagged",
        "reason",
    ]
    with target.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=columns, extrasaction="ignore")
        writer.writeheader()
        for row in rows:
            writer.writerow(row)


def write_json(rows: Sequence[Dict[str, Any]], baseline: Dict[str, Any],
               path: Union[str, Path]) -> None:
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "baseline_trace_count": baseline.get("trace_count"),
        "threshold": baseline.get("threshold", 3.5),
        "flagged": sum(1 for row in rows if row["flagged"]),
        "nodes": list(rows),
    }
    target.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def plot_top(rows: Sequence[Dict[str, Any]], path: Union[str, Path], top_n: int = 10) -> bool:
    """Write a PNG of the top-N nodes. Returns False if matplotlib is absent."""
    try:
        import matplotlib

        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except Exception:  # pragma: no cover - optional dependency
        return False

    selected = list(rows[:top_n])
    if not selected:
        return False
    labels = [f"{row['node']}" for row in selected]
    positions = np.arange(len(selected))

    figure, (left, right) = plt.subplots(1, 2, figsize=(12, max(4.0, 0.38 * len(selected) + 2)))
    left.barh(positions, [row["distinct_hashes"] for row in selected],
              color=["#c0392b" if row["flagged"] else "#7f8c8d" for row in selected])
    left.set_yticks(positions)
    left.set_yticklabels(labels)
    left.invert_yaxis()
    left.set_xlabel("distinct output hashes")
    left.set_title("Hash variability (top nodes)")

    right.barh(positions, [row["latency_z"] for row in selected],
               color=["#c0392b" if row["flagged"] else "#7f8c8d" for row in selected])
    right.set_yticks(positions)
    right.set_yticklabels(labels)
    right.invert_yaxis()
    right.axvline(0.0, color="black", linewidth=0.8)
    right.set_xlabel("latency robust z-score")
    right.set_title("Latency deviation from baseline")
    figure.tight_layout()

    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(target, dpi=140)
    plt.close(figure)
    return True


def score_directory(
    traces_dir: Union[str, Path],
    baseline: Dict[str, Any],
    out_dir: Union[str, Path],
    threshold: Optional[float] = None,
    top_n: int = 10,
) -> List[Dict[str, Any]]:
    traces = read_trace_directory(traces_dir)
    effective_threshold = float(baseline.get("threshold", 3.5) if threshold is None else threshold)
    rows = score(traces, baseline, threshold=effective_threshold)
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    write_csv(rows, out / "anomalies.csv")
    write_json(rows, baseline, out / "anomalies.json")
    plot_top(rows, out / "anomalies_top10.png", top_n=top_n)
    return rows
