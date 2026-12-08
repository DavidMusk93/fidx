# Parquet replay benchmarks

The supported native replay compares FIDX row selection and Parquet rechecking
with a native full scan of the same predicates. Build requires Arrow/Parquet
20 or later and OpenSSL; these dependencies are linked only to the benchmark.
PyArrow is needed for workload preparation and integration tests.

Measured ID point-query reports, test evidence and the full-ID/tail-eight
comparison recipe are in
[docs/reports/2026-12-08](../docs/reports/2026-12-08/README.md).
That bundle includes the completed [actual Tide BFI3 comparison](../docs/reports/2026-12-08/tide-bfi/report.md)
and [CF build/replay instructions](../docs/reports/2026-12-08/tide-bfi/reproduce.md).
`bfi_replay.cc` requires the matching private Tide SDK; it reuses
`parquet_replay.cc` for exact full-ID Parquet rechecking.

```sh
mkdir -p /tmp/fidx/replay
cmake -S . -B /tmp/fidx/replay/build -DCMAKE_BUILD_TYPE=Release -DFIDX_PARQUET_REPLAY=ON
cmake --build /tmp/fidx/replay/build
ctest --test-dir /tmp/fidx/replay/build --output-on-failure
python bench/prepare_workload.py data.parquet /tmp/fidx/replay/input --with-ids --no-buffers
/tmp/fidx/replay/build/fidx-parquet-replay build data.parquet /tmp/fidx/replay/input \
  --sidecar /tmp/fidx/replay/data.fidx
/tmp/fidx/replay/build/fidx-parquet-replay both data.parquet /tmp/fidx/replay/input \
  --sidecar /tmp/fidx/replay/data.fidx
```

For an SDK without CMake packages, set `-DFIDX_ARROW_SDK` to the directory
containing `include/` and the `libarrow` and `libparquet` shared libraries
(in that directory or its `lib/` subdirectory, with unversioned link names).
Replay supports flat, nullable or required `BYTE_ARRAY` columns.

## Workloads and exact results

Without `--with-ids`, preparation retains the four-column `FBW1` workload.
The six-column `FBW2` workload adds an explicit column count. It uses:

| Column | Pipeline |
| --- | --- |
| `domain` | `h(r)` |
| `url_uri`, `url_path` | `h(sub(r,0,19))` |
| `client_real_ip`, `log_id`, `device_id` | `h(sub(r,-8,8))` |

The ID pipelines hash the last eight **bytes**. Short inputs use the
pipeline's clamped substring semantics. Null and empty inputs remain distinct.
Every equality predicate is rechecked against its complete original value;
equal suffixes and hash collisions produce candidates rather than exact hits.

Preparation samples keys deterministically, then scans all source rows to
establish independent exact hit counts and ordered `(query, group, row)`
positions. With `--with-ids`, every query is a single full-value equality
predicate on `log_id` or `device_id`; there are no conjunction cases.
Point-query cases request absent, one-hit, and ten-hit keys. ID cases also
include absent full values sharing the last
eight bytes with present values. Classes can be underfilled when the sample
has fewer qualifying keys; `cases.json` records the actual cases and counts.

The input directory contains real keys and row IDs; keep it private.
`cases.json` contains categories, counts, pipelines and digests without query
values. `--no-buffers` avoids exporting decoded Arrow buffers that native
replay does not need. The legacy Python and C microbenchmark sources use older
FIDX APIs and are separate from this supported replay path.

Both replay arms require exact ordered rows and `result_digest` to match
`oracle.rows`. A source-bound standalone `.fidx` contains all column indexes
and a compressed-page map recorded during the build's decode pass. Replay
uses the current column-writer, file, copied-page-map, and 62-block Dual Binary
Fuse selection APIs (`fidx_lookup_blocks`, `fidx_and_blocks`, `fidx_emit_ranges`).
Sidecar identity uses the Parquet file size and SHA-256 of its footer.
The private workload separately records the full source-file SHA-256.

## Selection and decoding

The indexed arm obtains 62-bit sub-row-group block masks and intersects
conjunctions through `fidx_lookup_blocks` / `fidx_and_blocks`, then emits
coalesced `[start_row, end_row)` ranges via `fidx_emit_ranges` before reading
Parquet. Empty selections avoid data-page reads.
Unavailable indexes or declined pushdown fall back to exact Parquet filtering;
corrupt sidecar opens fail. Dictionary-only columns are evaluated first.
Surviving row selections choose compressed pages, adjacent ranges are merged,
and original values refine each query's selection.

Selected pages are decoded in full. This measures row selection driving page
pruning and predicate rechecking; it does not measure a decoder that reads only
individual selected rows inside each page. `candidates` counts rows returned
by successful index selections before rechecks. `decoded_rows` counts decoded
row positions across columns, including null positions, rather than distinct
result rows. `empty_selections` counts successful empty query/group selections;
`fallback_groups` counts query/group fallback decisions.

The batch full scan reads every referenced column once and shares predicate
dispatch across queries. Batch indexed replay shares each row group's selected
pages across queries. Page unions can therefore make a batch much less
selective than one isolated query.

## Repeated batch and isolated trials

```sh
python bench/run_real_bench.py \
  --replay /tmp/fidx/replay/build/fidx-parquet-replay \
  --dataset data.parquet /tmp/fidx/replay/input \
  --output /tmp/fidx/replay/results --cpu 0 --trials 3
```

Repeat `--dataset PARQUET WORKLOAD_DIR` to include more sources. The output
directory must not already exist. The runner builds one sidecar per source,
pins processes to the selected CPU, reverses source order on alternate trials,
and runs the full batch plus one representative per predicate combination and
hit/miss category. It checks every arm's count and digest against the oracle,
preserves JSONL, stderr and process receipts, and writes `results.json` with
paired-trial speedups and medians. Source-file hashes must agree with both the
workload header and manifest; source stat identity is rechecked through the
trials. Build compiler configuration and flags, source identity, CPU topology,
affinity, NUMA policy and governor are included in provenance where available.
Missing metadata is recorded explicitly. Each child has a one-hour deadline.
`--batch-only` omits isolated trials.
Representatives are chosen by workload order; their timings are not latency
percentiles across all queries.

To measure any particular zero-based workload ordinal directly:

```sh
/tmp/fidx/replay/build/fidx-parquet-replay both data.parquet /tmp/fidx/replay/input \
  --sidecar /tmp/fidx/replay/data.fidx --query 6
```

Use `scan` or `indexed` instead of `both` to run one arm. The digest retains
the query's original workload ordinal. Replay time includes fresh file opens,
footer read and metadata decoding, sidecar open, page-map copying, lookup and
Parquet rechecking. Workload/oracle loading, eviction advice and final digest
verification are outside the timer.

`footer_bytes` and `footer_ranges` report EOF metadata requests;
`parquet_bytes` and `ranges` report compressed data requests. `kernel_bytes`
is the delta of Linux `/proc/self/io` storage bytes when available. Cold runs
advise `POSIX_FADV_DONTNEED`; advice is best effort. Warm runs reopen the same
files without eviction. The fixed scan-before-index arm order and shared host
must be considered when interpreting timings. Do not label tmpfs as SSD.

Run the preparation and native integration checks with:

```sh
cd bench
FIDX_REPLAY=/tmp/fidx/replay/build/fidx-parquet-replay \
  python -m unittest test_prepare_workload test_parquet_replay test_run_real_bench -v
```

Integration exercises four/six-column workloads, nullable dictionary/plain
pages, short/empty IDs, shared-tail misses, prefix and small-group fallback,
malformed inputs, isolated digests, and actual runner subprocesses.
