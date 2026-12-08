# Full-ID versus tail-eight FIDX point queries

Full hashing improves the measured one-hit `log_id` queries: 4.74x faster warm and 1.86x faster cold than tail-eight hashing. The measured `device_id` hit cases select identical rows and pages with either pipeline. Full hashing also rejects suffix-sharing misses without Parquet data reads and costs slightly less index storage on this corpus. These results favor `h(r)` for ID point queries.

Measured 2026-12-08 on the same three preserved TLB snapshots and the same 113 independent `log_id = value` or `device_id = value` queries. The comparison changes only the two ID build pipelines: `h(r)` versus `h(sub(r,-8,8))`. Both arms recheck full-ID equality after selection-driven Parquet page pruning. All 450 real replay records and 192 synthetic replay records match the exact ordered-row oracle.

Ratios below are **tail-eight latency / full-ID latency**: a value above 1 means full hashing is faster. Warm milliseconds sum one deterministic representative per case across the participating sources; ratios sum latency within each paired trial, then take the median of three trials. These are aggregate representative costs, not individual-query percentiles.

| Point case | Sources | Full warm ms | Tail-eight warm ms | Warm tail/full | Cold tail/full | Warm scan/full | Warm scan/tail |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| log_id / absent | 3 | 1.220 | 1.190 | 0.98x | 0.91x | 546.3x | 571.7x |
| log_id / suffix_alias_absent | 3 | 1.289 | 8.454 | 6.56x | 1.53x | 532.0x | 82.1x |
| log_id / exact_1_hit | 3 | 6.265 | 29.442 | 4.74x | 1.86x | 107.8x | 23.4x |
| log_id / exact_10_hit | 1 | 4.900 | 4.918 | 1.00x | 0.97x | 43.0x | 42.8x |
| device_id / absent | 3 | 1.116 | 1.241 | 1.12x | 1.00x | 410.6x | 374.5x |
| device_id / suffix_alias_absent | 3 | 1.213 | 17.249 | 16.30x | 1.75x | 362.6x | 25.6x |
| device_id / exact_1_hit | 3 | 15.431 | 14.232 | 0.92x | 1.05x | 29.2x | 31.3x |
| device_id / exact_10_hit | 3 | 16.760 | 17.770 | 1.06x | 0.96x | 27.3x | 25.7x |

The independent-point batch has a warm tail/full ratio of 2.91x and scan speedups of 27.9x for full hashing and 9.3x for tail-eight hashing. A batch shares column/page reads across many point queries; it is not a conjunction or the sum of isolated point-query timings.

The following deterministic metrics sum the same isolated representatives across sources. Full / tail order is consistent in every cell. Candidate counts precede full-value rechecking; decoded rows count all row positions in selected pages.

| Point case | True matches | Candidates full / tail | Compressed bytes full / tail | Decoded rows full / tail |
| --- | ---: | ---: | ---: | ---: |
| log_id / absent | 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| log_id / suffix_alias_absent | 0 | 0 / 6 | 0 / 501,872 | 0 / 114,688 |
| log_id / exact_1_hit | 3 | 3 / 128 | 395,778 / 2,450,653 | 86,016 / 529,376 |
| log_id / exact_10_hit | 10 | 10 / 10 | 352,701 / 352,701 | 86,016 / 86,016 |
| device_id / absent | 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| device_id / suffix_alias_absent | 0 | 0 / 4 | 0 / 2,080,055 | 0 / 458,752 |
| device_id / exact_1_hit | 3 | 3 / 3 | 1,698,442 / 1,698,442 | 376,832 / 376,832 |
| device_id / exact_10_hit | 30 | 30 / 30 | 2,080,055 / 2,080,055 | 458,752 / 458,752 |

For the source-01 one-hit log query, full hashing returns 1 candidate and tail-eight hashing returns 126, while both return one true match. Full hashing reads 131,974 bytes and decodes 28,672 positions; tail-eight hashing reads 2,186,849 bytes and decodes 472,032. Suffix alias misses are full values absent from the source but constructed to share an existing eight-byte suffix.

Encoded ID-index storage includes each column's descriptor, group layouts, tags, references, and postings. Shared header/section-directory, row counts, page map, and checksum are excluded from these per-column totals. MB means 1,000,000 bytes.

| ID index | Full MB | Tail-eight MB | Tail/full size |
| --- | ---: | ---: | ---: |
| log_id | 147.407 | 147.437 | 1.000206x |
| device_id | 68.383 | 68.430 | 1.000681x |

The six-column sidecars total 368.345 MB with full-ID hashing and 368.422 MB with tail-eight hashing. The other four columns' descriptors and payload hashes match exactly between arms; the page-map bytes also match. Build totals are 20.124s full and 19.868s tail across the three files. Each sidecar was built once, so these build times are single observations rather than repeated build benchmarks.

The corpus contains 14,051,789 rows in 49 row groups. It is the revised three-source corpus from the preceding ID point benchmark: source 01 is December 5 11:00, while sources 02/03 are the captured December 5 23:00 replacement blocks. Original compressed column bytes, offsets, source identities, workload bytes and oracle rows are reused unchanged. Exact-ten-hit log cases occur only in source 01; underfilled case categories remain visible in the manifests.

Runs use CPU 8 on Intel Xeon Platinum 8457C, native Release `-O3 -DNDEBUG`, Arrow/Parquet 20, and the same FIDX static library and replay C++ object. A separately compiled C workload object changes exactly two pipeline literals. Index arm order alternates by trial/source/case; the shared scan arm always precedes the index arms. Cold means file eviction advice, warm means a second reopen without eviction. The host is shared, NUMA policy is default, and the frequency governor is unavailable. Trial ranges and physical read counters are preserved in results.json.

No real query/group requires fallback. Ordinary misses select zero rows and request zero Parquet data bytes. Selected pages are decoded in full. The snapshots have no native Parquet OffsetIndex; both sidecars use the identical derived page map. The measurements qualify this local replay and corpus.

```text
+----------------------------------+
| Full hash or tail-eight hash     |
+----------------------------------+
                 |
                 v
+----------------------------------+
| Candidate rows and Parquet pages |
+----------------------------------+
                 |
                 v
+----------------------------------+
| Full-ID equality recheck         |
| Identical ordered oracle rows    |
+----------------------------------+
```

The preserved tail executable is `8ff2bb9222a1d7d620979c03a93792ca902a63ae7d35b2157ef3f62d972ce692`; the full-hash experiment executable is `081a17ad4e9c59f751b4022c0681fbb847ba04989ff62be9202bfafbdc74b8bb`. The source revision is `a18ba4a38746e454f316d98c96a6ebc74d3dca00`. Results were independently regrouped, query-count checked and summarized again before publication. Synthetic verification covers empty/short/null IDs, suffix-sharing misses, repeated IDs, dictionary/plain pages, and a small fallback group.

Files: [results.json](results.json) contains raw records, per-source and pooled summaries, source manifests, storage accounting and build provenance. [evidence.tar.gz](evidence.tar.gz) contains the experiment scripts, exact two-literal pipeline patch, build commands/hashes, subprocess receipts and validation logs. No private query keys, source values, workload binaries, Parquet files or sidecars are published. Production sources are unchanged; changed production-line coverage is not applicable to this report-only experiment.
