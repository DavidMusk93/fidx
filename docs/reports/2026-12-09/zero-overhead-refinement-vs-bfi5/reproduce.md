---
doc_id: fidx-zero-overhead-refinement-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - zero-overhead-refinement-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0014 comparison

Check out `200ee424b1e1579c2290c1f39fd142ef49d85488`. Obtain the
original Parquet captures, workload, oracle, Tide Arrow/Parquet 8 SDK,
and pinned native BFI5 executable and receipts described in
[0013](../sticky-cohorts-vs-bfi5/reproduce.md). Both readers open newly
built sidecars. Use GCC/G++ 8.3.0, CMake 3.28.3, GNU `nm`, and
Python 3.12 with PyArrow 20.

From the report directory, verify `SHA256SUMS`, then extract
`evidence.tar.gz` into a fresh scratch directory `WORK`. Use absolute
paths for `FIDX` (checkout), `SDK` (SDK headers and library links),
`BUNDLE` (pinned runtime libraries and loader), `ORIGINAL_RUN` (original
build and run receipts and `input/{01,02,03}`), `PARQUET_ROOT` (captures)
and `BFI_REPLAY` (native control executable).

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
  200ee424b1e1579c2290c1f39fd142ef49d85488 measured-source
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  measured-source/replay.cc measured-source/workload.cc native/libfidx.a \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o fidx-four-column-replay

OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/sticky-cohorts-vs-bfi5"
python3 -B evidence/run.py "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"
```

The assembler retains the historical materializing writer as well as
its workload and verification code. It copies the 0014 decoder and
refinement block, and the 0014 indexed path with the existing
fallback candidate count added. The shared `visitColumn` change also
affects the FIDX generation decoder; the BFI5 and full-scan executable
is unchanged.

Run the readbacks only after timing. `rebuild.sh` compares the original
artifacts with fresh ones, and checks the adapter's refinement and
indexed path against the pinned stock source.

```bash
python3 -B evidence/audit-symbols.py "$WORK" > campaign/symbol-audit.json
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > campaign/rebuild-proof.json 2> rebuild.log
python3 -B evidence/inspect-corpus.py "$PARQUET_ROOT" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-interleaved.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/compare-refinement.py "$OLD" "$PRIOR" campaign results.json
```

To regenerate the published JSON from the evidence archive without the
private inputs, use `evidence` in place of `campaign` in the last
command. For that command, the checkout needs the original and 0013
report bundles at the paths above.
