---
doc_id: fidx-lossless-burr-12k-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0029
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0029 comparison

Check out `b1b4df6859ea5be58c66167c97c7d9c36a76a7bd`. Verify
`SHA256SUMS` and extract `evidence.tar.gz` into private scratch.
Use the same build, platform, pristine content-hashed Parquet
captures, BFI5 v2 executable and pinned libraries specified by the
[0028 runbook](../nextgen-all4-vs-bfi5/reproduce.md). Use `b1b4df6`
with `assemble.py` and build a fresh native library. Verify its
hashes against [source provenance](source-provenance.json).

Repeat the runbook's strict GCC 8, CTest, shared library, and Explorer
tests. On the physical CPU 8 host use the same unmodified 0028
runner, fresh files, alternating arm order, and separate trace and
profile runs. The timed adapter and ordered-row oracle are unchanged.

For the format checks, use `audit-layout-0029.py` with the same
arguments as 0028's layout audit: three current sidecars and their
native build records, three 0026 files containing the raw page maps,
the current solver logs, and the current domain cardinality receipt.
The 256-stripe check validates the offset of every plane segment.
The diagnostic solver build must reproduce the measured file hashes.

Run the 588 ordinary Explorer comparisons using
`native-explorer-reference.py` and `check-explorer-0029.mjs`. For
complete BUMP coverage, use the strict C library and both current
and 0028 audited files. The Python script emits a **private** fixture
with raw values and rows; only the JSON totals from Node belong in
the report archive:

```bash
python3 -B "$EVIDENCE/audit-all-bump.py" "$FILES" "$CAPTURES" "$LAYOUT" \
  "$FIDX/build/libfidx.so" "$FILES_0028" "$LAYOUT_0028" "$BUMP_FAILURES_0028" \
  > "$WORK/bump-private.json"
node "$EVIDENCE/check-all-bump.mjs" "$FIDX/tools/explorer/js/core.js" \
  "$FILES" "$WORK/bump-private.json" > "$RUN/bump-audit.json"
python3 -B "$EVIDENCE/audit-bump-filewide.py" "$FILES" "$CAPTURES" \
  "$WORK/bump-private.json" "$FIDX/build/libfidx.so" > "$WORK/filewide-private.json"
node "$EVIDENCE/check-bump-filewide.mjs" "$FIDX/tools/explorer/js/core.js" \
  "$FILES" "$WORK/filewide-private.json" > "$RUN/bump-filewide.json"
```

`BUMP_FAILURES_0028` is `bump-native-confirmation.json` from the
0028 evidence archive. The two private fixtures, raw Parquet,
sidecars and detailed syscall traces stay outside published artifacts.
Set `umask 077` before generating those fixtures.
Use `check-bump-routing.py FILES LAYOUT` to count keys in the current
sidecars whose primary Ribbon fingerprint matches with the wrong tag.

To recalculate the report without private inputs, use its extracted
`evidence/` directory as `RUN`. Extract `VECTOR` from the
[vector writer archive](../vector-ribbon-backsub-vs-bfi5/evidence.tar.gz)
and point it at the directory containing `verification.json`.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
DATES="$FIDX/docs/reports/2026-12-10"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-candidate.py" "$VECTOR" "$RUN/matrix.json" \
  "$RUN" --control-label vector > "$RUN/scored.json"
python3 -B "$RUN/score-0029.py" "$RUN" "$DATES/nextgen-all4-vs-bfi5" \
  "$DATES/512-stripes-1036-ov-vs-bfi5" > "$WORK/results.json"
python3 -B "$RUN/render-0029.py" "$WORK/results.json" > "$WORK/report.md"
```
