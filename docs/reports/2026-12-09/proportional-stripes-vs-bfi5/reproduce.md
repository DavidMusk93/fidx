---
doc_id: fidx-proportional-stripes-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - proportional-stripes-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0017 comparison

Check out `1fe771c3fca1eb8b4954e7b4c0a76c1ff288045b`. Obtain the
same captures, workload, oracle, Tide Arrow/Parquet 8 SDK, native BFI5
executable, provider archives and receipts as
[0016](../tight-ribbon128-vs-bfi5/reproduce.md). Verify `SHA256SUMS`
and extract `evidence.tar.gz` into a private scratch directory `WORK`.
Use GCC/G++ 8.3.0, CMake 3.28.3, GNU `nm`, Python 3.12 and PyArrow 20.
The SDK host builds the binaries. The physical benchmark host runs
those exact bytes with the pinned loader and libraries.

Set absolute paths for the checkout (`FIDX`), SDK (`SDK`), native
provider root containing `include/` and `lib/` (`PROVIDER`), and
loader directory (`BUNDLE`). On the SDK host:

```bash
cd "$WORK"
cmake -S "$FIDX" -B native \
  -DCMAKE_BUILD_TYPE=Release -DFIDX_PARQUET_REPLAY=ON \
  -DFIDX_ARROW_SDK="$SDK" -DCMAKE_CXX_FLAGS=-DFIDX_TIDE_ARROW8 \
  "-DCMAKE_EXE_LINKER_FLAGS=-Wl,-rpath-link,$BUNDLE" \
  "-DOPENSSL_INCLUDE_DIR=$SDK/include" \
  "-DOPENSSL_CRYPTO_LIBRARY=$BUNDLE/libcrypto.so.1.1"
cmake --build native --parallel 2
ctest --test-dir native --output-on-failure
python3 -B evidence/assemble.py "$FIDX" \
  1fe771c3fca1eb8b4954e7b4c0a76c1ff288045b measured-source
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  measured-source/replay.cc measured-source/workload.cc native/libfidx.a \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o fidx-four-column-replay
bash evidence/build-diagnostics.sh "$FIDX" "$WORK" "$PROVIDER" "$BUNDLE" \
  "$SDK" "$(command -v python3)"
```

Use the same pinned input staging layout as 0016 on the benchmark host:
`INPUTS` has `baseline/`, `original/`, `parquet/`, `bundle/`, and the
unchanged native BFI5 ELF at `bin/replay`. Copy the three executable
files to remote `WORK`: `fidx-four-column-replay`, `fidx-diagnostic`,
and `bfi-diagnostic`. `measured-source/workload.cc` and the named
evidence scripts are also needed there. Verify the executable hashes.
The acceptance `campaign/` must not exist before running:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"

# Separate diagnostic pass, after the acceptance matrix.
python3 -B evidence/collect-telemetry.py "$WORK" "$INPUTS"
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-proportional.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
```

The diagnostic pass requires `perf stat` hardware events, its FIFO
control, the `raw_syscalls:sys_enter` tracepoint, and `perf record`.
The report archives derived counters and symbol counts, not private
perf recordings or Parquet inputs. Return only the campaign journal,
verification, page/stripe receipts, `benchmark-host.json`, and
`telemetry.json` to the SDK host for reaggregation. Add the generated
`diagnostic-source.json` and these rebuild receipts to that same receipt
directory (`RUN`):

```bash
python3 -B evidence/audit-symbols.py "$WORK" > "$RUN/symbol-audit.json"
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" "$RUN" > "$RUN/rebuild-proof.json" 2> rebuild.log
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/tight-ribbon128-vs-bfi5"
python3 -B evidence/compare-stripes.py "$OLD" "$PRIOR" "$RUN" "$WORK/results.json"
```

For public reconstruction without the original captures, use the
extracted `evidence` directory as `RUN` in the last command.
