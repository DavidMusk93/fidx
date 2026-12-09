---
doc_id: fidx-dual-fuse-v3-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - dual-fuse-v3-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the Exact-60 Dual Fuse and BFI5 run

Check out FIDX `0b632d23994a45d1513804918a562eedf46c2630`. Obtain the original
three Parquet files, query/oracle directories, pinned Tide Arrow/Parquet 8
SDK, and accepted BFI5/scan executable and receipts from
[the 0006 reproduction guide](../dual-fuse-v2-vs-bfi5/reproduce.md).
Use the exact captured bytes rather than resampling the queries.

Verify `SHA256SUMS` and extract `evidence.tar.gz` into external scratch
`WORK`. Set `FIDX` to the pinned checkout, `SDK` to the SDK include tree
and unversioned Arrow/Parquet library links, and `BUNDLE` to the pinned
Tide runtime libraries and ELF loader. The run used GCC/G++ 8.3.0,
CMake 3.28.3 and Python 3.12; the separate footer readback used PyArrow 20.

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
  0b632d23994a45d1513804918a562eedf46c2630 "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The generated replay source is byte-identical to 0006. It links the new
archive while retaining 0006's materializing build path, query parser,
section inspection and timed range replay. Build the V3 sidecars from
Parquet and use the matching V3 reader; the shared header version does not
describe the secondary slot width. `ORIGINAL_RUN` contains the
original accepted BFI5 build/run receipts and `input/{01,02,03}`.
`PARQUET_ROOT` contains the captures and `BFI_REPLAY` is the original
executable. Supply absolute paths and a new `WORK/campaign` directory name.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/dual-fuse-v2-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-v3.py" "$WORK/campaign" \
  "$WORK/measured-source/workload.cc" "$WORK/campaign/physical-columns.json" \
  > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/uri-occupancy.py" \
  "$ORIGINAL_RUN/input" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/uri-occupancy.json"
python3 -B "$WORK/evidence/summarize.py" "$OLD" "$WORK/campaign" "$WORK/raw-results.json"
python3 -B "$WORK/evidence/compare-v3.py" \
  "$WORK/raw-results.json" "$WORK/campaign" "$PRIOR" "$OLD" "$WORK/results.json"
```

Run the post-run checks after timing so they cannot compete for CPU or disk.
To regenerate public results without private inputs, substitute the
extracted `WORK/evidence` directory for `WORK/campaign` in the final two
commands. The archived journal, readback, occupancy and rebuild proof
contain no original values. `source-provenance.json` binds the archive and
0006 comparison to the accepted execution.
