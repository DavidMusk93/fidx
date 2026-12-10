---
doc_id: fidx-nextgen-all4-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0028
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0028 comparison

Check out `af38719850ad10f4e1e7a496f520d3ccc4c949c0` as `FIDX`. Verify
`SHA256SUMS` and extract `evidence.tar.gz` into private scratch as `WORK`.
Use Python 3.12 with PyArrow 20, GCC/G++ 8.3, and the same three Parquet
captures, workloads, BFI5 v2 native executable, Tide Arrow/Parquet SDK
and pinned loader from the [0026 reproduction instructions](../512-stripes-1036-ov-vs-bfi5/reproduce.md).
Set `SDK` to the Tide Arrow/Parquet SDK, `BUNDLE` to the pinned libraries,
and `FIDX` to the exact checkout. Build with the stock adapter:

```bash
python3 -B "$WORK/evidence/assemble.py" "$FIDX" af38719 "$WORK/adapter"
cmake -S "$FIDX" -B "$WORK/native" -DCMAKE_BUILD_TYPE=Release \
  -DFIDX_PARQUET_REPLAY=ON -DFIDX_ARROW_SDK="$SDK" -DCMAKE_CXX_FLAGS=-DFIDX_TIDE_ARROW8 \
  "-DOPENSSL_INCLUDE_DIR=$SDK/include" "-DOPENSSL_CRYPTO_LIBRARY=$BUNDLE/libcrypto.so.1.1"
cmake --build "$WORK/native" --target fidx --parallel 2
g++ -std=c++17 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
  -DFIDX_TIDE_ARROW8 -isystem "$SDK/include" -I "$FIDX/include" \
  "$WORK/adapter/replay.cc" "$WORK/adapter/workload.cc" "$WORK/native/libfidx.a" \
  "$BUNDLE/libparquet.so.800" "$BUNDLE/libarrow.so.800" "$BUNDLE/libcrypto.so.1.1" \
  -Wl,-rpath-link,"$BUNDLE" -o "$WORK/fidx-four-column-replay"
```

Compare the output hashes in [source provenance](source-provenance.json).

Run strict `make test`, `make build/libfidx.so`, five CTests in a
separate Release build configured with `-DCMAKE_C_FLAGS=-Werror`, and
`node tools/explorer/test_parser.mjs`. Save the test receipts.

On the physical host, with a fresh `campaign/` path, run:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
python3 -B evidence/profile-build.py "$WORK" "$INPUTS"
python3 -B evidence/trace-thread-creation.py "$WORK" "$INPUTS" > thread-trace.json
```

The harness counts the new directory entries and distinguishes PAGE_MAP
stored bytes from the raw page-directory size. The assertion that the
native reader matches the exact ordered-row oracle, the pinned inputs,
and all timing boundaries are unchanged.

Outside the timed window, use `native-explorer-reference.py` and
`check-explorer-0028.mjs` with the same three `SOURCE-2.fidx` files and
workloads, following 0026's Explorer commands. The verifier independently
recalculates Tier 2 offsets, checks both fingerprint and block windows,
and compares exact ranges from native against Explorer. If using rebuilds,
the report scorer requires the same SHA-256 hashes as the physical files.

For the independent format checks, `audit-layout-0028.py` takes four
arguments: the directory with the three 0028 files and their native
`SOURCE-build.json` records, the directory of matching 0026 files,
the directory of solver receipts (`SOURCE.tsv`) and the JSON output of
`domain-counts.py`. `run-solve-receipts.sh` documents the link-only
build and its byte-identity check. The wrapper counts solves and bump
records without emitting keys. The report's row check used
`check-bump-routing.py` to select inconsistent tables, and
`confirm-bump-rows.py` to compare native ranges against the associated
Parquet rows. All resulting receipts are key-free.

To reaggregate without private inputs, use the extracted `evidence/`
directory as `RUN` and extract `VECTOR` from the
[vector writer archive](../vector-ribbon-backsub-vs-bfi5/evidence.tar.gz).
`VECTOR` points to its `verification.json` directory.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-10/512-stripes-1036-ov-vs-bfi5"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-candidate.py" "$VECTOR" "$RUN/matrix.json" \
  "$RUN" --control-label vector > "$RUN/scored.json"
python3 -B "$RUN/score-0028.py" "$RUN" "$PRIOR" > "$WORK/results.json"
python3 -B "$RUN/render-0028.py" "$WORK/results.json" > "$WORK/report.md"
```
