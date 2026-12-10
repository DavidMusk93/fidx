---
doc_id: fidx-shani-identity-bfi5-reproduce-2026-12-10
kind: runbook
status: archived
authority: evidence
applies_to:
  - feedback-0031
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - evidence.tar.gz
---

# Reproduce the 0031 comparison

Use exact commit `90d1de6cef23ebaaec9c9ea07f635da959cab56f` and the
content-hashed captures, workloads, BFI5 v2 binary, and Tide Arrow/Parquet
runtime from the [0028 runbook](../nextgen-all4-vs-bfi5/reproduce.md).
Use Python 3.12 and the same CPU 8 runner with a fresh campaign directory.

`make test CC=gcc` with stock GCC 8.3 fails at `__builtin_cpu_supports("sha")`.
To reproduce the timed binary, use [0030's GCC 8.3 Release library](../zero-fallback-lean-open-vs-bfi5/reproduce.md)
as `PRIOR/native/libfidx.a`; the only changed production translation unit is
`src/codec.c`. Compile it on GCC 12.2 using the release flags below, and
extract the CPU initializer from the same compiler's static runtime:

```bash
gcc-12 -O3 -DNDEBUG -mpopcnt -std=c11 -D_POSIX_C_SOURCE=200809L \
  -D_FILE_OFFSET_BITS=64 -Wall -Wextra -Wconversion -Wshadow -Wpedantic -Werror \
  -I "$FIDX/include" -I "$FIDX/src" -c "$FIDX/src/codec.c" -o "$WORK/codec.c.o"
ar p "$(gcc-12 -print-libgcc-file-name)" cpuinfo.o > "$WORK/cpuinfo.o"
```

The SDK host uses GCC/G++ 8.3 for the adapter:

```bash
RUN="$WORK/evidence"
python3 -B "$RUN/assemble.py" "$FIDX" 90d1de6 "$WORK/measured-source"
python3 -B "$RUN/activate-native-identity.py" \
  "$WORK/measured-source/replay.cc" "$WORK/measured-source/replay-native.cc"
bash "$RUN/link-exact.sh" "$FIDX" "$WORK" "$PRIOR" "$SDK" "$BUNDLE"
```

The replay calls native identity in the build and the indexed arm, then
reads the footer through Arrow to retain its metadata parser. For the
scalar control, repeat the C++ link in `link-exact.sh` with the unmodified
0030 archive and omit `cpuinfo.o`. Keep the pinned runtime for both.

Copy the timed binary onto the physical host and run the `run-on-host.py`
command from the 0028 runbook. The runner verifies both executable and
runtime identity, exact ordered matches and digests, and the order and
cardinality of records. Record the original GCC 8 build failure, a
`make test CC=gcc` run on GCC 12.2 from a separate exact checkout,
`node tools/explorer/test_parser.mjs`, and all five CTests with the
linked native archive. For the CTests, also link `cpuinfo.o` into
`fidx-dst`; the independent workload test does not require the archive.

After timing, compile `identity-probe.c` with the same non-PIC codec and
CPU initializer. Run `check-sidecars.py` with the physical 0029, 0030,
and 0031 campaign directories, the Parquet directory, that probe, and
an empty fixture directory. Save as `physical-wire-compare.json`.
Run `check-physical-dispatch.sh` with the probe and source 01 to observe
an executed SHA round; save as `physical-sha-dispatch.log`. Run
`q2-native-control.py` with the pinned input root, 0031 campaign
directory, 0031 executable and scalar executable, saving the result as
`q2-native-control.json`.

For Explorer range parity, compile an additional `-fPIC` `codec.c` and
link it and `cpuinfo.o` with the five GCC 8 PIC objects. Run the supplied
Explorer scripts against the three `SOURCE-2.fidx` files or local
rebuilds that match their hashes. The scorer binds the Explorer receipt
to the same timed files and pinned workloads.

To reaggregate the report with only published inputs, set `DIR` to this
report directory, `FIDX` to the repository, and `WORK` to empty scratch.

```bash
OLD="$FIDX/docs/reports/2026-12-08/bfi5-four-column"
HIST="$FIDX/docs/reports/2026-12-10"
mkdir -p "$WORK/current" "$WORK/0029" "$WORK/0030"
(cd "$DIR" && sha256sum -c SHA256SUMS)
(cd "$HIST/lossless-burr-12k-vs-bfi5" && sha256sum -c SHA256SUMS)
(cd "$HIST/zero-fallback-lean-open-vs-bfi5" && sha256sum -c SHA256SUMS)
tar -xzf "$DIR/evidence.tar.gz" -C "$WORK/current"
tar -xzf "$HIST/lossless-burr-12k-vs-bfi5/evidence.tar.gz" -C "$WORK/0029"
tar -xzf "$HIST/zero-fallback-lean-open-vs-bfi5/evidence.tar.gz" -C "$WORK/0030"
RUN="$WORK/current/evidence"
python3 -B "$RUN/summarize.py" "$OLD" "$RUN" "$RUN/matrix.json"
python3 -B "$RUN/score-0031.py" "$RUN" "$WORK/0029/evidence" "$WORK/0030/evidence" \
  > "$WORK/results.json"
python3 -B "$RUN/render-0031.py" "$WORK/results.json" > "$WORK/report.md"
cmp "$WORK/results.json" "$DIR/results.json"
cmp "$WORK/report.md" "$DIR/report.md"
```
