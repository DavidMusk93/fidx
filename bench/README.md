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

`fidx-bench merge input/workload.bin index-v4 96` times warm pairs of
nonempty postings within the workload's conjunctions, after using untimed
lookups to choose pairs. Each result includes both posting counts, the
mean time per call, and a candidate checksum for A/B comparison.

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

The optional native replay compares indexed late materialization with a
batched native full scan of the same predicates. It requires Arrow/Parquet
20 or later and OpenSSL. These dependencies are only linked to the benchmark.

```sh
cmake -S . -B build-replay -DCMAKE_BUILD_TYPE=Release -DFIDX_PARQUET_REPLAY=ON
cmake --build build-replay --target fidx-parquet-replay
mkdir -p /path/to/index-cache
build-replay/fidx-parquet-replay build data.parquet input --sidecar /path/to/index-cache/data.fidx
build-replay/fidx-parquet-replay both data.parquet input --sidecar /path/to/index-cache/data.fidx
```

For an SDK without CMake packages, set `-DFIDX_ARROW_SDK` to the directory
containing `include/` and the `libarrow` and `libparquet` shared libraries
(in that directory or its `lib/` subdirectory, with unversioned link names).
Use `scan` or `indexed` in place of `both` to run just one arm. Run the
binary separately for each source. The indexed arm matches the sidecar to
the size and SHA-256 of the Parquet footer identity. Both arms require
exact ordered rows and `result_digest` to match `oracle.rows`.
The full scan reads every referenced column once per batch and shares
predicate dispatch across queries. The indexed arm verifies every
candidate against the original values, evaluates dictionary-only columns
first, and reads adjacent surviving compressed pages in one range. A row
group shares the read and decoding of selected data pages across queries.

Build records each compressed page range during the same pass that
decodes values for the index. It writes one standalone `.fidx` with the
binary page map and verifies its checksum once. Replay borrows the map from
the sidecar mapping and reads no Parquet data pages during setup, including
for sources without Parquet offset indexes. It supports flat, nullable
or required `BYTE_ARRAY` columns.

Replay time includes fresh file opens, footer read and metadata decoding,
sidecar open and map access, lookup, and Parquet rechecking. `footer_bytes`
and `footer_ranges` report EOF metadata reads; `parquet_bytes` and `ranges`
report compressed data requests. `kernel_bytes` measures storage I/O
via Linux `/proc/self/io` where available. Cold batches advise eviction
before timing; warm batches reopen the same files with the OS cache left
intact.

To measure one query, add its zero-based workload ordinal:

```sh
build-replay/fidx-parquet-replay both data.parquet input \
  --sidecar /path/to/index-cache/data.fidx --query 6
```

This scans or probes only that query, independently for each arm and cache
mode. The digest uses its original workload ordinal. The timer starts before
opening Parquet and stops after the last value has been checked; loading the
workload and oracle, eviction advice, and digest verification are outside
the timer. The JSON lines report footer, metadata, reader open, page-map
access and decoding, lookup, and Parquet times separately.

Use the same queries for each storage placement. Put a byte-identical copy
of `.fidx` on the SSD and run `indexed` against that path; the scan control
only needs to run once per trial. If testing with tmpfs, report it as a
memory-resident index rather than as SSD performance. Use `kernel_bytes`
to check that cold samples caused storage reads.
