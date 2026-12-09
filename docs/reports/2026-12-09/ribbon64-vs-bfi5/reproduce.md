---
doc_id: fidx-ribbon64-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - ribbon64-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the Ribbon64 and BFI5 comparison

Check out FIDX `977ab20a69163f32acce238095a1506284438765`. Obtain the
three captured Parquet files, original workloads and oracles, Tide
Arrow/Parquet 8 SDK, and accepted native BFI5 executable and receipts
described in [the 0007 reproduction guide](../dual-fuse-v3-vs-bfi5/reproduce.md).
Do not generate new query representatives.

Check `SHA256SUMS` and extract `evidence.tar.gz` into scratch `WORK`
outside the checkout. Set `FIDX` to the pinned checkout, `SDK` to the
SDK directory with headers and the unversioned Arrow/Parquet links, and
`BUNDLE` to the Tide runtime libraries and its ELF loader. Use GCC/G++
8.3.0, CMake 3.28.3 and Python 3.12 with PyArrow 20 for footer readback.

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
  977ab20a69163f32acce238095a1506284438765 "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The CMake build enables `-mpopcnt` on x86-64 and the measured adapter
links that library. Its generated source is byte-identical to 0007.
The only runner source difference renames section IDs 3 and 4 in its
receipts. Build new sidecars from Parquet and use the matching reader;
both layouts use header version 1, but their payloads are different.

Use absolute paths. `ORIGINAL_RUN` contains the original `build-final.json`,
`run-accepted.json`, and `input/{01,02,03}` directories. `PARQUET_ROOT`
contains the three captures; `BFI_REPLAY` is the original accepted executable.
The `WORK/campaign` directory must not already exist.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/dual-fuse-v3-vs-bfi5"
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
python3 -B "$WORK/evidence/uri-occupancy.py" \
  "$ORIGINAL_RUN/input" "$WORK/campaign/verification.json" \
  > "$WORK/campaign/uri-occupancy.json"
python3 -B "$WORK/evidence/summarize.py" "$OLD" "$WORK/campaign" "$WORK/raw-results.json"
python3 -B "$WORK/evidence/compare-ribbon.py" \
  "$WORK/raw-results.json" "$WORK/campaign" "$PRIOR" "$OLD" "$WORK/results.json"
```

Run the readbacks after the timed campaign to avoid competing for CPU and
disk. To regenerate results from published evidence alone, replace
`WORK/campaign` with the extracted `WORK/evidence` directory in the last
two commands. That directory contains all accepted records and receipts,
but no Parquet data, query literals, or binary sidecars.
