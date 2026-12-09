---
doc_id: fidx-interleaved-exact-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - interleaved-exact-ribbon-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the exact-page Ribbon comparison

Check out FIDX `d71ab3bf6763f1eb18bd7c3f67d8ad6fcbd6f6b8`. Obtain the
same Tide Arrow/Parquet 8 SDK, Parquet captures, original workload and
oracle files, and accepted native BFI5 executable and receipts described
in [0010](../entropy-ribbon-vs-bfi5/reproduce.md).

Verify `SHA256SUMS` and extract `evidence.tar.gz` into fresh external
scratch `WORK`. Set `FIDX` to the checkout, `SDK` to the SDK headers and
unversioned Arrow/Parquet library links, and `BUNDLE` to the pinned
runtime libraries and ELF loader. Use GCC/G++ 8.3.0, CMake 3.28.3, and
Python 3.12 with PyArrow 20 for footer inspection.

```bash
cmake -S "$FIDX" -B "$WORK/native" \
  -DCMAKE_BUILD_TYPE=Release -DFIDX_PARQUET_REPLAY=ON \
  -DFIDX_ARROW_SDK="$SDK" -DCMAKE_CXX_FLAGS=-DFIDX_TIDE_ARROW8 \
  -DCMAKE_EXE_LINKER_FLAGS="-Wl,-rpath-link,$BUNDLE" \
  -DOPENSSL_INCLUDE_DIR="$SDK/include" \
  -DOPENSSL_CRYPTO_LIBRARY="$BUNDLE/libcrypto.so.1.1"
cmake --build "$WORK/native" --parallel 2
ctest --test-dir "$WORK/native" --output-on-failure

python3 -B "$WORK/evidence/assemble.py" "$FIDX" \
  d71ab3bf6763f1eb18bd7c3f67d8ad6fcbd6f6b8 "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The assembler keeps 0010's materializing writer and original oracle.
It takes exact page-end handling, the indexed replay path, and lazy
page-map handling from the measured revision. Use the reader matching
the newly built layout rather than reusing a 0010 sidecar.

Use absolute paths. `ORIGINAL_RUN` holds the accepted `build-final.json`,
`run-accepted.json`, and `input/{01,02,03}`. `PARQUET_ROOT` holds all three
captures, and `BFI_REPLAY` is the accepted executable. `WORK/campaign` must
not exist before running.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/entropy-ribbon-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-interleaved.py" "$WORK/campaign" \
  "$WORK/measured-source/workload.cc" "$WORK/campaign/physical-columns.json" \
  > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/compare-interleaved.py" \
  "$OLD" "$PRIOR" "$WORK/campaign" "$WORK/results.json"
```

Run the readbacks after timing. The audit compares `BUCKETS` directly with
the recorded Parquet page ends and groups maximal flagged cohorts by their
encoded width, block count and seed. To regenerate the public result,
substitute `WORK/evidence` for `WORK/campaign` in the last command.
