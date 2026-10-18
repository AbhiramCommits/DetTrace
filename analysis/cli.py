"""Command line interface for DetTrace's statistical layer."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import Optional, Sequence

from .anomaly import fit_baseline, load_baseline, save_baseline, score_directory
from .trace_reader import read_trace_directory


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m analysis.cli",
        description="Fit baselines and score DetTrace runs for anomalous nodes.",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    fit = subparsers.add_parser("fit", help="learn a baseline from deterministic traces")
    fit.add_argument("--traces", required=True, help="directory containing .dtt files")
    fit.add_argument("--out", default="results/baseline.json", help="baseline JSON path")

    score = subparsers.add_parser("score", help="score traces against a baseline")
    score.add_argument("--traces", required=True, help="directory containing .dtt files")
    score.add_argument("--baseline", required=True, help="baseline JSON path")
    score.add_argument("--out", default="results", help="output directory")
    score.add_argument(
        "--threshold",
        type=float,
        default=None,
        help="latency robust z threshold (default: value stored in baseline, else 3.5)",
    )
    score.add_argument("--top", type=int, default=10, help="number of nodes to plot")
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = _build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "fit":
            traces = read_trace_directory(args.traces)
            baseline = fit_baseline(traces)
            save_baseline(baseline, args.out)
            print(
                f"fitted baseline from {len(traces)} traces: "
                f"{len(baseline['nodes'])} nodes -> {args.out}"
            )
            return 0

        if args.command == "score":
            baseline = load_baseline(args.baseline)
            rows = score_directory(
                args.traces,
                baseline,
                args.out,
                threshold=args.threshold,
                top_n=args.top,
            )
            flagged = [row for row in rows if row["flagged"]]
            print(
                f"scored {len(rows)} nodes; {len(flagged)} flagged; "
                f"results in {Path(args.out) / 'anomalies.csv'}"
            )
            for row in flagged[:10]:
                print(
                    f"  #{row['rank']:>2} {row['node']:<20} "
                    f"distinct_hashes={row['distinct_hashes']} "
                    f"latency_z={row['latency_z']:+.2f} "
                    f"thread_entropy={row['thread_entropy']:.2f} "
                    f"reason={row['reason']}"
                )
            return 0
    except (OSError, ValueError) as error:
        print(f"analysis.cli: {error}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
