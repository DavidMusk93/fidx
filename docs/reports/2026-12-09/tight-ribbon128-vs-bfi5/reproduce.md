---
doc_id: fidx-tight-ribbon128-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - tight-ribbon128-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0016 comparison

Check out `beb19c0d2a757910527ce03e17b1de4dd2822c86`. Obtain the same
captures, workload, oracle, Tide Arrow/Parquet 8 SDK, native BFI5
executable and pinned receipts described in
[0015](../ribbon128-hot-r2-vs-bfi5/reproduce.md). Use GCC/G++ 8.3.0,
CMake 3.28.3, GNU `nm` and Python 3.12 with PyArrow 20.

Verify `SHA256SUMS` from the report directory and extract
`evidence.tar.gz` into empty scratch `WORK`. Set absolute paths for
`FIDX` (checkout), `SDK` (headers and library links), `BUNDLE` (pinned
runtime and loader), `ORIGINAL_RUN` (receipts and `input/{01,02,03}`),
`PARQUET_ROOT` (captures) and `BFI_REPLAY` (pinned native control).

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
  beb19c0d2a757910527ce03e17b1de4dd2822c86 measured-source
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  measured-source/replay.cc measured-source/workload.cc native/libfidx.a \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o fidx-four-column-replay

OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/ribbon128-hot-r2-vs-bfi5"
python3 -B evidence/run.py "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"
```

The adapter source must match 0015, while both FIDX executables link
the freshly built 0016 library. The runner generates sidecars for
both indexed arms. Run independent readbacks after timing:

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

The readback uses the 0015 wire layout for both revisions. It compares
exact bucket ends with the stored page map and derives cohort dimensions
from the group descriptors.

For the second host, reuse the exact binaries and pinned loader and
library bytes from the SDK host. Stage the original captures with sparse
holes preserved, the original workload and receipts, and the public
baseline's `source-provenance.json`. Use a fresh private `WORK` on the
selected host. The timing runner verifies the staged bytes before use.
Run the same command with a load observer:

```bash
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$OLD" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"
```

Run `inspect-corpus.py` and `readback-interleaved.py` where the files
reside. Move `benchmark-host.json` into the repeat's campaign receipt
directory before invoking `compare-ribbon128.py`. The independent
build and symbol receipts come from the SDK host; the replay receipt
binds them to the executable hash actually used on the second host.

To regenerate public JSON without private inputs, run the comparison
with `evidence` in place of `campaign` for the repeat and
`evidence/local` for the initial run. Keep the original and 0015
reports at the paths above.
