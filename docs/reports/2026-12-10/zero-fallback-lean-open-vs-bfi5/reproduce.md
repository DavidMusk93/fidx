---
doc_id: fidx-zero-fallback-lean-open-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0030
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0030 comparison

Use Python 3.12, GCC/G++ 8.3, and the content-hashed Parquet captures,
workloads, BFI5 v2 executable, Tide Arrow/Parquet SDK, and pinned loader
from the [0028 instructions](../nextgen-all4-vs-bfi5/reproduce.md).
Check out `f139d54ffbbf9c973da1737fc00042358da1672e` and pass `f139d54`
to `assemble.py`. Build the benchmark with the unmodified adapter and
compare its hash with [source provenance](source-provenance.json).

Run strict `make test CC=gcc`, `make CC=gcc build/libfidx.so`, the five
CTest cases from a Release build with `-DCMAKE_C_FLAGS=-Werror`, and
`node tools/explorer/test_parser.mjs`. Use the physical CPU 8 runner and
separate trace, build profile and thread checks from the 0028
instructions. Use an empty campaign directory for the nine builds per
arm. Do not run diagnostics during timing.

After the campaign finishes, run `compare-physical-wires.py` with the
0029 and 0030 campaign directories. It compares actual bytes in all nine
physical file pairs and saves hashes that bind the comparison to the
build journals. Save its output as `physical-wire-compare.json`.

Outside the timed window, run `native-explorer-reference.py` and
`check-explorer-0029.mjs` against the 0030 native library and third-trial
sidecar bytes. `run-solve-receipts.sh` links the seed audit around the
unmodified library. Pass the generated adapter and the three ordinary
rebuilds as its last two arguments; it verifies output byte equality.
Save `SOURCE.tsv` as `solver-SOURCE.tsv`. Add the SHA-256 of the
diagnostic `SOURCE-2.fidx` to its `SOURCE-build.json` as
`sidecar_sha256`, then save that record as `solver-build-SOURCE.json`.
The 0030 scorer compares the diagnostic and parity sidecar hashes
with the timed files.
The original values and raw traces stay in private scratch.

For the supplementary BUMP regression audit, repeat the commands in
the [0029 runbook](../lossless-burr-12k-vs-bfi5/reproduce.md) using 0030's
native library and sidecars. Use the 0029 layout for those byte-identical
files. Save the two key-free Node receipts as `bump-audit.json` and
`bump-filewide.json`.

To recalculate the published report without private inputs, set `DIR`
to this report directory, `FIDX` to the repository containing the
published reports, and `WORK` to an empty scratch directory.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
CONTROL="$FIDX/docs/reports/2026-12-10/lossless-burr-12k-vs-bfi5"
mkdir -p "$WORK/current" "$WORK/control"
(cd "$DIR" && sha256sum -c SHA256SUMS)
(cd "$CONTROL" && sha256sum -c SHA256SUMS)
tar -xzf "$DIR/evidence.tar.gz" -C "$WORK/current"
tar -xzf "$CONTROL/evidence.tar.gz" -C "$WORK/control"
RUN="$WORK/current/evidence"
PRIOR="$WORK/control/evidence"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-candidate.py" "$PRIOR" "$RUN/matrix.json" \
  "$RUN" --control-label 0029 > "$RUN/scored.json"
python3 -B "$RUN/score-0030.py" "$RUN" "$CONTROL" "$PRIOR" \
  > "$WORK/results.json"
python3 -B "$RUN/render-0030.py" "$WORK/results.json" > "$WORK/report.md"
cmp "$WORK/results.json" "$DIR/results.json"
cmp "$WORK/report.md" "$DIR/report.md"
```

The scorer binds the 0029 layout to 0030 by SHA-256 and classifies both
raw pread receipts using those section boundaries and the independently
derived Explorer window. It verifies that a split-buffer triplet reads
three already cached block units from the same group, split between the
prefetched and lazy windows, and compares the ordered extents that remain.
