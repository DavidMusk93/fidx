---
doc_id: fidx-warm-regression-fix-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0033
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0033 comparison

Use exact checkout `7792901ba5636836d36b984c98993864a81d29da`, Debian GCC/G++
8.3.0-6, and the content-hashed Parquet captures, workloads, BFI5 v2 replay,
Tide Arrow 8 SDK, and pinned loader from the
[0028 runbook](../nextgen-all4-vs-bfi5/reproduce.md).
Set `FIDX` to the checkout, `WORK` to a private work directory with
`evidence.tar.gz` extracted, `INPUTS` to the physical input root,
`SDK` to the headers' parent, and `BUNDLE` to the SDK host's pinned runtime
library directory. Use Python 3.12.

```bash
RUN="$WORK/evidence"
python3 -B "$RUN/assemble.py" "$FIDX" 7792901 "$WORK/measured-source"
cmake -S "$FIDX" -B "$WORK/native" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=/usr/bin/gcc-8 -DCMAKE_C_FLAGS=-Werror
cmake --build "$WORK/native" --parallel 2
ctest --test-dir "$WORK/native" --output-on-failure
bash "$RUN/link-stock.sh" "$FIDX" "$WORK" "$SDK" "$BUNDLE" \
  "$WORK/fidx-four-column-replay"
make -C "$FIDX" CC=gcc-8 clean
make -C "$FIDX" CC=gcc-8 test build/libfidx.so
node "$FIDX/tools/explorer/test_parser.mjs"
gcc-8 -std=c11 -O2 -Werror -I "$FIDX/include" "$RUN/identity-probe.c" \
  "$WORK/native/libfidx.a" -lm -o "$WORK/identity-probe"
```

The generated sources must hash exactly as in 0030. The archive records
the exact timed executable's hash and the stripped image hash for comparing
strict rebuilds, since local compiler symbol suffixes can differ.
The stock adapter hashes its Arrow buffer through OpenSSL. It does not
call `fidx_parquet_identity()` in the timed path.

Copy the timed executable and evidence scripts to the physical host.
Use an empty campaign directory and the CPU 8 observer and runner from
the 0028 runbook. For the additional traces, the physical `INPUTS/bundle`
directory contains the pinned loader and libraries directly.

```bash
cd "$WORK"
python3 -B evidence/run-on-host.py "$WORK/evidence" "$WORK/benchmark-host.json" \
  "$INPUTS/baseline" "$INPUTS/original" "$INPUTS/parquet" "$INPUTS/bundle" \
  "$WORK/fidx-four-column-replay" "$INPUTS/bin/replay" "$WORK/campaign"
python3 -B evidence/trace-sidecar.py "$WORK" "$INPUTS" > campaign/sidecar-trace.json
python3 -B evidence/verify-native-sha.py "$WORK/identity-probe" \
  "$RUN/check-physical-dispatch.sh" "$INPUTS/parquet" > physical-native-sha.json
bash evidence/build-software-controls.sh "$WORK/fidx-four-column-replay" \
  "$INPUTS/bundle" "$INPUTS/parquet" "$INPUTS/original/input" "$WORK/scalar-builds"
python3 -B evidence/compare-scalar-wire.py campaign scalar-builds > scalar-wire.json
```

Run the diagnostics after timing. The native SHA probe exercises automatic
CPUID dispatch, then uses GDB to force the existing scalar branch without
changing C sources or the timed executable. The nine stock software builds
provide a separate full sidecar comparison.

For byte geometry, run `layout-0033.py` with the current and 0029 campaign
directories and `layout.json` from the 0029 evidence. Run
`native-explorer-reference.py` followed by `check-explorer-0029.mjs`
with the current campaign, pinned workloads and the strict `libfidx.so`.
These checks may use local rebuilds if their hashes match the physical files.
For the exhaustive BUMP checks, follow the
[0029 runbook](../lossless-burr-12k-vs-bfi5/reproduce.md), using the
0033 layout and shared library for the current arm. Keep fixture keys and
ordered rows in private scratch; publish only checksums and aggregate receipts.

To regenerate the report without the captures or executables, set `DIR`
to this report directory, `FIDX` to the repository, and `WORK` to new scratch:

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
HIST="$FIDX/docs/reports/2026-12-10"
mkdir -p "$WORK/current" "$WORK/0029" "$WORK/0030" "$WORK/0031"
(cd "$DIR" && sha256sum -c SHA256SUMS)
for pair in \
  "0029:lossless-burr-12k-vs-bfi5" \
  "0030:zero-fallback-lean-open-vs-bfi5" \
  "0031:shani-identity-vs-bfi5"; do
  tag="${pair%%:*}"
  folder="$HIST/${pair#*:}"
  (cd "$folder" && sha256sum -c SHA256SUMS)
  tar -xzf "$folder/evidence.tar.gz" -C "$WORK/$tag"
done
tar -xzf "$DIR/evidence.tar.gz" -C "$WORK/current"
RUN="$WORK/current/evidence"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-0033.py" "$RUN" "$WORK/0029/evidence" \
  "$WORK/0030/evidence" "$WORK/0031/evidence" > "$WORK/results.json"
python3 -B "$RUN/render-0033.py" "$WORK/results.json" > "$WORK/report.md"
cmp "$WORK/results.json" "$DIR/results.json"
cmp "$WORK/report.md" "$DIR/report.md"
```
