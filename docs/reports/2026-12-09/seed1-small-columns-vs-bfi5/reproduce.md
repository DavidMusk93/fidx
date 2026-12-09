---
doc_id: fidx-seed1-small-columns-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - seed1-small-columns-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0018 comparison

Check out `e444e6824d366749b9ee888c7ae222282ae2d5c1`. Use the same
Parquet files, workload, oracle, Tide Arrow/Parquet 8 SDK, BFI5
executable, provider archives, loader and input receipts as
[0017](../proportional-stripes-vs-bfi5/reproduce.md). In the report
directory, run `sha256sum -c SHA256SUMS` and extract `evidence.tar.gz`
into a private scratch directory `WORK`. This run used GCC/G++ 8.3.0,
CMake 3.28.3, Python 3.12, PyArrow 20 and GNU `nm`.

Set absolute paths for the checkout (`FIDX`), SDK (`SDK`), provider
root containing `include/` and `lib/` (`PROVIDER`), and pinned
runtime library directory (`BUNDLE`). Build on the SDK host:

```bash
cd "$WORK"
cmake -S "$FIDX" -B native \
  -DCMAKE_BUILD_TYPE=Release -DFIDX_PARQUET_REPLAY=ON \
  -DFIDX_ARROW_SDK="$SDK" -DCMAKE_CXX_FLAGS=-DFIDX_TIDE_ARROW8 \
  "-DCMAKE_EXE_LINKER_FLAGS=-Wl,-rpath-link,$BUNDLE" \
  "-DOPENSSL_INCLUDE_DIR=$SDK/include" \
  "-DOPENSSL_CRYPTO_LIBRARY=$BUNDLE/libcrypto.so.1.1"
cmake --build native --parallel 4
ctest --test-dir native --output-on-failure
python3 -B evidence/assemble.py "$FIDX" \
  e444e6824d366749b9ee888c7ae222282ae2d5c1 measured-source
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  measured-source/replay.cc measured-source/workload.cc native/libfidx.a \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o fidx-four-column-replay
bash evidence/build-diagnostics.sh "$FIDX" "$WORK" "$PROVIDER" "$BUNDLE" \
  "$SDK" "$(command -v python3)"
```

On the physical host, `INPUTS` contains `baseline/`, `original/`,
`parquet/`, `bundle/` and the pinned native BFI5 executable at
`bin/replay`. Copy the two diagnostic executables and the timed
`fidx-four-column-replay`, the `evidence` scripts and
`measured-source/workload.cc` to remote `WORK`. Verify executable
hashes against the receipts. On a low-load host, reserve CPU 8
and start with no `campaign/` or `telemetry-raw/` in `WORK`:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"

# Diagnostic replays and builds run after the acceptance matrix.
python3 -B evidence/collect-telemetry.py "$WORK" "$INPUTS"
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-hybrid.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
```

The diagnostic pass uses `perf stat` hardware counters and FIFO
control, `raw_syscalls:sys_enter`, and `perf record`. It uses the
sidecars made by the acceptance matrix for replay and makes fresh
sidecars for profiled builds. Return the campaign journal,
verification, column mapping, sidecar readback, host receipt, and
derived telemetry to the SDK host in a single directory `RUN`.
Private inputs, sidecars and raw perf recordings stay on the host.
Add `diagnostic-source.json` and a copy of the CTest log without the
local path headers. Create the symbol and independent rebuild receipts:

```bash
cd "$WORK"
python3 -B evidence/audit-symbols.py "$WORK" > "$RUN/symbol-audit.json"
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" "$RUN" > "$RUN/rebuild-proof.json" 2> rebuild.log
```

For a new run, pass the new receipt directory as `RUN`. To rederive
the published JSON without the private inputs, use the extracted
`evidence` directory as `RUN`:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/proportional-stripes-vs-bfi5"
python3 -B "$WORK/evidence/compare-seed1.py" "$OLD" "$PRIOR" "$RUN" "$WORK/results.json"
```
