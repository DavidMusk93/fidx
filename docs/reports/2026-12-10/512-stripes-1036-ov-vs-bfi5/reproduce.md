---
doc_id: fidx-512-stripes-1036-ov-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0026
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0026 comparison

Verify `SHA256SUMS` and extract `evidence.tar.gz` into private scratch as
`WORK`. Check out `399ea69affcfc219ac045f0c23f1100de5cd88e6` as `FIDX`.
Use Python 3.12 with PyArrow 20, GCC/G++ 8.3, and the Parquet inputs, BFI5 v2
executable, Tide Arrow/Parquet 8 SDK, and pinned runtime from the
[0025 reproduction instructions](../seed-invariant-starts-vs-bfi5/reproduce.md).
The frozen adapter is unchanged. Build the native library and assemble the
adapter from `399ea69` with `evidence/assemble.py`; compare the adapter and
output hashes against [source provenance](source-provenance.json).

Use `make test` and `make build/libfidx.so` with GCC 8 in the checkout.
Configure a separate Release CMake build with `-DCMAKE_C_FLAGS=-Werror`
and run `ctest --test-dir BUILD --output-on-failure`. Run
`node tools/explorer/test_parser.mjs` from `FIDX`.

On the physical host, stage the pinned `INPUTS` directories (`baseline/`,
`original/`, `parquet/`, `bundle/`, `bin/`) and the measured FIDX executable.
The scored replay starts with no `campaign/` or `trace-raw/` directories:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
python3 -B evidence/profile-build.py "$WORK" "$INPUTS"
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/audit-layout.py 512 campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
```

The layout audit verifies the file hashes, section accounting, guards,
bucket boundaries and all 512 stripe extents on the nine fresh FIDX
sidecars. The separate `strace` pass does not affect the timed medians.

On the SDK host, use the strict shared library and three sidecars from
trial 3 (or byte-identical rebuilds) to get the native range reference,
then compare it with Explorer. These scripts publish no query keys.

```bash
python3 -B "$WORK/evidence/native-explorer-reference.py" \
  "$FIDX/build/libfidx.so" "$RUN" "$INPUTS/original/input" "$WORK/native-ranges.json"
node "$WORK/evidence/check-explorer-512.mjs" "$FIDX/tools/explorer/js/core.js" \
  "$RUN" "$INPUTS/original/input" "$WORK/native-ranges.json" > "$RUN/explorer-real.json"
```

For report reaggregation without private inputs, use the extracted
`evidence/` directory as `RUN`. The extraction contains the physical
journal and receipts. Extract `PRIOR` from the [0025 evidence archive](../seed-invariant-starts-vs-bfi5/evidence.tar.gz)
and `VECTOR` from the [vector writer archive](../vector-ribbon-backsub-vs-bfi5/evidence.tar.gz).
`PRIOR` and `VECTOR` each point to the directory holding `verification.json`.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
python3 -B "$WORK/evidence/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$WORK/evidence/score-candidate.py" "$VECTOR" "$RUN/matrix.json" \
  "$RUN" --control-label vector > "$RUN/scored.json"
python3 -B "$WORK/evidence/audit-0026.py" "$PRIOR" "$RUN" "$RUN/explorer-real.json" \
  > "$RUN/stripe-audit.json"
python3 -B "$WORK/evidence/score-0026.py" "$RUN" "$VECTOR" > "$WORK/results.json"
python3 -B "$WORK/evidence/render-0026.py" "$WORK/results.json" > "$WORK/report.md"
```
