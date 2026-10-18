# DetTrace

DetTrace is a non-determinism diagnosis toolkit for graph-scheduled compute
pipelines. It executes a DAG of compute stages on a thread pool, records a
per-node binary trace for every run, localizes the first node where two
supposedly identical runs diverge, classifies the likely cause, and provides a
Python statistics layer that flags anomalous nodes across many runs. A
fault-injection matrix measures how often the detector finds the node that was
actually faulted. The intended use is safety-critical onboard software, where a
pipeline that is "usually" reproducible is not good enough: the diagnosis has to
name the stage and the mechanism, not just report a different final checksum.

## Architecture

```text
                    +-------------------------------+
                    | Graph (DAG)                   |
                    | add_node / deps / DFS cycle   |
                    | stable canonical topo order   |
                    +---------------+---------------+
                                    |
                                    v
                    +-------------------------------+
                    | Scheduler                     |
                    | thread pool, ready queue,     |
                    | in-degree counters, condvar   |
                    | det: canonical + sorted inputs|
                    | nondet: arrival-order inputs  |
                    +---------------+---------------+
                                    |
              +---------------------+----------------------+
              |                                            |
              v                                            v
   +---------------------+                      +---------------------+
   | TraceWriter (.dtt)  |                      | RunResult           |
   | per-node records    |                      | final output hash   |
   +----------+----------+                      +---------------------+
              |
              v
   +---------------------+          +-------------------------------+
   | dettrace_diff       |          | Python analysis               |
   | bisection, root     |          | struct reader -> entropy,     |
   | cause classification|          | median/MAD z, thread entropy  |
   +----------+----------+          +---------------+---------------+
              |                                     |
              +------------------+------------------+
                                 v
                    +-----------------------------+
                    | scripts/eval.py             |
                    | injection matrix + metrics  |
                    +-----------------------------+
```

The trace format is deliberately small: a 128-byte header (magic, version,
node/record counts, run id, seed, mode, record checksum, final output hash,
graph name), then N fixed 48-byte records sorted by node id (input/output
hashes, thread slot, start/end nanoseconds, completion `seq`, flags), followed
by a dependency table, a raw output-value section used by the classifier, and a
node-name string table. All integers are little-endian and the record block is
protected by an FNV-1a 64-bit checksum. The full byte-by-byte specification is
in [docs/trace_format.md](docs/trace_format.md); `analysis/trace_reader.py` is
the independent Python implementation of the same layout.

## Build and test

Requirements: CMake >= 3.16, a C++17 compiler, Python 3 with NumPy/SciPy (and
optionally matplotlib), and clang-format for the style check.

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

python3 -m venv .venv
.venv/bin/pip install -r analysis/requirements.txt pytest
.venv/bin/pytest -q analysis/tests
```

GoogleTest is fetched with CMake `FetchContent`. If the machine cannot reach
GitHub, use the vendored minimal assertion harness (same `TEST`/`EXPECT_*`
surface) instead:

```bash
cmake -S . -B build -DDETTRACE_BUNDLED_GTEST=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Sanitizer builds:

```bash
cmake -S . -B build-tsan -DDETTRACE_TSAN=ON
cmake --build build-tsan -j

cmake -S . -B build-asan -DDETTRACE_ASAN=ON
cmake --build build-asan -j
```

`DETTRACE_TSAN` adds `-fsanitize=thread`; `DETTRACE_ASAN` adds
`-fsanitize=address,undefined`. The two options are mutually exclusive.

## Running

Generate deterministic and nondeterministic traces:

```bash
./build/dettrace_run --graph wide_fanout --mode det --threads 1 --runs 10 --seed 1 --out-dir traces/det
./build/dettrace_run --graph wide_fanout --mode det --threads 8 --runs 10 --seed 1 --out-dir traces/det8
./build/dettrace_run --graph wide_fanout --mode nondet --threads 8 --runs 10 --seed 1 --out-dir traces/nondet
./build/dettrace_run --graph deep_chain   --mode nondet --threads 8 --runs 10 --seed 1 --out-dir traces/nondet_deep
```

Localize divergence (two or more traces):

```bash
./build/dettrace_diff traces/nondet/*.dtt --json results/diff.json
./build/dettrace_diff traces/det/*.dtt
```

Fit a baseline from known-good deterministic runs and score other runs:

```bash
.venv/bin/python -m analysis.cli fit   --traces traces/det --out results/baseline.json
.venv/bin/python -m analysis.cli score --traces traces/nondet --baseline results/baseline.json --out results/
```

