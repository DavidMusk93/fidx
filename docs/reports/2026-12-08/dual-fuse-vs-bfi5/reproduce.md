---
doc_id: fidx-dual-fuse-bfi5-reproduce-2026-12-08
kind: runbook
status: archived
authority: evidence
applies_to:
  - dual-fuse-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the matched Dual Fuse and BFI5 run

This procedure uses the historical study's exact data and query bytes.
Start at FIDX commit `5cd0aaa2b0c053d90ba6f84a46c217b7c51f2a58`.
The [earlier study](../bfi5-four-column/reproduce.md) explains how to obtain
the private Tide SDK and exact Parquet capture. The current archive contains
only replay tooling, measurements and key-free receipts.

Obtain the following from the original authorized run:

- The three sparse TLB Parquet captures and the original `input/01`,
  `input/02` and `input/03` directories. Each input directory must contain
  `cases.json`, `workload.bin` and `oracle.rows`. Do not resample queries.
- The pinned Arrow/Parquet 8 include tree, runtime library closure and
  `ld-linux-x86-64.so.2`, plus the unstripped native BFI5 replay executable
  from the earlier accepted CF build.
- The original `build-final.json` and `run-accepted.json`. The executable
  and loaded library hashes must match those receipts. A newly compiled BFI
  executable needs separate identity qualification if its hash differs.

Verify `SHA256SUMS` in this directory, then extract `evidence.tar.gz` into
scratch outside the checkout. In the commands below `WORK` is writable,
`FIDX` is the pinned checkout, `SDK` holds the Tide headers and unversioned
Arrow/Parquet build links, and `BUNDLE` holds the pinned runtime libraries.
The run used GCC/G++ 8.3.0, CMake 3.28.3, and Python 3.12.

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
  5cd0aaa2b0c053d90ba6f84a46c217b7c51f2a58 "$WORK/measured-source"
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/workload.cc" \
  "$WORK/native/libfidx.a" "$BUNDLE/libparquet.so.800" \
  "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

The standalone `fidx-parquet-replay` build checks the repository example
against the pinned SDK. The measured adapter links the same `libfidx.a`.
It preserves the historical materializing, four-column `h(r)` build and
copies the current range selection and refinement functions from
`bench/parquet_replay.cc`. It adds fallback-row accounting consistent with
the earlier report and section reporting after the build timer. The BFI5
and full-scan modes run from the unchanged historical executable.

Point `ORIGINAL_RUN` at the earlier private run directory, `PARQUET_ROOT` at
the three capture files, and `BFI_REPLAY` at the pinned executable. Supply
absolute paths. The output directory must not yet exist.

```bash
BASELINE="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
python3 -B "$WORK/evidence/run.py" \
  "$BASELINE" "$ORIGINAL_RUN" "$PARQUET_ROOT" "$BUNDLE" \
  "$WORK/fidx-four-column-replay" "$BFI_REPLAY" "$WORK/campaign"
python3 -B "$WORK/evidence/summarize.py" \
  "$BASELINE" "$WORK/campaign" "$WORK/results.json"
python3 -B "$WORK/evidence/verify-sidecars.py" "$WORK/campaign"
```

The driver verifies complete corpus SHA-256 against the
[published ID capture hashes](../id-entropy-fairness/entropy.json)
and exact benchmark input hashes against the original
CF run receipt. It pins CPU 8 and runs arms serially with paired order.
Fresh output files retain all three builds of each format; replay opens the
final pair, as in the original study. `fidx_verify_file`, section inspection,
and file hashing are outside generation timers. FIDX's file sync, rename,
and parent directory sync remain inside the timer; the frozen BFI5 writer
closes its file without equivalent sync calls. A successful campaign emits a
terminal `verification.json`; a partial journal alone is never a result.

The results can be re-aggregated without access to the corpus or SDK:
point `summarize.py` at the extracted `evidence` directory, which contains
`campaign.jsonl` and `verification.json`, and the committed `BASELINE`.
Retain the per-trial totals and compare the fresh BFI5 timings separately
from historical before/after timings. Cold samples use eviction advice and
warm samples reopen within the same child process.
