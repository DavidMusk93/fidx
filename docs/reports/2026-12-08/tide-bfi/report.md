---
doc_id: fidx-tide-bfi-2026-12-08
kind: study
status: archived
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on: []
supersedes: []
verified_by:
  - results.json
  - evidence.tar.gz
---

# FIDX versus actual Tide BFI3

Full-ID FIDX is 15.62x faster than Tide BFI3 on the measured one-hit `log_id` representatives and 4.15x faster on one-hit `device_id` representatives in warm reopen runs. Tide's two-column BFI3 files use 70.255 MB; FIDX's two encoded ID columns use 215.790 MB with full hashing and 215.867 MB with tail-eight hashing.

Measured 2026-12-08 through cf-framework's in-place build/run lane. All 600 real replay records and 208 synthetic records match the exact ordered-row oracle. The corpus is the same three preserved TLB blocks, 14,051,789 rows, 49 row groups and 113 independent full-ID equality queries used by the preceding reports.

Each point row sums one deterministic representative per category across its participating sources. Ratios sum elapsed time across those sources within each paired trial, then take the median of three trials. These are representative costs, not query latency percentiles. **BFI/full = BFI latency divided by full-ID FIDX latency**; above 1 means FIDX is faster.

| Point case | Sources | FIDX full warm ms | FIDX tail warm ms | Tide BFI3 warm ms | Warm BFI/full | Cold BFI/full |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| log_id / absent | 3 | 1.030 | 1.066 | 28.088 | 28.44x | 1.05x |
| log_id / suffix_alias_absent | 3 | 1.122 | 8.031 | 43.179 | 38.94x | 1.53x |
| log_id / exact_1_hit | 3 | 6.185 | 28.140 | 96.597 | 15.62x | 2.49x |
| log_id / exact_10_hit | 1 | 4.571 | 4.654 | 27.162 | 5.93x | 1.73x |
| device_id / absent | 3 | 1.112 | 1.125 | 30.639 | 28.01x | 1.21x |
| device_id / suffix_alias_absent | 3 | 1.191 | 16.738 | 0.483 | 0.43x | 0.17x |
| device_id / exact_1_hit | 3 | 14.485 | 14.438 | 60.721 | 4.15x | 1.30x |
| device_id / exact_10_hit | 3 | 17.282 | 17.145 | 45.015 | 2.62x | 0.97x |

The independent-point batch has a warm BFI/full ratio of 16.82x and BFI/tail ratio of 5.83x. Batch execution shares reads across independent queries; it is not a conjunction or the sum of isolated timings.

BFI is faster for the sampled `device_id` suffix-sharing misses: its warm BFI/full ratio is 0.43x, and it selects no row groups or Parquet data. Full-ID FIDX also selects no rows, but its measured open/lookup cost is higher in this case. Ordinary absent keys produce BFI false positives and scan 600,000 log positions or 900,000 device positions. These results depend on the sampled keys and BFI bucket policy; they do not establish that every miss favors the same arm.

| Point case | True matches | Candidates full / tail / BFI | Compressed bytes full / tail / BFI | Decoded positions full / tail / BFI |
| --- | ---: | ---: | ---: | ---: |
| log_id / absent | 0 | 0 / 0 / 600,000 | 0 / 0 / 2,472,209 | 0 / 0 / 600,000 |
| log_id / suffix_alias_absent | 0 | 0 / 6 / 900,000 | 0 / 501,872 / 3,602,955 | 0 / 114,688 / 900,000 |
| log_id / exact_1_hit | 3 | 3 / 128 / 2,100,000 | 395,778 / 2,450,653 / 8,849,183 | 86,016 / 529,376 / 2,100,000 |
| log_id / exact_10_hit | 10 | 10 / 10 / 600,000 | 352,701 / 352,701 / 2,551,504 | 86,016 / 86,016 / 600,000 |
| device_id / absent | 0 | 0 / 0 / 900,000 | 0 / 0 / 4,409,233 | 0 / 0 / 900,000 |
| device_id / suffix_alias_absent | 0 | 0 / 4 / 0 | 0 / 2,080,055 / 0 | 0 / 458,752 / 0 |
| device_id / exact_1_hit | 3 | 3 / 3 / 1,800,000 | 1,698,442 / 1,698,442 / 8,064,525 | 376,832 / 376,832 / 1,800,000 |
| device_id / exact_10_hit | 30 | 30 / 30 / 1,500,000 | 2,080,055 / 2,080,055 / 6,149,170 | 458,752 / 458,752 / 1,500,000 |