Injection is opt-in and always compiled in:

```bash
./build/dettrace_run --graph wide_fanout --mode det --threads 4 --runs 20 --seed 100 \
  --inject l3_sum_0=float_reorder:1.0 --out-dir traces/injected
./build/dettrace_run --graph wide_fanout --mode det --threads 4 --runs 20 --seed 100 \
  --inject l4_0=race:1.0 --out-dir traces/race
```

Kinds are `race`, `float_reorder`, `uninit`, `jitter`, and `input_nondet`.
`jitter` perturbs interleaving only and is a benign control.

Run the entire matrix and reproduce the measured results:

```bash
./scripts/run_all.sh
# or with a fresh build directory:
BUILD_DIR=build-run-all ./scripts/run_all.sh
```

`scripts/run_all.sh` configures and builds, runs CTest and pytest, generates
traces, runs both diff modes, fits/scores baselines, and runs the injection
matrix. It writes `results/eval.json` and `results/eval.md`.

ThreadSanitizer evidence (`results/tsan_race.txt`):

```bash
TSAN_OPTIONS=halt_on_error=0 ./build-tsan/dettrace_run --graph wide_fanout --mode det \
  --threads 4 --runs 1 --seed 100 --out-dir traces/tsan_clean
TSAN_OPTIONS=halt_on_error=0 ./build-tsan/dettrace_run --graph wide_fanout --mode det \
  --threads 4 --runs 1 --seed 100 --inject l4_0=race:1.0 --out-dir traces/tsan_race
```

## Results

All figures below were produced by this checkout; the machine is an Apple
Silicon macOS host (arm64, 8 cores) with Apple clang 21 and Python 3.14. Wall
times and the identity of secondary flagged nodes vary with machine load. A
fresh clean-clone run of `scripts/run_all.sh` reproduced the deterministic
hashes, the 2/4 nondeterministic class counts, the 24/24 localization rate, the
24/24 cause accuracy, the 0/20 clean false-positive rate, and the 45 C++ + 8
Python test results; its wall-clock means were 85.4 ms and 91.8 ms.

### Deterministic reproducibility

With seed 1, both benchmark graphs produced one output hash across 10 runs at
each pool width:

| Graph | Nodes | Thread widths | Runs per width | Final output hash |
|---|---:|---|---:|---|
| `wide_fanout` | 40 | 1, 2, 4, 8 | 10 | `0x0ae6d40e58f7552f` |
| `deep_chain` | 62 | 1, 2, 4, 8 | 10 | `0x2cfd82bf5795dd2b` |

The deterministic scheduler assigns each node a seed derived from
`(run_seed, node_id)`, passes parents in ascending node-id order, assigns `seq`
from canonical topological order, and reduces in that same order. Consequently
the hashes are identical across thread-pool widths and runs.

### Nondeterministic mode

With 8 worker threads, seed 1, and K = 20 runs:

| Graph | Distinct final-hash classes | Example root | Cause | Depth |
|---|---:|---|---|---:|
| `wide_fanout` | 2 | `l3_sum_3` | `UnorderedFloatReduction` | 3 |
| `deep_chain` | 4 | `cross_0` | `UnorderedFloatReduction` | 10 |

For the wide graph, `dettrace_diff` reports 8 transitive ancestors with
agreeing hashes and a low-mantissa-only difference at `l3_sum_3`. Deterministic
trace sets report exactly `No divergence across 10 runs`.

### Fault-injection evaluation

The matrix used 24 injected ground-truth cases (8 race, 7 float-reorder, 3
uninitialized-read, 6 input-nondeterminism), 20 clean deterministic control
cases, and 4 ThreadSlotJitter benign controls. Every case had K = 20
repetitions. The matrix took 86.0 s on this host.

| Metric | Measured value |
|---|---:|
| Correct root node (bisection TPR) | **1.000 (24/24)** |
| Correct cause class (four classes) | **1.000 (24/24)** |
| False positive rate, clean deterministic runs | **0.000 (0/20)** |
| Python scorer root-node flag rate | **1.000 (24/24)** |
| Python false positive rate, clean runs | **0.000 (0/20)** |
| ThreadSlotJitter controls flagged as divergent | **0/4** |
| Unknown cause predictions | **0** |
| Mean runs needed to observe divergence | **2.21** |

Cause-class confusion matrix:

