---
doc_id: fidx-ribbon128-hot-r2-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - ribbon128-hot-r2-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0015 comparison

Check out `70c67d5e9ab61d3f34ecb8916cfa3056ac1df831`. Obtain the
same captures, workload, oracle, Tide Arrow/Parquet 8 SDK, native BFI5
executable and pinned receipts as in
[0014](../zero-overhead-refinement-vs-bfi5/reproduce.md). Use GCC/G++ 8.3.0,
CMake 3.28.3, GNU `nm` and Python 3.12 with PyArrow 20.

Verify `SHA256SUMS` from the report directory and extract
`evidence.tar.gz` into an empty scratch directory `WORK`. Set absolute
paths for `FIDX` (checkout), `SDK` (headers and library links), `BUNDLE`
(pinned runtime and loader), `ORIGINAL_RUN` (original receipts and
`input/{01,02,03}`), `PARQUET_ROOT` (original captures), and `BFI_REPLAY`
(pinned native control).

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
  70c67d5e9ab61d3f34ecb8916cfa3056ac1df831 measured-source
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  measured-source/replay.cc measured-source/workload.cc native/libfidx.a \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o fidx-four-column-replay

OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/zero-overhead-refinement-vs-bfi5"
python3 -B evidence/run.py "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"
```

The adapter sources must match 0014. Both FIDX binaries must link the
0015 library, and both timed index arms must start from newly generated
sidecars. Run the independent readbacks after timing:

```bash
python3 -B evidence/audit-symbols.py "$WORK" > campaign/symbol-audit.json
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" > campaign/rebuild-proof.json 2> rebuild.log
python3 -B evidence/inspect-corpus.py "$PARQUET_ROOT" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-interleaved.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/compare-ribbon128.py "$OLD" "$PRIOR" campaign results.json
```

The readback derives the section lengths using 64-bit stored stripes,
new fingerprint and bucket widths, and one guard stripe. In the last
command, substitute `evidence` for `campaign` to regenerate public
JSON from the archive without the private inputs. Keep the original and
0014 report bundles at the indicated paths.

For the separate demo parser check, run
`node "$FIDX/tools/explorer/test_parser.mjs"` with Node.js 24.
