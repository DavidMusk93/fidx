---
doc_id: fidx-id-bench-next-iterations-2026-12-08
kind: reference
status: active
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on:
  - fidx-tide-bfi-2026-12-08
supersedes: []
verified_by:
  - tide-bfi/results.json
  - id-entropy-fairness/results.json
---

# Continue the ID benchmark work

Use the [controlled hash comparison](id-hash-comparison/report.md) as the
pipeline-choice baseline and the [two-column fairness/entropy report](id-entropy-fairness/report.md)
for the current cross-index comparison. The [original BFI report](tide-bfi/report.md)
retains the historical six-column FIDX experiment. Keep each query a single full-value
`log_id` or `device_id` equality predicate. Keep ordinary misses, suffix-sharing
misses, one-hit and ten-hit cases separate; preserve case underfilling and
source coverage.

## Iteration priorities

| Priority | Work | Evidence needed |
| --- | --- | --- |
| 1 | Evaluate making full-ID hashing the ID default | Same-corpus paired trials, suffix candidates, encoded per-ID bytes, null/empty/short/repeated IDs and fallback correctness |
| 2 | Reduce device-hit page decode cost | Smaller pages, dictionary reuse or selected-position decoding; current device one-hit dictionaries account for 77.79% of compressed reads |
| 3 | Explore the BFI storage/false-positive tradeoff | Vary bucket/hash policy with actual Tide code; measure candidate-group reads and complete recheck latency |
| 4 | Broaden representative coverage | More preserved sources and keys; separate per-key distributions from the current representative totals |
| 5 | Measure the frequent device-value class | Include the strong one-byte head; entropy is low but rare-value cardinality remains large |

The new entropy census measures every row, not a sample: conditional full-value
entropy is 18.105 bits for log IDs and 9.547 bits for device IDs. Suffix loss
is small on average but concentrated on some keys. Device hit candidates
already match between full and tail, so changing the hash input alone cannot
remove their dictionary/page decode floor. Do not use the older illustrative
1,000-row page model for this corpus; measured one-hit pages span
28,672–176,128 positions.

The source-01 one-hit log query is a useful regression case: full hashing
returns 1 candidate versus 126 for tail-eight, and reads 131,974 versus
2,186,849 compressed bytes. Device one-hit and ten-hit candidate/page counters
match across pipelines, so their small timing differences do not establish
a selectivity benefit.

## Actual Tide BFI comparison

**Status: corrected to two columns through cf-framework.** All 600 real and
208 synthetic records match the ordered oracle. Warm BFI/full ratios are
15.37x for one-hit log representatives, 4.18x for device representatives,
and 18.43x for the independent-point batch. BFI wins sampled device
suffix-sharing misses (0.54x). Complete two-column files occupy 70.255 MB
for BFI versus 215.817 MB for full-ID FIDX. Ordinary absent BFI keys
select false-positive groups and read Parquet data. Keep this case-specific
evidence when choosing an index or changing bucket policy.

The measured Tide/FringeDB source revision is
`40547f42b157158fbe78597a7c032623e292e0e5`. Its BFI implementation is
`src/fringedb/common/block_filter_index.cc`, with the public internal interface
in `src/fringedb/detail/block_filter_index.h` and the online builder in
`src/fringedb/v2/storage/block_filter_index_builder.cc`.
Source access and a matching Tide library/SDK remain prerequisites for
rerunning the adapter; this public FIDX report pack does not distribute Tide
source or that library. Follow [CF reproduction](tide-bfi/reproduce.md).
FIDX's `bench/bloom.py` is a separate Parquet split-block Bloom implementation.

BFI3's relevant API is `ConfigureHeader`, `StartNewRowGroup`,
`UpdateHashSummaryForEach`, `WriteMerged`/`Read`, and
`CandidateRowGroupsByHashSummary`. `AutoHashBucketCount(rows)` targets
10 bits per row, rounds up to a power of two and clamps to `1 << 30`;
the measured run uses one hash and the common bucket count based on the largest
source row group. Verify the online builder's effective
column policy, hash input and hash count instead of assuming those defaults
describe every deployed index. BFI5 is a separate versioned path using
`ConfigureBfi5`, `AddBfi5RowGroupPayload` and `ProbeBfi5`, with schema/name
binding. Report the actual measured format and policy.

Build each arm from the same preserved values, row-group boundaries, keys and
ordered oracle. The measured replay arms are native full scan, FIDX full hash,
FIDX tail-eight and actual Tide BFI. For a BFI3 arm, turn its candidate-group
bitmap into complete candidate row groups and recheck original values through
the same native Parquet reader. A newer BFI path must use its actual selection
semantics. An unavailable or incomplete index must preserve exact results
through fallback, rather than being treated as an empty match.

```text
Layer 1: preserved inputs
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

Measure complete files with both indexes covering the same columns; retain
per-ID/shared breakdowns and label equal-column versus equal-capacity choices.
Measure build time separately with repeated trials if making a build-speed claim. For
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

The first Tide BFI3 report meets the comparison contract: actual BFI code
was built and run, every arm matched the same ordered oracle, and latency
plus selection/read/storage counters were measured. It measures the local
candidate-group adapter, rather than Tide's full production planner.
BFI5 and a production-reader comparison remain separate future experiments.
