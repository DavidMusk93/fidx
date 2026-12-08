---
doc_id: fidx-dual-fuse-v2-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - dual-fuse-v2-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 4-wise Dual Fuse and BFI5 run

Use FIDX `8b4cee1df08dfe26f430d7dff93787ac9991c26c` and the exact three
Parquet files, original workload directories, native BFI executable and
Tide Arrow/Parquet 8 SDK from [0005](../../2026-12-08/dual-fuse-vs-bfi5/reproduce.md).
The timing scripts `assemble.py` and `run.py` are byte-identical to 0005.
The generated C++ sources are also byte-identical. The only measured
executable rebuilt from new implementation source is the FIDX arm; the
original BFI5 and full-scan executable and DSO closure are unchanged.

Verify `SHA256SUMS` and extract `evidence.tar.gz` into external scratch
`WORK`. Set `FIDX` to the pinned checkout, `SDK` to the directory with the
unversioned `libarrow.so` and `libparquet.so` links and SDK include tree,
and `BUNDLE` to the pinned Tide shared libraries and ELF loader.
Use Python 3.12 with PyArrow 20 for the independent footer readback, CMake
3.28.3, and GCC/G++ 8.3.0.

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
  8b4cee1df08dfe26f430d7dff93787ac9991c26c "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

`ORIGINAL_RUN` must contain the accepted BFI5 build and run receipts and
the original `input/{01,02,03}` subdirectories. `PARQUET_ROOT` holds the
three captured projections and `BFI_REPLAY` is the original exact executable.
Use absolute paths. `WORK/campaign` must not already exist.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-08/dual-fuse-vs-bfi5"
python3 -B "$WORK/evidence/run.py" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"

bash "$WORK/evidence/rebuild.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > "$WORK/campaign/rebuild-proof.json" 2> "$WORK/rebuild.log"
python3 -B "$WORK/evidence/inspect-corpus.py" \
  "$PARQUET_ROOT" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/physical-columns.json"
python3 -B "$WORK/evidence/readback-v2.py" \
  "$WORK/campaign" "$WORK/measured-source/workload.cc" \
  "$WORK/campaign/physical-columns.json" > "$WORK/campaign/sidecar-readback.json"
python3 -B "$WORK/evidence/uri-occupancy.py" \
  "$ORIGINAL_RUN/input" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/uri-occupancy.json"
python3 -B "$WORK/evidence/summarize.py" "$OLD" "$WORK/campaign" "$WORK/raw-results.json"
python3 -B "$WORK/evidence/compare-v2.py" \
  "$WORK/raw-results.json" "$WORK/campaign" "$PRIOR" "$WORK/results.json"
```

The generation timer ends before native file verification, section reads,
post-run footer and hash checks, and independent readback. Live file sync,
rename, and parent directory sync are in the FIDX build timer; the native
BFI5 writer closes the file without equivalent syncs.

You can regenerate the report's JSON results without private input data:
pass the extracted `WORK/evidence` directory in place of `WORK/campaign`
to `summarize.py` and `compare-v2.py`. It contains the accepted journal,
linked receipts, per-column accounting and rebuild proof. Section bytes are
actual file extents; column bytes are derived from descriptors and PMAP
records and independently reconciled to those extents.
