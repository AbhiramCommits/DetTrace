#!/usr/bin/env bash
# Reproduce the full DetTrace pipeline from a clean checkout:
#   configure -> build -> CTest -> pytest -> traces -> diff -> scoring -> eval
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
PYTHON="${PYTHON:-$ROOT/.venv/bin/python}"
TRACE_ROOT="$ROOT/traces/run_all"
RESULTS="$ROOT/results/run_all"

usage() {
  cat <<'EOF'
Usage: scripts/run_all.sh [-h]

Environment:
  BUILD_DIR   build directory (default: <repo>/build)
  PYTHON      Python interpreter (default: <repo>/.venv/bin/python)
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

if [[ ! -x "$PYTHON" ]]; then
  echo "==> creating Python virtual environment (.venv)"
  python3 -m venv "$ROOT/.venv"
  "$ROOT/.venv/bin/pip" install --quiet --upgrade pip
  "$ROOT/.venv/bin/pip" install --quiet -r "$ROOT/analysis/requirements.txt" pytest
  PYTHON="$ROOT/.venv/bin/python"
fi

echo "==> configure ($BUILD_DIR)"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=RelWithDebInfo

echo "==> build"
cmake --build "$BUILD_DIR" -j "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

echo "==> CTest"
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> pytest"
"$PYTHON" -m pytest -q "$ROOT/analysis/tests"

echo "==> generate traces"
rm -rf "$TRACE_ROOT"
mkdir -p "$TRACE_ROOT" "$RESULTS"
"$BUILD_DIR/dettrace_run" --graph wide_fanout --mode det --threads 4 --runs 10 --seed 1 \
  --out-dir "$TRACE_ROOT/wide_det" | sed "s#$ROOT/##" | tee "$RESULTS/wide_det_run.txt"
"$BUILD_DIR/dettrace_run" --graph wide_fanout --mode nondet --threads 8 --runs 10 --seed 1 \
  --out-dir "$TRACE_ROOT/wide_nondet" | sed "s#$ROOT/##" | tee "$RESULTS/wide_nondet_run.txt"
"$BUILD_DIR/dettrace_run" --graph deep_chain --mode det --threads 4 --runs 10 --seed 1 \
  --out-dir "$TRACE_ROOT/deep_det" | sed "s#$ROOT/##" | tee "$RESULTS/deep_det_run.txt"
"$BUILD_DIR/dettrace_run" --graph deep_chain --mode nondet --threads 8 --runs 10 --seed 1 \
  --out-dir "$TRACE_ROOT/deep_nondet" | sed "s#$ROOT/##" | tee "$RESULTS/deep_nondet_run.txt"

echo "==> divergence reports"
"$BUILD_DIR/dettrace_diff" "$TRACE_ROOT"/wide_det/*.dtt \
  --json "$RESULTS/wide_det_diff.json" | tee "$RESULTS/wide_det_diff.txt"
"$BUILD_DIR/dettrace_diff" "$TRACE_ROOT"/wide_nondet/*.dtt \
  --json "$RESULTS/wide_nondet_diff.json" | tee "$RESULTS/wide_nondet_diff.txt"
"$BUILD_DIR/dettrace_diff" "$TRACE_ROOT"/deep_nondet/*.dtt \
  --json "$RESULTS/deep_nondet_diff.json" | tee "$RESULTS/deep_nondet_diff.txt"

echo "==> statistical baseline and scoring"
"$PYTHON" -m analysis.cli fit --traces "$TRACE_ROOT/wide_det" \
  --out "$RESULTS/wide_baseline.json"
"$PYTHON" -m analysis.cli score --traces "$TRACE_ROOT/wide_det" \
  --baseline "$RESULTS/wide_baseline.json" --out "$RESULTS/wide_det_score"
"$PYTHON" -m analysis.cli score --traces "$TRACE_ROOT/wide_nondet" \
  --baseline "$RESULTS/wide_baseline.json" --out "$RESULTS/wide_nondet_score"

"$PYTHON" -m analysis.cli fit --traces "$TRACE_ROOT/deep_det" \
  --out "$RESULTS/deep_baseline.json"
"$PYTHON" -m analysis.cli score --traces "$TRACE_ROOT/deep_nondet" \
  --baseline "$RESULTS/deep_baseline.json" --out "$RESULTS/deep_nondet_score"

echo "==> fault-injection evaluation"
DETTRACE_BUILD="$BUILD_DIR" "$PYTHON" "$ROOT/scripts/eval.py"

echo
echo "==> done"
echo "traces:  $TRACE_ROOT"
echo "reports: $RESULTS"
echo "eval:    $ROOT/results/eval.json, $ROOT/results/eval.md"