FIDX candidates are row ordinals. BFI candidates are the sum of rows in selected row groups for each query; overlapping query/group selections are counted repeatedly. Decoded positions and compressed bytes count the actual shared reads. The adapter rechecks every selected BFI column chunk through the same native Parquet value decoder used by the full scan. FIDX uses its row selection and derived page map to recheck selected pages. Neither path trusts the hash result as an exact answer.

The Tide arm links the actual `libfringedb_common.a` built from `40547f42b157158fbe78597a7c032623e292e0e5`. It calls `UpdateHashSummaryForEach`, `WriteMerged`, `Read` and `CandidateRowGroupsByHashSummary`; it checks the emitted magic is BFI3 and coverage starts at group zero. Hash summaries use original ID bytes, one hash, and `AutoHashBucketCount(max row-group rows)` (power-of-two ceiling of ten bits per row). BFI5 and structured summaries are outside this measurement.

Storage, in decimal MB: BFI3's entire two-column sidecars 70.255; FIDX ID-column payloads/metadata full 215.790 and tail 215.867. FIDX's entire six-column sidecars are 368.345 / 368.422 MB, including the unchanged other four columns and shared page map. Per-column FIDX totals exclude shared bytes. BFI file totals include its shared format overhead. Build observations total 21.570s full FIDX, 19.690s tail FIDX and 1.266s BFI. FIDX builds all six columns and the page map; BFI builds the two ID columns. These single build observations have different scope and must not be treated as equal-work build speedups.

All four arms were compiled or relinked for the same pinned CF Arrow/Parquet 8 fork, GCC 8.3.0, Release `-O3 -DNDEBUG`, OpenSSL and explicit 20-DSO loader bundle. FIDX's static library is identical across arms; only two ID pipeline literals differ. Other FIDX column payloads and page-map bytes match. This report uses fresh scan timings rather than reusing the earlier Arrow 20 denominator. Runs use CPU 8 on the shared Intel Xeon Platinum 8457C host, default NUMA policy, two-CPU container quota and 4 GiB memory limit. Arm order rotates by trial/source/scope. Cold means eviction advice followed by reopening; warm means a second reopen without eviction. Physical read counters are preserved and cache eviction is advisory.

The replay timer includes source open, footer/metadata parsing, sidecar open, lookup, selected compressed reads and exact value rechecking. Workload/oracle loading, eviction advice and final row/digest comparison are outside it. The BFI3 reader performs its own sidecar reads; FIDX uses its mapped fast-open path. Sidecar open/read costs remain inside each timer. This compares these local adapters and index formats; it does not measure Tide's full production query planner or complete production reader.

Synthetic dictionary/plain fixtures exercise null, empty and short IDs, repeated IDs, suffix-sharing misses, a 64-row fallback group, and an all-null 64-row group. The real run guards reject conjunctions, prefixes and non-ID terms. Exact ordered rows and digest equality are checked inside every timed executable and again independently before publication. All real query/group probes have their actual fallback count retained in results.json.

```text
+------------------------------------------------------+
| Layer 1: candidate selection                         |
| FIDX full/tail rows and pages; Tide BFI3 row groups  |
+------------------------------------------------------+
                           |
                           v
+------------------------------------------------------+
| Layer 2: native Parquet value recheck                |
| Original full-ID equality on selected data           |
+------------------------------------------------------+
                           |
                           v
+------------------------------------------------------+
| Layer 3: identical ordered oracle rows and digest    |
+------------------------------------------------------+
```

[results.json](results.json) preserves raw records, per-source and pooled trial summaries, build observations, provider/source hashes, CF receipts and storage accounting. [evidence.tar.gz](evidence.tar.gz) preserves the adapter, campaign/validator sources, CF manifests/locks, exact pipeline patch and subprocess logs. [reproduce.md](reproduce.md) describes rerunning without the Flowkit harness. Private query keys, Parquet bytes, workload binaries, Tide source/headers and provider binaries are kept local.

[source-provenance.json](source-provenance.json) pins the benchmark translation units and transitive local headers separately from the CF plan. CF's manifest names `bfi_replay.cc`, which includes `parquet_replay.cc`; the common replay, `workload.h` and `fidx.h` must therefore be preserved together. The existing ID pipeline default remains tail-eight; this experiment changes only local benchmark variants.
