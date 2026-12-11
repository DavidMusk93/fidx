---
doc_id: fidx-phase-scoped-buddy-final-bfi5-reproduce-2026-12-11
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0038
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0038 comparison

Use exact FIDX checkout `664a1ccf7198517fa8c803613464b509da3b7b39`,
the three content-hashed captures and their row oracles, and the pinned
Tide Arrow 8 SDK and BFI5 v2 replay from the
[0028 runbook](../../2026-12-10/nextgen-all4-vs-bfi5/reproduce.md).
Use Debian GCC/G++ 8.3.0-6. Set `FIDX` to that checkout, `WORK` to fresh
private scratch with the archive extracted, `SDK` to the SDK parent,
and `BUNDLE` to the pinned library directory on the build host.
The Python commands require Python 3.11 or newer.

```bash
RUN="$WORK/evidence"
python3 -B "$RUN/assemble.py" "$FIDX" 664a1cc "$WORK/measured-source"
cmake -S "$FIDX" -B "$WORK/native" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=/usr/bin/gcc-8 -DCMAKE_C_FLAGS=-Werror
cmake --build "$WORK/native" --parallel 2
ar t "$WORK/native/libfidx.a"
ctest --test-dir "$WORK/native" --output-on-failure
bash "$RUN/link-stock.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$WORK/fidx-four-column-replay"
make -C "$FIDX" CC=gcc-8 clean
make -C "$FIDX" CC=gcc-8 test build/libfidx.so
node "$FIDX/tools/explorer/test_parser.mjs"
```

The compiled `libfidx.a` must contain `arena.c.o`. Compare the
generated adapter source hashes with all four published controls. The
adapter and measured C sources require no edits. Run the optional
FIL-C DST check in a separate exact checkout; it does not supply the
timed executable or the native range oracle.

On the physical benchmark host, set `INPUTS` to the pinned physical
input root and copy over the replay executable and evidence scripts.
On that host use a fresh `WORK` directory and set `OLD_0033`, `OLD_0034`,
`OLD_0036`, and `OLD_0037` to the corresponding physical work directories, each
with its `campaign/` sidecars.

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
python3 -B evidence/compare-wires-0038.py campaign "$OLD_0033/campaign" \
  "$OLD_0034/campaign" "$OLD_0036/campaign" "$OLD_0037/campaign" > campaign/physical-wire-compare.json
```

Take build wall time and `ru_maxrss` from the process that generates
each fresh sidecar. The stock elapsed timer ends before file
verification and supplies the gate that is comparable to the earlier
reports. The separate full process timer includes verification. A trial
sums three source times. The report presents the median of those sums
and the maximum per-process peak RSS, which is not additive. The 0034
RSS control is the supplemental same-host run published with 0036.
Report the stock decode and encode counters and the remaining time
per trial. That residual includes publish, which has no separate timer.

The separate trace covers all 12 query representatives and binds each
indexed lifetime to the accepted journal. `trace-geometry.py` labels
preads using the previously audited layout and the independent Explorer
stripe windows. For Q2, the scorer checks the observed GLOBAL span
against three blocks of `(row_groups + 9) * 8` bytes each. An inline probe
has no follow-up read; this corpus's Q2 keys all required a follow-up.

Run `native-explorer-reference.py` and `check-explorer-0029.mjs`
against the physical files or against locally rebuilt representatives
whose hashes match them. For the exhaustive BUMP audits, follow the
[0029 runbook](../../2026-12-10/lossless-burr-12k-vs-bfi5/reproduce.md)
with the 0038 strict GCC shared library, the known 0033 wire layout,
and the regression fixtures from 0028. Run `check-audit-captures.py`
with the audit capture directory and the accepted `verification.json`.
Only the key-free receipts belong in the report.

To regenerate the published report without private inputs, use another
fresh scratch directory `WORK`, the published directory `DIR`, and
`FIDX` at any checkout containing the measured Git object and reports
from 0033, 0034, 0036, and 0037:

```bash
(cd "$DIR" && sha256sum -c SHA256SUMS)
tar -xzf "$DIR/evidence.tar.gz" -C "$WORK"
RUN="$WORK/evidence"
python3 -B "$RUN/summarize.py" "$FIDX/docs/reports/2026-12-08/bfi5-four-column" \
  "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-0038.py" "$RUN" "$FIDX" > "$WORK/results.json"
python3 -B "$RUN/render-0038.py" "$WORK/results.json" > "$WORK/report.md"
cmp "$WORK/results.json" "$DIR/results.json"
cmp "$WORK/report.md" "$DIR/report.md"
python3 -B "$RUN/verify-provenance.py" "$DIR" "$RUN" "$FIDX"
```
