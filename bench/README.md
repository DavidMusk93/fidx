# Parquet benchmarks

Build `libfidx` and `fidx-bench` separately: the latter uses a static Linux
build so the linker can count allocations and `pread` calls from the C
library. PyArrow is needed only for Parquet input preparation and the
Python replay.

```sh
cmake -S . -B build-native -DCMAKE_BUILD_TYPE=Release -DFIDX_BENCH=ON
cmake --build build-native
python bench/prepare_workload.py data.parquet input
mkdir -p index-v2 index-v4
build-native/fidx-bench build input/workload.bin input index-v2 2
build-native/fidx-bench build input/workload.bin input index-v4 4
build-native/fidx-bench lookup input/workload.bin index-v2 3 > lookup-v2.jsonl
build-native/fidx-bench lookup input/workload.bin index-v4 3 > lookup-v4.jsonl
python bench/summarize_lookup.py lookup-v2.jsonl
python bench/summarize_lookup.py lookup-v4.jsonl
```

Repeat for each source and pass the JSONL files for one layout to the
summarizer to pool latency samples. The input directory contains real
keys, row IDs and decoded column buffers; keep it local. Use
`--no-buffers` if all sidecars already exist. Input preparation samples
keys and then scans all rows to label their exact hit counts. If a source
has no qualifying 1-hit or 10-hit key in the sample, that class has fewer
cases. The workload also contains 2-, 3- and 4-column conjunctions where
the data supplies matches.

Lookup timings cover an entire source's row groups for one query. Cold
samples advise `POSIX_FADV_DONTNEED` and reopen the readers for each query.
Advice is best effort; use the kernel byte counter to confirm physical
reads. Warm samples reuse readers and scratch after a warm-up pass. Reader
open and eviction time are outside each latency sample. `logical_bytes`
counts FIDX reads, including CRC validation on mappings; `kernel_bytes`
is the delta of Linux `/proc/self/io` storage bytes. The summarizer reports
nearest-rank latency percentiles and mean counters per query. An index hit
is a candidate: correctness requires rechecking predicates in Parquet.

C build throughput uses the bytes of value, offset and validity buffers
fed to the API, divided by time in writer open, ingest, encoding and
publication calls. Buffer export, file reads of exported buffers and
Parquet decompression are outside the timed calls. `fidx-bench build`
uses XXH64 and seed 1729, taking the four pipelines from
`parquet_bench.py`.

The Python `parquet_bench.py build` command defaults to
`--build-pass single`: Arrow reads all indexed columns in one row group
stream. Set `--build-pass legacy` for the per-column control. Use
`--workers 2 --layout v4` to test bounded column workers. Report both
wall time and CPU time when comparing worker counts. Bloom preparation
and source hashing use separate scans and are excluded from FIDX build
timings; reuse a verified Bloom artifact with `--reuse-bloom-from` when
comparing FIDX build modes.
