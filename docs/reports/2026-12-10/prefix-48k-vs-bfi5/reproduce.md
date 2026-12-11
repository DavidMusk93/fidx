---
doc_id: fidx-prefix-48k-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0034
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0034 comparison

Use exact checkout `0cc149fe2c593650b508dbf68a918c8994179b89` and the
content-hashed captures, workloads, pinned Tide Arrow 8 runtime, and BFI5
v2 replay from the [0028 runbook](../nextgen-all4-vs-bfi5/reproduce.md).
Use Debian GCC/G++ 8.3.0-6 and Python 3.12. Set `FIDX` to the checkout,
`WORK` to private scratch with the evidence archive extracted, `INPUTS`
to the physical input root, and `SDK` and `BUNDLE` to the SDK parent
and pinned library directory on the build host.

```bash
RUN="$WORK/evidence"
python3 -B "$RUN/assemble.py" "$FIDX" 0cc149f "$WORK/measured-source"
cmake -S "$FIDX" -B "$WORK/native" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=/usr/bin/gcc-8 -DCMAKE_C_FLAGS=-Werror
cmake --build "$WORK/native" --parallel 2
ctest --test-dir "$WORK/native" --output-on-failure
bash "$RUN/link-stock.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$WORK/fidx-four-column-replay"
make -C "$FIDX" CC=gcc-8 clean
make -C "$FIDX" CC=gcc-8 test build/libfidx.so
node "$FIDX/tools/explorer/test_parser.mjs"
```

The generated adapter sources must match 0033's checksums. No generated
adapter or FIDX sources require edits. An independent FIL-C DST check can
also be run in a separate exact checkout; only the GCC build supplies
the measured library, replay executable, and native parity checks.

Copy the replay and evidence scripts to the physical host. From private
scratch and with a fresh `campaign/` path, run:

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
python3 -B evidence/compare-wires.py campaign "$CAMPAIGN_0033" > physical-wire-compare.json
```

The trace records the third build pair's sidecar extents in separate,
untimed replays. `trace-geometry.py` uses the independently checked 0033
section layout and the Explorer stripe windows to label each read.
Warm Q2's `reader_open_s` is the stock adapter's timer around the reader
open loop. It includes one `fidx_column()` invocation for `domain` plus
loop and reader bookkeeping per source. The gate uses the median of the
three sums over sources.

Run `native-explorer-reference.py` and `check-explorer-0029.mjs`
against the 0034 files and the strict GCC shared library. For the
exhaustive BUMP audits, follow the
[0029 instructions](../lossless-burr-12k-vs-bfi5/reproduce.md)
using the 0033 wire layout, the 0034 GCC library, and the 0028 BUMP
regression fixtures. Byte-identical local sidecars can be used for both
audit passes. Use `check-audit-captures.py CAPTURES campaign/verification.json`
to hash the local Parquet inputs. Keep raw traces, keys, sidecars and ordered rows in private
scratch. The report is computed from the checked journal and key-free
trace, comparison, and audit receipts.

To regenerate the published report and results without private inputs,
set `DIR` to this report directory and `FIDX` to the repository.
Use a new `WORK` directory:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
PREV="$FIDX/docs/reports/2026-12-10/warm-regression-fix-vs-bfi5"
mkdir -p "$WORK/current" "$WORK/0033"
(cd "$DIR" && sha256sum -c SHA256SUMS)
(cd "$PREV" && sha256sum -c SHA256SUMS)
tar -xzf "$DIR/evidence.tar.gz" -C "$WORK/current"
tar -xzf "$PREV/evidence.tar.gz" -C "$WORK/0033"
RUN="$WORK/current/evidence"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-0034.py" "$RUN" "$WORK/0033/evidence" "$PREV" > "$WORK/results.json"
python3 -B "$RUN/render-0034.py" "$WORK/results.json" > "$WORK/report.md"
cmp "$WORK/results.json" "$DIR/results.json"
cmp "$WORK/report.md" "$DIR/report.md"
python3 -B "$RUN/verify-provenance.py" "$DIR" "$RUN" "$FIDX" "$PREV"
```
