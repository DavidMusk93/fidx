---
doc_id: fidx-nextgen-all4-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0028
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0028: Four compression changes versus fresh BFI5 v2

`af38719` used **51,434,660 B** (1.387069× BFI5) and built in **22.980 s** versus **20.762 s** for fresh BFI5 v2. The cold and warm medians won **11/12** and **12/12** scenarios.
A separate audit found **10 missing matches** on bumped keys outside the timed workload.

This run evaluates [feedback 0028](../../../../feedback/0028-nextgen-compression-all4.md). The replay used 14,051,789 rows in 49 row groups across three Parquet sources, physical CPU 8, and three fresh build and replay pairs per source. The order was FIDX/BFI5, BFI5/FIDX, FIDX/BFI5 in both build and query. Cold replays used the same eviction advice and warm replays reopened in the same process. Trial totals sum the three sources; reported medians are across the three totals.

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Batch speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 34/36 | 6.891240 | 19.520900 | 2.8327× |
| warm | 12/12 | 35/36 | 1.777754 | 8.010060 | 4.5057× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Cold / warm paired wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 138.326 | 260.461 | 50.411 | 163.942 | 3/3 / 3/3 |
| Q1 | 122.851 | 310.838 | 77.331 | 248.652 | 3/3 / 3/3 |
| Q2 | 2.463 | 4.337 | 0.390 | 0.392 | 3/3 / 2/3 |
| Q3 | 144.241 | 2167.353 | 13.860 | 829.179 | 3/3 / 3/3 |
| Q4 | 4098.738 | 16342.800 | 800.685 | 6385.819 | 3/3 / 3/3 |
| Q5 | 49.201 | 79.057 | 0.413 | 4.788 | 3/3 / 3/3 |
| Q6 | 46.251 | 229.526 | 3.486 | 65.967 | 3/3 / 3/3 |
| Q7 | 586.951 | 913.362 | 418.349 | 696.511 | 3/3 / 3/3 |
| Q8 | 48.725 | 140.924 | 0.398 | 50.893 | 3/3 / 3/3 |
| Q9 | 80.584 | 112.157 | 9.211 | 31.919 | 3/3 / 3/3 |
| Q10 | 535.234 | 734.535 | 367.635 | 550.254 | 3/3 / 3/3 |
| Q11 | 21.079 | 18.887 | 0.386 | 3.260 | 1/3 / 3/3 |

Cold Q11 was the only median loss. Warm Q2 won two of three pairs and missed the 0.385 ms target. The cold batch passed its 2.80× target; the warm batch missed 4.52×.

## Compressed sections and GLOBAL

| Source | FIDX bytes | BUCKETS Δ+LEB128 (B) | BUMP (B) | PAGE_MAP stored / raw (B) | LZ4 ratio | GLOBAL (B) | GLOBAL bytes beyond prefix |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 | 16,802,098 | 2,689 | 4,712 | 18,973 / 33,136 | 1.746× | 18,624 | 11,057 |
| 02 | 17,405,945 | 2,846 | 6,876 | 19,835 / 34,616 | 1.745× | 22,880 | 17,770 |
| 03 | 17,226,617 | 2,891 | 9,228 | 20,062 / 34,928 | 1.741× | 23,504 | 20,791 |
| Total | 51,434,660 | 8,426 | 20,816 | 58,870 / 102,680 | 1.744× | 65,008 | 49,618 |

Total storage fell by **784,792 B** versus 0026.

A reference `liblz4` decoder reproduced the raw 0026 PAGE_MAP byte for byte for all three sources. The independent decoder also checked each Delta+LEB128 BUCKETS record against its Parquet page boundaries and every BUMP record for sort order and fingerprint consistency.

| Source | `domain` `D_file` | `D_sum` | `D_file / D_sum` | Global estimate / per-group bytes | GLOBAL triggered? |
| --- | ---: | ---: | ---: | ---: | --- |
| 01 | 5,784 | 21,333 | 27.1129% | 18,624 / 28,152 | Yes |
| 02 | 6,586 | 25,377 | 25.9526% | 22,880 / 33,408 | Yes |
| 03 | 6,795 | 26,428 | 25.7114% | 23,712 / 34,560 | Yes |

`domain` was the only column promoted. Counting actual distinct values and their writer hashes produced the same cardinalities. The estimate cleared the writer's 85% storage gate on all sources. BUCKETS and BUMP fit in the 16 KiB open prefix and needed no separate reads. GLOBAL did not: the traces contain **6 GLOBAL tail preads**. Each cold and warm Q2 opened the sidecar and read the missing GLOBAL tail, for 2/2/2 preads across the three sources.

All **196 primary solves** finished at seed 1. Because GLOBAL replaces 49 `domain` descriptors, the sidecars retain **147** primary descriptors plus three GLOBAL descriptors. An instrumented build reproduced each timed sidecar byte for byte and recorded the discarded domain solves. BuRR was eligible for 194 tables and bumped equations in 73. BUMP stores **2,067** equations out of **29,961,938** (0.0069%).

