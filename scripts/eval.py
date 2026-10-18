#!/usr/bin/env python3
"""Fault-injection experiment matrix for DetTrace.

Runs clean controls and injected cases, localizes each case with
``dettrace_diff``, scores the same traces with the Python statistical layer,
and writes measured detector metrics to results/eval.json and results/eval.md.
"""

from __future__ import annotations

import json
import os
import shutil
import statistics
import subprocess
import sys
import time
from collections import Counter, defaultdict
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("DETTRACE_BUILD", ROOT / "build"))
RUN = BUILD / "dettrace_run"
DIFF = BUILD / "dettrace_diff"
TRACE_ROOT = ROOT / "traces" / "eval"
RESULTS = ROOT / "results"

sys.path.insert(0, str(ROOT))
from analysis.anomaly import fit_baseline, score  # noqa: E402
from analysis.trace_reader import read_trace_directory  # noqa: E402

K_REPETITIONS = 20
THREADS = 4
CAUSE_LABELS = [
    "ThreadInterleaving",
    "UnorderedFloatReduction",
    "UninitializedRead",
    "InputNondeterminism",
]
KIND_TO_CAUSE = {
    "race": "ThreadInterleaving",
    "float_reorder": "UnorderedFloatReduction",
    "uninit": "UninitializedRead",
    "input_nondet": "InputNondeterminism",
}

# Ground-truth injection nodes. Nodes were chosen so that each fault is
# observable in the terminal output and so float reordering hits 3-input
# reductions where addition is not commutative.
INJECTION_CASES: Dict[str, Dict[str, List[str]]] = {
    "wide_fanout": {
        "race": ["l4_0", "l4_1", "l5_sum_0", "l5_sum_2"],
        "float_reorder": ["l3_sum_0", "l3_sum_1", "l3_sum_2", "l3_sum_3"],
        "uninit": ["out_0", "out_1"],
        "input_nondet": ["src_0", "src_1", "src_2", "src_3"],
    },
    "deep_chain": {
        "race": ["cross_0", "cross_1", "cross_2", "out_final"],
        "float_reorder": ["cross_0", "cross_1", "cross_2"],
        "uninit": ["out_final"],
        "input_nondet": ["a_src", "b_src"],
    },
}

JITTER_CASES = {
    "wide_fanout": ["l1_0", "l5_sum_0"],
    "deep_chain": ["a_0", "cross_0"],
}


def _run(cmd: Sequence[str]) -> subprocess.CompletedProcess:
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(cmd)}\n{result.stderr}")
    return result


def run_traces(case_id: str, graph: str, seed: int, injection: Optional[str]) -> List[Path]:
    out_dir = TRACE_ROOT / case_id
    if out_dir.exists():
        shutil.rmtree(out_dir)
    cmd = [
        str(RUN),
        "--graph",
        graph,
        "--mode",
        "det",
        "--threads",
        str(THREADS),
        "--runs",
        str(K_REPETITIONS),
        "--seed",
        str(seed),
        "--out-dir",
        str(out_dir),
    ]
    if injection:
        cmd.extend(["--inject", injection])
    _run(cmd)
    paths = sorted(out_dir.glob("*.dtt"))
    if len(paths) != K_REPETITIONS:
        raise RuntimeError(f"{case_id}: expected {K_REPETITIONS} traces, found {len(paths)}")
    return paths


def run_diff(case_id: str, paths: Sequence[Path]) -> Dict[str, Any]:
    report_path = TRACE_ROOT / case_id / "report.json"
    _run([str(DIFF), *[str(path) for path in paths], "--json", str(report_path), "--quiet"])
    return json.loads(report_path.read_text(encoding="utf-8"))


def runs_needed(traces: Sequence[Dict[str, Any]]) -> Optional[int]:
    if len(traces) < 2:
        return None
    first = traces[0]["header"]["final_output_hash"]
    for index, trace in enumerate(traces[1:], start=2):
        if trace["header"]["final_output_hash"] != first:
            return index
    return None


def mean(values: Iterable[float]) -> Optional[float]:
    collected = [value for value in values if value is not None]
    return float(statistics.fmean(collected)) if collected else None


def graph_stats(traces: Sequence[Dict[str, Any]]) -> Dict[str, Any]:
    if not traces:
        return {}
    edge_count = sum(len(parents) for parents in traces[0]["deps"].values())
    wall_ms = [trace["header"]["wall_ns"] / 1e6 for trace in traces]
    sizes = [Path(trace["path"]).stat().st_size for trace in traces]
    return {
        "node_count": traces[0]["header"]["node_count"],
        "edge_count": edge_count,
        "mean_wall_ms": mean(wall_ms),
        "min_wall_ms": min(wall_ms),
        "max_wall_ms": max(wall_ms),
        "mean_trace_bytes": mean(sizes),
        "max_trace_bytes": max(sizes),
    }


