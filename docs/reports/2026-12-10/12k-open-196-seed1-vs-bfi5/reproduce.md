---
doc_id: fidx-12k-open-196-seed1-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - 12k-open-196-seed1-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0024 comparison

Check out `93e73e710c8e8f7fd87adee9f9e5f51ff142bc63`. Use the same
Parquet, workloads, exact oracle, toolchain, Tide Arrow/Parquet 8
SDK, native BFI5 executable and pinned runtime as
[0023](../prefix-buckets-16k-vs-bfi5/reproduce.md). Verify `SHA256SUMS`
and extract `evidence.tar.gz` into a private scratch directory
`WORK`. Use Python 3.12 and PyArrow 20.

Follow the native build and assembled adapter instructions linked
from 0023, passing the 0024 revision to `assemble.py`. The adapter
source is unchanged. Build a fresh library and run all five CTests.
BUCKETS remains ahead of RIBBON1. Both arms build fresh sidecars;
the FIDX codec dimensions and initial read length changed.

On the physical host, `INPUTS` contains `baseline/`, `original/`,
`parquet/`, `bundle/` and native `bin/replay`. Stage the timed
`fidx-four-column-replay`, `evidence/` and `measured-source/workload.cc`
in `WORK`. Verify the executable hashes against `source-provenance.json`.
Start with no `campaign/` or `trace-raw/`:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"

# Run these checks only after the timed campaign has finished.
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-prefix-buckets.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
```

The trace uses `strace` with path filtering and FD path decoding.
It checks cold and warm Q2, Q3, Q5, Q6, Q8, Q9 and Q11 on all three files.
Return the five receipts from `campaign/` and `benchmark-host.json`
to the SDK host in a single `RUN` directory. Raw traces, private
inputs and sidecars stay in private scratch.

Add the CTest log with the local path headers removed to `RUN`.
Set `FIDX` to the checkout, `SDK` to the SDK directory and `BUNDLE`
to the pinned runtime library directory:

```bash
cd "$WORK"
python3 -B evidence/audit-symbols.py "$WORK" > "$RUN/symbol-audit.json"
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" "$RUN" > "$RUN/rebuild-proof.json" 2> rebuild.log
```

To rederive the published JSON without private inputs, use the
extracted `evidence` directory as `RUN`. For a new run, use the
new receipts:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-10/prefix-buckets-16k-vs-bfi5"
python3 -B "$WORK/evidence/compare-12k-open.py" "$OLD" "$PRIOR" "$RUN" \
  "$WORK/results.json"
```