| truth \ predicted | ThreadInterleaving | UnorderedFloatReduction | UninitializedRead | InputNondeterminism |
|---|---:|---:|---:|---:|
| ThreadInterleaving | 8 | 0 | 0 | 0 |
| UnorderedFloatReduction | 0 | 7 | 0 | 0 |
| UninitializedRead | 0 | 0 | 3 | 0 |
| InputNondeterminism | 0 | 0 | 0 | 6 |

Mean runs needed to detect each kind: race **2.00**, float reorder
**2.71**, uninitialized read **2.00**, input nondeterminism **2.00**. Full
per-case detail is in [results/eval.md](results/eval.md).

### Per-node anomaly scoring

Scoring the 10 nondeterministic `wide_fanout` runs against a deterministic
baseline produced the following top three flagged nodes. The top entry is the
same root node that bisection localized.

| Rank | Node | Distinct hashes | Hash entropy | Latency robust z | Thread entropy | Reason |
|---:|---|---:|---:|---:|---:|---|
| 1 | `l3_sum_3` | 2 | 1.000 | -0.053 | 0.985 | output hash differs from baseline |
| 2 | `l3_sum_0` | 1 | 0.000 | +0.039 | 0.970 | output hash differs from baseline |
| 3 | `l3_sum_1` | 1 | 0.000 | +0.037 | 0.976 | output hash differs from baseline |

The root (`l3_sum_3`) is stable across runs; the secondary ranked nodes move
with interleaving. The raw table is
[results/run_all/wide_nondet_score/anomalies.csv](results/run_all/wide_nondet_score/anomalies.csv);
the plotted top-10 figure is
[results/run_all/wide_nondet_score/anomalies_top10.png](results/run_all/wide_nondet_score/anomalies_top10.png).
Clean deterministic scoring flags zero nodes.

### Graph, timing, and trace size

Measured in the evaluation matrix:

| Graph | Nodes | Edges | Mean wall/run | Trace size/run |
|---|---:|---:|---:|---:|
| `wide_fanout` | 40 | 54 | 73.2 ms | 658,482 bytes |
| `deep_chain` | 62 | 68 | 67.5 ms | 512,520 bytes |

These timing means are from the committed `results/eval.json`; a fresh clone
measured 85.4 ms and 91.8 ms. Trace sizes are exact and reproducible.

Individual runs ranged from roughly 60 ms to 215 ms depending on pool width
and machine load (1 thread is slower; 8 threads is faster). One run is
therefore inside the intended 50-500 ms range.

### Tests and sanitizers

- C++: **45** CTest entries (GoogleTest; 100+ assertions) — all pass.
- Python: **8** pytest tests — all pass.
- TSan CTest: **45** entries, all pass with the intentional-race test skipped.
- TSan clean deterministic run: no report.
- TSan race-injected run: `ThreadSanitizer: data race` with the read/write
  stacks at `src/inject.cpp:63`, followed by `reported 2 warnings`; the trimmed
  transcript is [results/tsan_race.txt](results/tsan_race.txt).

## Limitations and next steps

- The trace stores full output vectors. That makes classification and offline
  statistics straightforward but produces ~0.5-0.7 MB per run for these
  graphs; compression or value sampling would help at production scale.
- Divergence classification compares relative magnitudes and raw bit patterns;
  it can distinguish low-mantissa reordering from wild races, but it does not
  yet prove IEEE-754 equivalence across devices or accelerators.
- The latency detector assumes a baseline from a similar configuration. A
  different CPU count or machine will legitimately shift latency; hash-based
  flags are configuration-independent, latency flags are not.
- Shared-state metadata is carried in the trace's flag bits and is populated by
  the graph or by an active race injection. A race in an unannotated node can
  still be localized, but the evidence for `ThreadInterleaving` is weaker.
- The injector models a shared accumulator with a helper thread and models an
  uninitialized read with an indeterminate stack read. These are reproducible
  fault models, not a replacement for hardware fault injection.
- Next: cross-device float fidelity checks, perf/LBR-based stage attribution,
  distributed graph tracing with clock reconciliation, compressed trace
  segments, and automatic per-configuration baseline selection.

## Repository layout

```text
include/dettrace/   public headers (graph, scheduler, trace, hash, ops, inject, diverge)
src/                implementation
tools/              dettrace_run, dettrace_diff
tests/              GoogleTest suites
analysis/           Python trace reader, anomaly scoring, CLI, pytest suites
docs/               trace format specification
scripts/            run_all.sh, eval.py
results/            committed measured reports, CSVs, plots, TSan output
```

## License

MIT. See [LICENSE](LICENSE).
