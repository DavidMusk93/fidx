---
doc_id: fidx-tail-rg-stripes-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - tail-rg-stripes-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0020 comparison

Check out `c375fc6161ad417fd8181ad9f45d9f5ec4dc2e0e`. Use the same
Parquet, workloads, exact oracle, toolchain, Tide Arrow/Parquet 8
SDK, native BFI5 executable and pinned runtime as
[0019](../../2026-12-09/pread-reader-vs-bfi5/reproduce.md).
Verify `SHA256SUMS` and extract `evidence.tar.gz` into a private
scratch directory `WORK`. Use Python 3.12 and PyArrow 20.

On the SDK host, follow the native build and assembled adapter
steps linked from 0019, supplying the 0020 revision to `assemble.py`.
Run all five CTests. The generated source is byte identical to
0019; the timed executable links the rebuilt library.

On the physical host, `INPUTS` contains the pinned `baseline/`,
`original/`, `parquet/`, `bundle/`, and native `bin/replay`. Copy
`fidx-four-column-replay`, `evidence/` and
`measured-source/workload.cc` to `WORK`. Verify executable hashes
against `source-provenance.json`. The `campaign/` and `trace-raw/`
paths must not already exist:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"

# Run these checks after timing is complete.
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-hybrid.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
```

The trace uses `strace` with path filtering, FD path decoding and
the Linux `pread64` syscall name. It covers both cold and warm
Q2, Q5, Q9 and Q11 on all three files. Give the five receipts from
`campaign/` and `benchmark-host.json` to the SDK host in a single
`RUN` directory. Raw traces, private inputs and sidecars stay in
private scratch.

For the untimed version 1 compatibility check, copy or rebuild
source 01's 0019 FIDX sidecar as `legacy-0019.fidx` in a separate
scratch directory. Use the 0020 binary with the pinned loader and
source 01 workload to replay `indexed` on `--query 2`, `--query 5`
and `--query 9`. Save the paired JSON streams as `q2.stdout`,
`q5.stdout` and `q9.stdout`. Run `evidence/wire-smoke.py` with the
scratch directory, source 01 Parquet path, source 01 `cases.json`,
0020 executable and published 0019 `results.json`. Save the output
as `RUN/wire-smoke.json`.

Add a copy of the CTest log without the local path headers to `RUN`.
Set `FIDX` to the checkout, `SDK` to the SDK directory and `BUNDLE`
to the pinned library directory on the SDK host:

```bash
cd "$WORK"
python3 -B evidence/audit-symbols.py "$WORK" > "$RUN/symbol-audit.json"
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" "$RUN" > "$RUN/rebuild-proof.json" 2> rebuild.log
```

To regenerate the published JSON without the private inputs, use
the extracted `evidence` directory as `RUN`. For a new campaign,
use the new receipts instead:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/pread-reader-vs-bfi5"
python3 -B "$WORK/evidence/compare-tail-rg.py" "$OLD" "$PRIOR" "$RUN" "$WORK/results.json"
```