## FP-only miss reads

The [0026 control](../512-stripes-1036-ov-vs-bfi5/report.md) read interleaved FP and BLK planes. The table compares one cold trace per source and query. Warm geometry was checked separately.

| Query | Source | 0026 Tier 2 (B) | 0028 Tier 2 (B) | 0028 mode | Change vs. 0026 |
| --- | --- | ---: | ---: | --- | ---: |
| Q5 | 01 | 12,600 | 7,344 | FP only | -41.7% |
| Q5 | 02 | 12,600 | 7,200 | FP only | -42.9% |
| Q5 | 03 | 12,120 | 35,448 | Multi-stripe | +192.5% |
| Q8 | 01 | 13,440 | 8,768 | FP only | -34.8% |
| Q8 | 02 | 14,400 | 9,152 | FP only | -36.4% |
| Q8 | 03 | 29,016 | 28,344 | Multi-stripe | -2.3% |
| Q11 | 01 | 6,432 | 4,680 | FP only | -27.2% |
| Q11 | 02 | 6,336 | 12,576 | Multi-stripe | +98.5% |
| Q11 | 03 | 6,816 | 25,656 | Multi-stripe | +276.4% |

**10/18** cold/warm miss cases were FP-only. Their bytes fell 37.5% in aggregate versus 0026 (27.2%–42.9% by window), or 35.2% against the same 0028 stripes with BLK included. Across all three miss queries and all sources, bytes were **227,520 → 278,336 B**; the multi-stripe cases do not get the single-stripe FP-only benefit.

That is a 22.3% increase across all 18 miss trace cases.

Across all 42 traced lifetimes, there were 0 extra BUCKETS, 0 extra BUMP, and 0 seed > 1 targeted preads. Total sidecar preads were 118 → 120. The layout-derived windows matched the native I/O. Tracing and build profiling ran separately from scored pairs.

## Build phases

| Phase | 0026 median (s) | 0028 median (s) |
| --- | ---: | ---: |
| `decode_materialize_s` | 14.068960 | 13.985430 |
| `encode_s` | 2.578136 | 2.567034 |
| `remaining_s` | 6.043852 | 6.427056 |
| `elapsed_s` | 22.724620 | 22.979520 |

The remaining phase includes Ribbon solving and publication. This comparison changes four mechanisms at once, so differences in total build time cannot be attributed to BuRR alone.

## Verification

**702/702 exact ordered-row and digest checks**, **9/9 `fidx_verify_file`** checks, **4/4 strict GCC 8 DST seeds** with zero warnings, and **5/5 CTests** passed. Explorer passed its parser test plus **588/588 native range comparisons**, including 432 striped cases. Warm Q2 was 0.389780 ms.

The extra BUMP audit decoded all 2,067 stored overflow equations. For 10 keys, the primary Ribbon matched the fingerprint but returned a different tag from the exact BUMP record. The reader consults BUMP only after a primary fingerprint miss. An independent Parquet read found the exact matching rows; the native prepared probe and range callback omitted 10 of them across the three sources. The fixed benchmark and Explorer samples did not include these keys. The exactness claim is limited to the scored workload; the report does not qualify 0028 as generally lossless.

The standalone native test created no threads. The same pinned allocator creates a statistics thread before either replay does work; the native build and indexed replay create no additional thread.

| Target | Result |
| --- | --- |
| 702 exact replays and 9 file checks | Pass |
| Strict GCC 8 and 5 CTests | Pass |
| Explorer parser and 588 native range checks | Pass |
| Supplemental bumped-key lookup includes every matching row | Miss |
| 196/196 primary solves at seed 1 | Pass |
| 16,384 B initial pread | Pass |
| BUCKETS, BUMP and GLOBAL entirely inside 16 KiB | Miss |
| Zero extra BUCKETS or BUMP preads | Pass |
| Zero separate GLOBAL preads | Miss |
| Zero seed > 1 targeted reads | Pass |
| PAGE_MAP LZ4 ratio > 2.0× on each file | Miss |
| FP-only miss Tier 2 bytes down 25–40% versus 0026 | Pass |
| FIDX storage ≤ 51.60 MB | Pass |
| FIDX storage ≤ 1.392× BFI5 | Pass |
| FIDX build ≤ 22.4 s | Miss |
| Cold scenario wins 12/12 | Miss |
| Warm scenario wins 12/12 | Pass |
| Warm paired wins 36/36 | Miss |
| Warm Q2 < 0.385 ms | Miss |
| Cold batch ≥ 2.80× | Pass |
| Warm batch ≥ 4.52× | Miss |

[Results](results.json) include every pair. [Source provenance](source-provenance.json) binds the checks to the measured binary. The [evidence archive](evidence.tar.gz) contains the key-free journal, layout and solver audits, profiles and trace receipts. See [reproduction](reproduce.md).
