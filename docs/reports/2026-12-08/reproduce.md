# Reproduce from a FIDX checkout

For actual Tide BFI3 versus FIDX, use the separate
[CF reproduction guide](tide-bfi/reproduce.md). It uses a matching Tide
Arrow/Parquet 8 fork and fresh timings for every arm. The Arrow 20 instructions
below reproduce the preceding FIDX-only experiments.

All maintained preparation, replay and runner code is in FIDX's `bench/`
directory. The full-versus-tail experiment script is included in this report's
archive and imports only those FIDX modules. The original capture/publishing
scripts are historical evidence; their machine-specific paths are not needed
to run the benchmark.

## Build and correctness checks

Use a checkout of `a18ba4a38746e454f316d98c96a6ebc74d3dca00` for the
measured implementation, or its documentation-only report branch descendant.
Record the actual source revision and diff for a new iteration. Commands below
assume Linux, an allowed CPU, CMake 3.20+, a C11 compiler at `/usr/bin/cc`,
a C++17 compiler, OpenSSL and Arrow/Parquet 20+. The historical experiment
relinks Unix Makefiles outputs, so keep that generator and C compiler.

From your FIDX checkout, select absolute paths outside the repository:

```sh
export FIDX_REPO="$PWD"
export FIDX_RUN=/absolute/private/scratch/fidx-id-point
export FIDX_CPU=0
mkdir -p "$FIDX_RUN"
python3 -m venv "$FIDX_RUN/venv"
"$FIDX_RUN/venv/bin/python" -m pip install pyarrow==20.0.0
cmake -S "$FIDX_REPO" -B "$FIDX_RUN/native" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=/usr/bin/cc \
  -DFIDX_PARQUET_REPLAY=ON
cmake --build "$FIDX_RUN/native"
ctest --test-dir "$FIDX_RUN/native" --output-on-failure
cd "$FIDX_REPO/bench"
FIDX_REPLAY="$FIDX_RUN/native/fidx-parquet-replay" \
  "$FIDX_RUN/venv/bin/python" -m unittest \
  test_prepare_workload test_parquet_replay test_run_real_bench -v
cd "$FIDX_REPO"
```

Replace `FIDX_CPU=0` with a CPU in your process affinity; CPU 8 was used for the
reported runs. If Arrow/Parquet CMake packages are unavailable, add
`-DFIDX_ARROW_SDK=/absolute/path/to/sdk` to configuration. That SDK must contain
`include/` and unversioned `libarrow`/`libparquet` shared-library links beside it
or under `lib/`. For a PyArrow SDK, locate its directory with
`python -c 'import pyarrow; print(pyarrow.__path__[0])'` and create the library
links using `pyarrow.create_library_symlinks()`. Use the interpreter installed
above for those calls.

## New dataset or recovered private corpus

Provide a flat Parquet file with the six columns `domain`, `url_uri`,
`url_path`, `client_real_ip`, `log_id` and `device_id`. The supported replay
handles required/nullable `BYTE_ARRAY` values. Prepare and benchmark using
absolute paths:

```sh
export FIDX_DATA=/absolute/path/to/data.parquet
"$FIDX_RUN/venv/bin/python" bench/prepare_workload.py \
  "$FIDX_DATA" "$FIDX_RUN/input-01" --with-ids --no-buffers
"$FIDX_RUN/venv/bin/python" bench/run_real_bench.py \
  --replay "$FIDX_RUN/native/fidx-parquet-replay" \
  --dataset "$FIDX_DATA" "$FIDX_RUN/input-01" \
  --output "$FIDX_RUN/tail8-results" --cpu "$FIDX_CPU" --trials 3
```

Repeat `--dataset PARQUET WORKLOAD_DIR` for all sources in one invocation.
Output and workload directories must be fresh. The manifest records actual
cases, category underfilling, source identity and oracle digest. `--with-ids`
prepares only independent ID equality queries, despite building six columns.

Exact original-corpus reproduction requires the private source files and
original workload/oracle directories. Match their source and workload SHA-256
against the published `results.json`; relocation alone must not change bytes.
Then run `bench/run_real_bench.py` with the recovered paths instead of preparing
new keys. This creates a fresh local `results.json` with current absolute paths
and executable hash. Use that file for the comparison below. A rebuilt
executable may have a different hash; keep its new identity and record the
build. Do not edit the historical results or their hashes to make a rerun pass.

Without those private files, a fresh dataset can validate the method and
compare variants, but cannot reproduce the original 113 keys or quoted timings.
The original full-versus-tail script deliberately enforces executable and
workload identity, including when files move.

## Controlled full-ID versus tail-eight

Extract only the runnable experiment script from this repository's archive:

```sh
mkdir -p "$FIDX_RUN/experiment"
tar -xzf docs/reports/2026-12-08/id-hash-comparison/evidence.tar.gz \
  -C "$FIDX_RUN/experiment" experiment/compare.py
"$FIDX_RUN/venv/bin/python" "$FIDX_RUN/experiment/experiment/compare.py" \
  --repo "$FIDX_REPO" --native "$FIDX_RUN/native" \
  --previous "$FIDX_RUN/tail8-results/results.json" \
  --output "$FIDX_RUN/hash-comparison" \
  --cpu "$FIDX_CPU" --trials 3
```

Do not run `experiment/publish.py` from the archive: it is the original
machine-specific packaging script. `compare.py` needs no such publishing step.
It creates fresh comparison results, command/identity receipts, the exact
two-literal patch, full-hash executable, sidecars and synthetic checks.
Only the ID pipelines change; the library and replay C++ object are reused.
It verifies unaffected-column and page-map identities and rejects any real
query that is not one ID equality term.

The output's `ratio_definition` is `tail8 elapsed / full elapsed`. Values above
1 favor full hashing. Compare same-trial ratios and deterministic row/page/read
counters before attributing small timing differences to an index change.

Keep generated Parquet, keys, oracle rows and sidecars private. Publish a new
dated report with raw key-free results, subprocess receipts, build/source
provenance, test logs and explicit corpus changes. Preserve this baseline.
