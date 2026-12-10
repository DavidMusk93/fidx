---
doc_id: fidx-two-tier-prefix-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - two-tier-prefix-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0021 comparison

Check out `342793e79cc7f991c83004e3239f7b36aef4798f`. Use the same
Parquet, workloads, exact oracle, toolchain, Tide Arrow/Parquet 8
SDK, native BFI5 executable and pinned runtime as
[0020](../tail-rg-stripes-vs-bfi5/reproduce.md). Verify `SHA256SUMS`
and extract `evidence.tar.gz` into a private scratch directory
`WORK`. Use Python 3.12 and PyArrow 20.

Follow the native build and assembled adapter instructions linked
from 0020, passing the 0021 revision to `assemble.py`. The adapter
source is unchanged. Build a fresh library and run all five CTests.
The on-disk RIBBON1 order changed, so the benchmark builds fresh FIDX
and BFI5 sidecars. The FIDX version field alone cannot tell the two
layouts apart.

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
python3 -B evidence/readback-two-tier.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
```

The trace uses `strace` with path filtering and FD path decoding.
It checks cold and warm Q2, Q5, Q8, Q9 and Q11 on all three files.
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
PRIOR="$FIDX/docs/reports/2026-12-10/tail-rg-stripes-vs-bfi5"
python3 -B "$WORK/evidence/compare-two-tier.py" "$OLD" "$PRIOR" "$RUN" \
  "$WORK/results.json"
```
