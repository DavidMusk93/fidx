# FIDX ID point queries, 2026-12-08

Both `log_id` and `device_id` use `h(sub(r,-8,8))`: hash the final eight bytes, then recheck full-value equality. The measured workload contains only one-term ID equality queries. All 300 cold/warm scan/index records passed exact ordered-row, count, digest, and declared-query-count checks.

## Real corpus and workload

Three verified sealed TLB snapshots contain 14,051,789 rows across 49 row groups. Source 01 is the original December 5 11:00 block (4,500,000 rows); the original source 02/03 blocks expired before capture. Their replacements are December 5 23:00 blocks on data02 (4,707,060 rows) and data03 (4,844,729 rows). This is a revised corpus, not a direct four-versus-six-column comparison with the earlier report.

Each projection preserves the source's compressed column bytes and row positions, with unchanged source identities and matching range SHA-256 receipts. Arrow independently decoded every captured column and found no nulls in the real snapshots. Synthetic tests separately cover null and empty values.

The 113 point queries comprise 38/37/38 queries per source: absent IDs, full values absent but sharing a present eight-byte suffix, and exact one-hit/ten-hit IDs. Categories requested six cases each. Exact ten-hit log IDs were available only in source 01 (1 qualifying key); each source has at least one exact ten-hit device ID. Underfilled categories remain visible in the manifests.

## Measurements

Three paired trials ran on CPU 8 of `Intel(R) Xeon(R) Platinum 8457C`. Cold runs use file eviction advice; warm runs reopen without eviction. The table sums the participating sources within each trial, then takes the median scan/index ratio. Isolated results use one deterministic representative per column/category/source; they are not percentiles over all queries.

| Case | Sources | Cold speedup | Warm speedup | Compressed bytes avoided |
| --- | ---: | ---: | ---: | ---: |
| log_id / absent | 3 | 19.4x | 625.2x | 100.0% |
| log_id / suffix_alias_absent | 3 | 15.7x | 87.3x | 99.1% |
| log_id / exact_1_hit | 3 | 8.5x | 22.1x | 95.8% |
| log_id / exact_10_hit | 1 | 12.5x | 45.1x | 98.2% |
| device_id / absent | 3 | 14.6x | 424.6x | 100.0% |
| device_id / suffix_alias_absent | 3 | 9.5x | 26.4x | 96.7% |
| device_id / exact_1_hit | 3 | 8.8x | 30.1x | 97.3% |
| device_id / exact_10_hit | 3 | 9.2x | 27.3x | 96.7% |
| batch | 3 | 2.9x | 9.4x | 91.2% |

Across individual sources, isolated warm one-hit `log_id` queries take 2.05-24.66 ms (8.5-106.4x speedup), and `device_id` queries take 4.54-5.92 ms (26.8-36.6x). Ordinary misses request zero Parquet data bytes and decode zero rows. Suffix-sharing misses return candidates and still correctly yield no matches.

The source-01 one-hit log query returns 126 suffix candidates but one true match, reads 2,186,849 compressed bytes and decodes 472,032 row positions. Its scan reads 19,458,940 bytes and decodes 4,500,000 positions. This shows the effect of suffix selectivity and page granularity on real latency.

The batch combines independent point queries; it contains no conjunction. Summed batch compressed requests fall from 121,767,390 to 10,658,794 bytes. No real query/group required fallback.

## Scope and limits

Row selections drive page pruning before Parquet rechecking. Selected pages are decoded in full; this does not measure a decoder that reads only the selected rows within a page. The snapshots have no native Parquet OffsetIndex, so build records its own page map. Both arms read only the ID columns during replay.

The sidecar still contains all six indexed columns, totaling 368,421,789 bytes, with 125,352 page-map bytes. Build takes 6.57-6.59 seconds per source. Those are six-column storage/build costs, not isolated two-ID costs. Measured replay uses the same current FIDX library and source-bound sidecar for both IDs.

The host is shared and arm order is fixed (scan before index). NUMA allocation policy is default; the frequency governor is unavailable. Cold physical read counters, per-source medians and trial ranges are preserved in results.json; these measurements are local performance evidence, not a production rollout estimate.

## Verification

Native CTest 5/5, Python preparation/replay/runner checks 8/8, and Fil-C CTest 5/5 pass. C++ diff lint and formatting pass. GCC gcov plus Python trace measured changed executable production-line coverage of 351/370 (94.9%). Declarations, comments and CMake configuration are not executable-line denominators. Coverage details and uncovered lines are preserved.

The final checker reapplied the strengthened query-count guard to all original records. The Release replay SHA-256 remains `8ff2bb9222a1d7d620979c03a93792ca902a63ae7d35b2157ef3f62d972ce692` after formatting. No benchmark key values or decoded source data are included in these deliverables.

Code is committed and verified on the remote `bench-id-tail8-point-20261208` branch at `a18ba4a38746e454f316d98c96a6ebc74d3dca00`.

Files: results.json contains records, source manifests, provenance and pooled summaries; evidence.tar.gz contains receipts, validation logs and coverage evidence.
