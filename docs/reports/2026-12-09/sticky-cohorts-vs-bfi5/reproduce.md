---
doc_id: fidx-sticky-cohorts-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - sticky-cohorts-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the sticky-cohort Ribbon comparison

Check out FIDX `314c8f677f2dbf99b447a6de0e26c1ed49147415`. Reuse the
Tide Arrow/Parquet 8 SDK, original Parquet captures, workload and oracle,
and pinned BFI5 executable and receipts from
[0012](../interleaved-exact-ribbon-vs-bfi5/reproduce.md). Verify
`SHA256SUMS` and extract `evidence.tar.gz` into fresh external scratch
`WORK`. Set `FIDX` to that checkout, `SDK` to the SDK headers and
unversioned Arrow/Parquet library links, and `BUNDLE` to the pinned
runtime libraries and ELF loader. Use GCC/G++ 8.3.0, CMake 3.28.3,
GNU `nm` and Python 3.12 with PyArrow 20 for footer inspection.

Start with fresh objects and FIDX sidecars. The old four-argument
`fidx_emit_ranges` shares a symbol name with the new six-argument
function, and the changed `RIBBON1` layout shares the old format version
number. A successful link or file CRC check is insufficient to establish
compatibility. See the [upgrade notes](report.md#upgrade-compatibility).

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
  314c8f677f2dbf99b447a6de0e26c1ed49147415 "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The assembler takes the unified emitter call from the pinned `indexed()`
routine and keeps the original materializing generation path. Use
absolute paths for `ORIGINAL_RUN` (original `build-final.json`,
`run-accepted.json`, and `input/{01,02,03}`), `PARQUET_ROOT` (the three
captures), and `BFI_REPLAY` (the recorded original executable). The
`WORK/campaign` directory must not yet exist.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/interleaved-exact-ribbon-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

python3 -B "$WORK/evidence/audit-symbols.py" "$WORK" \
  > "$WORK/campaign/symbol-audit.json"
bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-interleaved.py" "$WORK/campaign" \
  "$WORK/measured-source/workload.cc" "$WORK/campaign/physical-columns.json" \
  > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/compare-sticky.py" \
  "$OLD" "$PRIOR" "$WORK/campaign" "$WORK/results.json"
```

Keep the post-run checks outside the timing run. The byte reader derives
each run from the serialized group widths, block counts, seeds and flags.
To regenerate public results without private inputs, replace
`WORK/campaign` in the last command with `WORK/evidence`.
