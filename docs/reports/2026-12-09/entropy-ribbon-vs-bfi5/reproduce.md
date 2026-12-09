---
doc_id: fidx-entropy-ribbon-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - entropy-ribbon-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the Entropy Ribbon comparison

Check out FIDX `06e79f3ad4e898116faea20df540cae46b832e9e`. Obtain the
same Tide Arrow/Parquet 8 SDK, original Parquet captures, workload and
oracle directories, and native BFI5 executable and receipts described in
[0009](../ribbon64-madv-vs-bfi5/reproduce.md). Reuse the original queries.

Verify `SHA256SUMS` and extract `evidence.tar.gz` into new external
scratch `WORK`. Set `FIDX` to the pinned checkout, `SDK` to the directory
containing headers and unversioned Arrow/Parquet links, and `BUNDLE`
to the pinned Tide shared libraries and loader. The run used GCC/G++
8.3.0, CMake 3.28.3 and Python 3.12 with PyArrow 20 for footer inspection.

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
  06e79f3ad4e898116faea20df540cae46b832e9e "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The assembler keeps the benchmark's nullable value materialization and
selects the page hint and dictionary reuse from the pinned replay source.
Use the matching reader for newly built sidecars; sharing header version
1 with 0009 does not imply payload compatibility.

Use absolute paths for `ORIGINAL_RUN` (original `build-final.json`,
`run-accepted.json`, and `input/{01,02,03}`), `PARQUET_ROOT` (all three
captures), and `BFI_REPLAY` (the original accepted executable).
`WORK/campaign` must not exist before the run.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/ribbon64-madv-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-entropy.py" "$WORK/campaign" \
  "$WORK/measured-source/workload.cc" "$WORK/campaign/physical-columns.json" \
  > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/compare-entropy.py" \
  "$OLD" "$PRIOR" "$WORK/campaign" "$WORK/results.json"
```

Run the readbacks after timing. `readback-entropy.py` reads the encoded
width for every group in all nine sidecars and reconciles the column
totals with their section sizes. To regenerate the public result alone,
substitute `WORK/evidence` for `WORK/campaign` in the last command.
