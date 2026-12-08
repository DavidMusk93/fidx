# Continue the ID benchmark work

Use the [controlled hash comparison](id-hash-comparison/report.md) as the
pipeline-choice baseline. Keep each measured query a single full-value
`log_id` or `device_id` equality predicate. Keep ordinary misses, suffix-sharing
misses, one-hit and ten-hit cases separate; preserve case underfilling and
source coverage.

## Iteration priorities

| Priority | Work | Evidence needed |
| --- | --- | --- |
| 1 | Compare FIDX with actual Tide BFI on identical ID keys | Exact oracle parity for every arm; BFI version/configuration/source identity; full recheck latency and read counters |
| 2 | Evaluate making full-ID hashing the ID default | Same-corpus paired trials, suffix candidates, encoded per-ID bytes, null/empty/short/repeated IDs and fallback correctness |
| 3 | Reduce device-hit page decode cost | Actual page/byte/decoded-row improvements; device hit selections already match between full and tail |
| 4 | Broaden representative coverage | More preserved sources and keys; separate per-key distributions from the current representative totals |

The source-01 one-hit log query is a useful regression case: full hashing
returns 1 candidate versus 126 for tail-eight, and reads 131,974 versus
2,186,849 compressed bytes. Device one-hit and ten-hit candidate/page counters
match across pipelines, so their small timing differences do not establish
a selectivity benefit.

## Actual Tide BFI comparison

**Status: not measured.** The FIDX `bench/bloom.py` implementation is Parquet
split-block Bloom. It cannot stand in for Tide's BFI. Earlier Tide measurements
on other workloads recorded candidate groups, storage and probe CPU; they did
not provide this ID workload's end-to-end latency.

The locally inspected current Tide/FringeDB source revision is
`f35f61ea52c12973c7a10b12dad5cbf2831b5ba9`. Its BFI implementation is
`src/fringedb/common/block_filter_index.cc`, with the public internal interface
in `src/fringedb/detail/block_filter_index.h` and the online builder in
`src/fringedb/v2/storage/block_filter_index_builder.cc`.
The older `src/fringedb/detail/block_filter_index.cc` path is obsolete at this
revision. Source access and a matching Tide library/SDK are prerequisites for
an actual BFI adapter; this public FIDX report pack does not distribute Tide
source or that library.

BFI3's relevant API is `ConfigureHeader`, `StartNewRowGroup`,
`UpdateHashSummaryForEach`, `WriteMerged`/`Read`, and
`CandidateRowGroupsByHashSummary`. `AutoHashBucketCount(rows)` targets
10 bits per row, rounds up to a power of two and clamps to `1 << 30`;
single-hash operation is supported. Verify the online builder's effective
column policy, hash input and hash count instead of assuming those defaults
describe every deployed index. BFI5 is a separate versioned path using
`ConfigureBfi5`, `AddBfi5RowGroupPayload` and `ProbeBfi5`, with schema/name
binding. Report the actual measured format and policy.

Build each arm from the same preserved values, row-group boundaries, keys and
ordered oracle. The proposed replay arms are native full scan, FIDX full hash,
FIDX tail-eight and actual Tide BFI. For a BFI3 arm, turn its candidate-group
bitmap into complete candidate row groups and recheck original values through
the same native Parquet reader. A newer BFI path must use its actual selection
semantics. An unavailable or incomplete index must preserve exact results
through fallback, rather than being treated as an empty match.

```text
+-------------------------------------+
| Parquet bytes, ID keys, exact oracle |
+-------------------------------------+
                  |
                  v
+-------------------------------------+
| Full scan / FIDX variants / Tide BFI |
+-------------------------------------+
                  |
                  v
+-------------------------------------+
| Parquet decode, full-ID recheck      |
| Ordered rows, count and digest       |
+-------------------------------------+
```

Measure index build time and encoded per-ID/shared bytes separately. For
isolated queries and independent-point batches, retain cold/warm latency,
paired trial order, candidate groups/rows, compressed data and footer bytes,
read ranges, decoded rows, fallback decisions, kernel reads and source/build
identities. Include sidecar open and actual index reads in the replay timer.
Probe-only CPU or projected storage estimates must be labeled separately.

Alternate index arms on an allowed pinned CPU, preserve receipts and compare
all arms to the same exact oracle. Use at least three paired trials; report
trial ranges and sampling limits. Keep other columns and page-map construction
constant where the formats permit. Investigate any mismatch before publishing
a speedup.

## Completion and handoff

Create a new dated FIDX report directory for each completed experiment with
the hypothesis, source revision/diff, changed variables, corpus/workload/oracle
identities, category counts, raw records, test details and limitations.
Record failed hypotheses with their evidence so the next agent can avoid
repeating them. Retain the same key-free report bundle in Flowkit.

For the first Tide BFI report, completion means actual BFI code was built and
run, every replay arm matched the same ordered oracle, and latency plus
selection/read/storage counters were measured. Until then, keep its status
as pending and avoid calling generic Bloom results a Tide comparison.