def main() -> int:
    if any(arg in ("-h", "--help") for arg in sys.argv[1:]):
        print(
            "Usage: scripts/eval.py [-h]\n\n"
            "Runs the clean/injected experiment matrix and writes\n"
            "results/eval.json and results/eval.md. Build the project first.\n\n"
            "Environment:\n"
            "  DETTRACE_BUILD  build directory containing dettrace_run/dettrace_diff"
        )
        return 0
    if not RUN.exists() or not DIFF.exists():
        raise SystemExit(f"build tools not found under {BUILD}; build the project first")
    TRACE_ROOT.mkdir(parents=True, exist_ok=True)
    RESULTS.mkdir(parents=True, exist_ok=True)

    started = time.time()
    graphs = ["wide_fanout", "deep_chain"]
    baselines: Dict[str, Dict[str, Any]] = {}
    stats_traces: Dict[str, List[Dict[str, Any]]] = defaultdict(list)
    clean_cases: List[Dict[str, Any]] = []
    benign_cases: List[Dict[str, Any]] = []
    injection_rows: List[Dict[str, Any]] = []

    # Clean controls: 10 independent repetitions per graph with the same seed.
    # The seed must stay fixed: changing it legitimately changes source data,
    # which is not a detector false positive.
    for graph in graphs:
        for index in range(10):
            seed = 100
            case_id = f"clean_{graph}_rep{index}"
            paths = run_traces(case_id, graph, seed, None)
            traces = read_trace_directory(TRACE_ROOT / case_id)
            if index == 0:
                baselines[graph] = fit_baseline(traces)
                stats_traces[graph] = traces
            report = run_diff(case_id, paths)
            rows = score(traces, baselines[graph])
            flagged = [row["node"] for row in rows if row["flagged"]]
            clean_cases.append(
                {
                    "case_id": case_id,
                    "graph": graph,
                    "seed": seed,
                    "divergent": bool(report["divergent"]),
                    "detected_root": report.get("root_node_name"),
                    "detected_cause": report.get("cause"),
                    "python_flagged": len(flagged),
                    "python_flagged_nodes": flagged[:10],
                }
            )
            print(
                f"[clean] {case_id}: divergent={report['divergent']} "
                f"python_flags={len(flagged)}",
                flush=True,
            )

    # ThreadSlotJitter controls: interleaving changes, output must not.
    for graph in graphs:
        for node in JITTER_CASES[graph]:
            case_id = f"jitter_{graph}_{node}"
            paths = run_traces(case_id, graph, 100, f"{node}=jitter:1.0")
            traces = read_trace_directory(TRACE_ROOT / case_id)
            report = run_diff(case_id, paths)
            rows = score(traces, baselines[graph])
            flagged = [row["node"] for row in rows if row["flagged"]]
            benign_cases.append(
                {
                    "case_id": case_id,
                    "graph": graph,
                    "node": node,
                    "divergent": bool(report["divergent"]),
                    "detected_root": report.get("root_node_name"),
                    "python_flagged": len(flagged),
                    "python_flagged_nodes": flagged[:10],
                }
            )
            print(
                f"[jitter] {case_id}: divergent={report['divergent']} "
                f"python_flags={len(flagged)}",
                flush=True,
            )

    # Injected cases.
    for graph in graphs:
        for kind, nodes in INJECTION_CASES[graph].items():
            for node in nodes:
                case_id = f"inject_{graph}_{kind}_{node}"
                paths = run_traces(case_id, graph, 100, f"{node}={kind}:1.0")
                traces = read_trace_directory(TRACE_ROOT / case_id)
                report = run_diff(case_id, paths)
                rows = score(traces, baselines[graph])
                flagged = [row["node"] for row in rows if row["flagged"] and not row["reason"].startswith("latency")]
                detected_root = report.get("root_node_name")
                detected_cause = report.get("cause")
                expected_cause = KIND_TO_CAUSE[kind]
                row = {
                    "case_id": case_id,
                    "graph": graph,
                    "kind": kind,
                    "node": node,
                    "expected_root": node,
                    "expected_cause": expected_cause,
                    "divergent": bool(report["divergent"]),
                    "detected_root": detected_root,
                    "detected_cause": detected_cause,
                    "root_correct": bool(detected_root == node),
                    "cause_correct": bool(detected_cause == expected_cause),
                    "python_root_flagged": bool(node in flagged),
                    "python_top1": rows[0]["node"] if rows else None,
                    "python_flagged_count": len(flagged),
                    "runs_needed": runs_needed(traces),
                    "trace_count": len(traces),
                }
                injection_rows.append(row)
                print(
                    f"[inject] {case_id}: root={detected_root} cause={detected_cause} "
                    f"runs_needed={row['runs_needed']} python_flagged={row['python_root_flagged']}",
                    flush=True,
                )

    # Confusion matrix over the four injected cause classes. Unknown predictions
    # are counted as errors and reported separately.
    label_index = {label: index for index, label in enumerate(CAUSE_LABELS)}
    matrix = [[0 for _ in CAUSE_LABELS] for _ in CAUSE_LABELS]
    unknown_predictions = 0
    for row in injection_rows:
        predicted = row["detected_cause"]
        if predicted in label_index and row["expected_cause"] in label_index:
            matrix[label_index[row["expected_cause"]]][label_index[predicted]] += 1
        else:
            unknown_predictions += 1

    injection_count = len(injection_rows)
    root_correct = sum(1 for row in injection_rows if row["root_correct"])
    cause_correct = sum(1 for row in injection_rows if row["cause_correct"])
    python_root_correct = sum(1 for row in injection_rows if row["python_root_flagged"])

    by_kind: Dict[str, List[Dict[str, Any]]] = defaultdict(list)
    for row in injection_rows:
        by_kind[row["kind"]].append(row)

    per_kind = {}
    for kind, rows in sorted(by_kind.items()):
        per_kind[kind] = {
            "expected_cause": KIND_TO_CAUSE[kind],
            "cases": len(rows),
            "root_localization_rate": sum(1 for row in rows if row["root_correct"]) / len(rows),
            "cause_accuracy": sum(1 for row in rows if row["cause_correct"]) / len(rows),
            "python_root_flag_rate": sum(1 for row in rows if row["python_root_flagged"]) / len(rows),
            "mean_runs_to_detect": mean(row["runs_needed"] for row in rows),
            "detected_cases": sum(1 for row in rows if row["divergent"]),
        }

    clean_divergent = sum(1 for row in clean_cases if row["divergent"])
    clean_python_flags = sum(1 for row in clean_cases if row["python_flagged"] > 0)
    benign_divergent = sum(1 for row in benign_cases if row["divergent"])
    benign_python_flags = sum(1 for row in benign_cases if row["python_flagged"] > 0)

    # Aggregate graph stats from the clean trace sets plus a wall/size summary.
    graph_stats_out = {
        graph: graph_stats(stats_traces[graph]) for graph in graphs if stats_traces[graph]
    }

    elapsed = time.time() - started
    payload = {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "k_repetitions": K_REPETITIONS,
        "threads": THREADS,
        "elapsed_seconds": elapsed,
        "metrics": {
            "injection_case_count": injection_count,
            "root_localization_tpr": root_correct / injection_count if injection_count else None,
            "cause_accuracy": cause_correct / injection_count if injection_count else None,
            "python_root_flag_rate": (
                python_root_correct / injection_count if injection_count else None
            ),
            "false_positive_rate_clean": (
                clean_divergent / len(clean_cases) if clean_cases else None
            ),
            "python_false_positive_rate_clean": (
                clean_python_flags / len(clean_cases) if clean_cases else None
            ),
            "false_positive_rate_jitter": (
                benign_divergent / len(benign_cases) if benign_cases else None
            ),
            "python_false_positive_rate_jitter": (
                benign_python_flags / len(benign_cases) if benign_cases else None
            ),
            "unknown_predictions": unknown_predictions,
            "mean_runs_to_detect": mean(row["runs_needed"] for row in injection_rows),
        },
        "confusion_matrix": {
            "labels": CAUSE_LABELS,
            "matrix": matrix,
            "unknown_predictions": unknown_predictions,
        },
        "per_kind": per_kind,
        "graph_stats": graph_stats_out,
        "clean_cases": clean_cases,
        "benign_cases": benign_cases,
        "injection_cases": injection_rows,
    }

    (RESULTS / "eval.json").write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    lines = []
    lines.append("# DetTrace fault-injection evaluation\n")
    lines.append(f"Generated by `scripts/eval.py` on {payload['generated_at']}.\n")
    lines.append(f"- Repetitions per case: **{K_REPETITIONS}**")
    lines.append(f"- Scheduling mode for injected/clean cases: **deterministic**, {THREADS} threads")
    lines.append(f"- Injection cases (ground truth): **{injection_count}**")
    lines.append(f"- Clean control cases: **{len(clean_cases)}**")
    lines.append(f"- ThreadSlotJitter benign controls: **{len(benign_cases)}**")
    lines.append(f"- Wall-clock for the matrix: **{elapsed:.1f} s**\n")
    lines.append("## Headline metrics\n")
    lines.append("| Metric | Measured value |")
    lines.append("|---|---:|")
    tpr = payload["metrics"]["root_localization_tpr"]
    accuracy = payload["metrics"]["cause_accuracy"]
    fpr = payload["metrics"]["false_positive_rate_clean"]
    pfpr = payload["metrics"]["python_false_positive_rate_clean"]
    lines.append(f"| Root-node localization TPR (bisection) | {tpr:.3f} ({root_correct}/{injection_count}) |")
    lines.append(f"| Cause-class accuracy (four classes) | {accuracy:.3f} ({cause_correct}/{injection_count}) |")
    lines.append(f"| False positive rate, clean deterministic runs | {fpr:.3f} |")
    lines.append(f"| Python scorer root-node flag rate | {payload['metrics']['python_root_flag_rate']:.3f} |")
    lines.append(f"| Python false positive rate, clean runs | {pfpr:.3f} |")
    lines.append(f"| Unknown cause predictions | {unknown_predictions} |")
    lines.append(
        f"| Mean runs needed to observe divergence | {payload['metrics']['mean_runs_to_detect']:.2f} |\n"
    )

    lines.append("## Cause-class confusion matrix\n")
    header = "| truth \\ predicted | " + " | ".join(CAUSE_LABELS) + " |"
    lines.append(header)
    lines.append("|---|" + "---:|" * len(CAUSE_LABELS))
    for index, label in enumerate(CAUSE_LABELS):
        row = " | ".join(str(value) for value in matrix[index])
        lines.append(f"| {label} | {row} |")
    lines.append(f"\nUnknown predictions (not placed in a cell): **{unknown_predictions}**\n")

    lines.append("## Per injection kind\n")
    lines.append(
        "| Kind | Expected cause | Cases | Root TPR | Cause accuracy | Python root flag rate | Mean runs to detect |"
    )
    lines.append("|---|---|---:|---:|---:|---:|---:|")
    for kind, values in per_kind.items():
        lines.append(
            f"| {kind} | {values['expected_cause']} | {values['cases']} | "
            f"{values['root_localization_rate']:.3f} | {values['cause_accuracy']:.3f} | "
            f"{values['python_root_flag_rate']:.3f} | {values['mean_runs_to_detect']:.2f} |"
        )
    lines.append("")

    lines.append("## Graph and trace characteristics\n")
    lines.append("| Graph | Nodes | Edges | Mean wall/run (ms) | Mean trace/run (bytes) |")
    lines.append("|---|---:|---:|---:|---:|")
    for graph, values in graph_stats_out.items():
        lines.append(
            f"| {graph} | {values['node_count']} | {values['edge_count']} | "
            f"{values['mean_wall_ms']:.1f} | {int(values['mean_trace_bytes'])} |"
        )
    lines.append("")

    lines.append("## Clean controls\n")
    lines.append(
        f"- Clean deterministic cases with any detected divergence: **{clean_divergent}/{len(clean_cases)}**"
    )
    lines.append(
        f"- Clean deterministic cases with any Python-flagged node: **{clean_python_flags}/{len(clean_cases)}**"
    )
    lines.append(
        f"- ThreadSlotJitter controls with divergence: **{benign_divergent}/{len(benign_cases)}**"
    )
    lines.append(
        f"- ThreadSlotJitter controls with Python flags: **{benign_python_flags}/{len(benign_cases)}**\n"
    )

    lines.append("## Case detail\n")
    lines.append("| Graph | Kind | Node | Detected root | Detected cause | Root correct | Cause correct | Runs needed |")
    lines.append("|---|---|---|---|---|---|---|---:|")
    for row in injection_rows:
        lines.append(
            f"| {row['graph']} | {row['kind']} | {row['node']} | "
            f"{row['detected_root'] or '-'} | {row['detected_cause'] or '-'} | "
            f"{'yes' if row['root_correct'] else 'no'} | "
            f"{'yes' if row['cause_correct'] else 'no'} | "
            f"{row['runs_needed'] if row['runs_needed'] is not None else '-'} |"
        )
    lines.append("")
    lines.append("The ThreadSanitizer evidence is in `results/tsan_race.txt`.\n")

    (RESULTS / "eval.md").write_text("\n".join(lines), encoding="utf-8")
    print(f"\nwrote {RESULTS / 'eval.json'} and {RESULTS / 'eval.md'} in {elapsed:.1f}s")
    print(
        f"root TPR={tpr:.3f} cause_accuracy={accuracy:.3f} "
        f"clean_FPR={fpr:.3f} python_FPR={pfpr:.3f}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
