---
doc_id: fidx-pread-reader-bfi5-reproduce-2026-12-09
kind: runbook
status: archived
authority: evidence
applies_to:
  - pread-reader-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0019 comparison

Check out `f330172b6127c1654a4ef4313b30ef936dc61204`. Obtain the
same inputs, provider archives, compiler, Tide Arrow/Parquet 8 SDK,
native BFI5 control and pinned ELF runtime described in
[0018](../seed1-small-columns-vs-bfi5/reproduce.md). Verify this
directory's `SHA256SUMS` and extract `evidence.tar.gz` into a private
scratch directory `WORK`. Use Python 3.12; the physical readback
also uses PyArrow 20.

Follow the SDK host build commands in the 0018 runbook, substituting
the 0019 revision in `assemble.py`. Build the regular and diagnostic
adapters and run all five CTests. The new adapter bytes differ in
the linked library. They are bound to the recorded executable
hashes; the generated source and native BFI5 executable match 0018.

Stage the two diagnostic executables, the timed executable,
`evidence/` scripts and `measured-source/workload.cc` on a quiet
physical host in `WORK`. `INPUTS` contains the pinned `baseline/`,
`original/`, `parquet/`, `bundle/`, and `bin/replay`. The initial
`campaign/`, `telemetry-raw/` and `trace-raw/` paths must not exist.

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"

# Separate diagnostics after the acceptance matrix.
python3 -B evidence/collect-telemetry.py "$WORK" "$INPUTS"
python3 -B evidence/inspect-corpus.py "$INPUTS/parquet" campaign/verification.json \
  > campaign/physical-columns.json
python3 -B evidence/readback-hybrid.py campaign measured-source/workload.cc \
  campaign/physical-columns.json > campaign/sidecar-readback.json
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
```

The telemetry pass needs `perf stat` hardware events, FIFO control,
`raw_syscalls:sys_enter` and `perf record`. The syscall pass needs
`strace` with path filtering, FD path decoding and the Linux
`pread64` syscall name. It traces one cold and one warm replay of
Q2, Q5 and Q9 per file. Both passes check the same ordered results.
Return only the campaign journal, verification and the three
layout/trace receipts from `campaign/`, plus the host and telemetry
receipts, to the SDK host in a single directory `RUN`. Raw traces,
raw profiles, inputs and sidecars stay in private scratch.

Add `diagnostic-source.json` and the CTest log with the local path
headers removed to `RUN`. For the untimed wire compatibility check,
put a source 01 sidecar built with the 0018 binary in a separate
scratch directory as `legacy-0018.fidx`. Use the 0019 binary and the
pinned loader to replay `indexed --query 2`, `5` and `9` against it,
with the same Parquet and workload as above. Save the three
paired JSON streams as `q2.stdout`, `q5.stdout` and `q9.stdout`.
Run `evidence/wire-smoke.py` with that scratch directory, the original
Parquet path, source 01's `cases.json`, the 0019 executable and the
published 0018 `results.json`. Save its receipt as `RUN/wire-smoke.json`.

With the checkout, SDK and pinned runtime locations set as in the
0018 runbook:

```bash
cd "$WORK"
python3 -B evidence/audit-symbols.py "$WORK" > "$RUN/symbol-audit.json"
bash evidence/rebuild.sh "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$(command -v python3)" "$RUN" > "$RUN/rebuild-proof.json" 2> rebuild.log
```

To rederive the published JSON without the private inputs, use the
extracted `evidence` directory as `RUN`. For new runs use the new
receipt directory instead:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PRIOR="$FIDX/docs/reports/2026-12-09/seed1-small-columns-vs-bfi5"
python3 -B "$WORK/evidence/compare-pread.py" "$OLD" "$PRIOR" "$RUN" "$WORK/results.json"
```
