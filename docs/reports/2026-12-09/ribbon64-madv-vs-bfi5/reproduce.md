---
doc_id: fidx-ribbon64-madv-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - ribbon64-madv-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce Ribbon64 paging advice versus BFI5

Use FIDX `f266bcdf1445aa509599a184cb11ba4bd9c7d35e` and the pinned
Tide Arrow/Parquet 8 SDK, original Parquet captures and workloads, and
native BFI5 executable and receipts from
[0008](../ribbon64-vs-bfi5/reproduce.md). The 0009 run used Linux with 4 KiB
pages. The original oracle and query literals must be reused as-is.

Verify `SHA256SUMS` and extract `evidence.tar.gz` into fresh external
scratch `WORK`. Set `FIDX` to the pinned checkout, `SDK` to the SDK
directory with headers and unversioned Arrow/Parquet library links,
and `BUNDLE` to the pinned Tide runtime libraries and loader.
Use GCC/G++ 8.3.0, CMake 3.28.3, and Python 3.12 with PyArrow 20
for the Parquet footer readback.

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
  f266bcdf1445aa509599a184cb11ba4bd9c7d35e "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The assembler takes the new `indexed()` implementation from the checkout;
the materializing build code and workload are unchanged. Use absolute
paths for `ORIGINAL_RUN` (original `build-final.json`, `run-accepted.json`,
and `input/{01,02,03}`), `PARQUET_ROOT` (the three captures), and
`BFI_REPLAY` (the recorded original executable). `WORK/campaign` must
not exist before the run.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/ribbon64-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-ribbon.py" "$WORK/campaign" \
  "$WORK/measured-source/workload.cc" "$WORK/campaign/physical-columns.json" \
  > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/compare-madv.py" \
  "$OLD" "$PRIOR" "$WORK/campaign" "$WORK/results.json"
```

Run the readbacks after the timed campaign. The comparison independently
validates the full trial matrix, and requires every rebuilt FIDX sidecar
to match its 0008 file hash and section/column accounting. To reproduce the
public results without private files, substitute the extracted
`WORK/evidence` directory for `WORK/campaign` in the final command.
