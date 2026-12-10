---
doc_id: fidx-lossless-burr-12k-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0029
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0029: Exact BUMP override, 12 KiB open, and 256 stripes versus fresh BFI5 v2

On `b1b4df6`, the exhaustive audit passed for **1,346 stored BUMP records**. Across all row groups, native and Explorer respectively omitted **0** and **0** of **6,764 exact matches**. FIDX stored **51,524,720 B** (1.389498× BFI5) and built in **22.973 s** versus **20.856 s** for fresh BFI5 v2.
Missed targets: FIDX build ≤ 22.6 s; Warm scenario wins 12/12; Warm paired wins 36/36; Warm Q2 < 0.385 ms; Warm batch ≥ 4.50×.

[Feedback 0029](../../../../feedback/0029-lossless-burr-12k-256fpblk.md) makes the exact BUMP record take precedence over any primary Ribbon tag, restores the 12 KiB open prefix, and moves to 256 stripes while deferring the trailing block planes.

The replay used 14,051,789 rows in 49 row groups on physical CPU 8. Each source had three fresh builds per arm; build and replay arm order was FIDX/BFI5, BFI5/FIDX, FIDX/BFI5. Queries used the third pair of files. Cold replays used the same eviction advice; warm replays reopened in the same process. Medians are computed over the three trial totals, each a sum over the sources.
The host reported `Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz`, SMT siblings `8,72`, and a one-minute load range of 1.48–3.38 during the run.

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 12/12 | 34/36 | 6.972860 | 19.719040 | 2.8280× |
| warm | 11/12 | 34/36 | 1.781382 | 8.007920 | 4.4953× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Cold / warm paired wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 157.663 | 262.283 | 50.436 | 165.246 | 3/3 / 3/3 |
| Q1 | 122.331 | 311.295 | 77.284 | 249.154 | 3/3 / 3/3 |
| Q2 | 2.354 | 4.235 | 0.396 | 0.395 | 3/3 / 1/3 |
| Q3 | 135.056 | 2156.271 | 11.571 | 828.839 | 3/3 / 3/3 |
| Q4 | 4091.731 | 16366.500 | 805.538 | 6392.210 | 3/3 / 3/3 |
| Q5 | 51.396 | 73.281 | 0.417 | 4.863 | 2/3 / 3/3 |
| Q6 | 48.497 | 256.889 | 3.530 | 66.059 | 3/3 / 3/3 |
| Q7 | 590.160 | 910.307 | 418.516 | 699.347 | 3/3 / 3/3 |
| Q8 | 46.640 | 138.541 | 0.398 | 50.860 | 3/3 / 3/3 |
| Q9 | 70.786 | 89.052 | 9.278 | 31.681 | 3/3 / 3/3 |
| Q10 | 545.333 | 727.785 | 369.012 | 551.869 | 3/3 / 3/3 |
| Q11 | 18.286 | 18.892 | 0.390 | 3.273 | 2/3 / 3/3 |

Warm Q2 was **0.395653 ms**. Warm queries with a paired loss: Q2 (1/3).
Its pooled median sidecar open was 0.018 ms, column-reader open was 0.011 ms, and Ribbon lookup was 0.001 ms. Phase medians are calculated independently.

## Exhaustive BUMP checks

The audit enumerates every stored record from each section and independently recovers its exact raw byte value and matching row positions from Parquet. It passes each key through the native prepared probe and single-group API and through Explorer's hex-input path. It checks containment of all matching rows, and compares the exact native and Explorer ranges in the BUMP record's own group.

| Source | BUMP records | Matching rows in stored groups | File-wide exact matches | Native prepared / scalar omissions in stored groups | Explorer omissions in stored groups |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 269 | 830 | 5,205 | 0 / 0 | 0 |
| 02 | 453 | 482 | 797 | 0 / 0 | 0 |
| 03 | 624 | 667 | 762 | 0 / 0 | 0 |

Explorer used the exact BUMP override on 1,346/1,346 records and matched native ranges on 1,346/1,346. The file-wide scan tested 4,785 additional matching rows in groups without a stored record for that key. The ten keys omitted in [0028](../nextgen-all4-vs-bfi5/report.md) were checked separately with the original values: 0 native and 0 Explorer omissions. The diagnostic sidecars matched the timed files byte for byte. The published receipts contain no raw key values.
The 0029 tables themselves contained 5 bumped keys whose unsolved primary Ribbon matched the fingerprint but returned the wrong tag. All were included in the passing audit, so this run exercised the override even on a primary fingerprint match.

## Layout and physical reads

| Source | Sidecar (B) | BUCKETS (B) | BUMP (B) | BUMP end offset | PAGE_MAP (B) | Separate GLOBAL tail (B) | Primary seed 1 solves |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 | 16,831,792 | 2,689 | 2,726 | 6,831 | 18,973 | 13,167 | 60 |
| 02 | 17,437,163 | 2,846 | 4,566 | 8,964 | 19,835 | 19,556 | 68 |
| 03 | 17,255,765 | 2,891 | 6,288 | 10,731 | 20,062 | 21,947 | 68 |

BUCKETS totaled 8,426 B and BUMP totaled 13,580 B. BUMP shrank by 7,236 B; total storage changed by +90,060 B versus 0028. There are 147 stored per-group primary descriptors. The byte-identical diagnostic build also counted the 49 `domain` solves later replaced by GLOBAL, for 196 solves in total. 194 could use BuRR, and 60 stored overflow records.

In 42 traced lifetimes the first pread was 12,288 B. There were 0 separate BUCKETS reads, 0 separate BUMP reads, and 0 targeted reads for higher-seed groups. `domain` GLOBAL still needed 6 tail preads. Total sidecar preads were 120 → 144 versus 0028.
The trace also contains 12 narrow primary reads in source 02 Q6, source 02 Q9. For these hits, the requested block planes span the prefetched buffer and the lazy trailing buffer. The reader checks those buffers separately and falls back to targeted reads. 12 of these reads request bytes already in the two buffers. The layout audit identifies the physical plane and group for each read; all use seed 1.

| Query | Source | 0028 Tier 2 (B) | 0029 Tier 2 (B) | 0029 stripes | 0029 trailing BLK left unread (B) |
| --- | --- | ---: | ---: | ---: | ---: |
| Q5 | 01 | 7,344 | 14,400 | 1 | 9,600 |
| Q5 | 02 | 7,200 | 15,048 | 1 | 10,032 |
| Q5 | 03 | 35,448 | 37,448 | 2 | 9,376 |
| Q8 | 01 | 8,768 | 17,728 | 1 | 8,864 |
| Q8 | 02 | 9,152 | 18,688 | 1 | 9,344 |
| Q8 | 03 | 28,344 | 19,032 | 1 | 9,408 |
| Q11 | 01 | 4,680 | 9,576 | 1 | 3,192 |
| Q11 | 02 | 12,576 | 9,576 | 1 | 3,192 |
| Q11 | 03 | 25,656 | 22,488 | 2 | 3,168 |

The table shows the cold trace, which was collected separately from the timed replay. Across all cold and warm Q5/Q8/Q11 cases, Tier 2 bytes went **278,336 → 327,968 B**. Fewer stripe crossings and fewer bytes are separate outcomes: each 256-way stripe is wider, and a multi-stripe read includes the block planes before the last stripe.
Source 03 Q5 used 2 stripes and requested 35,448 → 37,448 B versus 0028.
Source 03 Q11 used 2 stripes and requested 25,656 → 22,488 B versus 0028.

## Build and acceptance

| Phase | 0028 median (s) | 0029 median (s) |
| --- | ---: | ---: |
| `decode_materialize_s` | 13.985430 | 14.087450 |
| `encode_s` | 2.567034 | 2.563642 |
| `remaining_s` | 6.427056 | 6.338947 |
| `elapsed_s` | 22.979520 | 22.973090 |

The scored workload passed **702/702 exact ordered-row and digest checks** and **9/9 `fidx_verify_file`** checks. Strict GCC 8 passed four DST seeds and five CTests with no warnings. Explorer passed the parser test and **588/588** fixed workload range comparisons, including 432 striped checks. The standalone test created no threads. Replay uses the pinned allocator's startup statistics thread; native build and indexed replay added none.

| Target | Result |
| --- | --- |
| 702 exact replays and 9 file checks | Pass |
| Strict GCC 8: 4 DST seeds, zero warnings; 5 CTests | Pass |
| Explorer parser and 588 native range checks | Pass |
| Zero missing matches across every stored BUMP key | Pass |
| Both readers recover all ten 0028 false negatives | Pass |
| 196/196 primary solves at seed 1 | Pass |
| 12,288 B initial pread | Pass |
| BUCKETS and BUMP entirely inside 12 KiB | Pass |
| Zero separate BUCKETS or BUMP preads | Pass |
| Zero seed > 1 targeted reads | Pass |
| FIDX storage ≤ 51.65 MB | Pass |
| FIDX storage ≤ 1.393× BFI5 | Pass |
| FIDX build ≤ 22.6 s | Miss |
| Cold scenario wins 12/12 | Pass |
| Warm scenario wins 12/12 | Miss |
| Warm paired wins 36/36 | Miss |
| Warm Q2 < 0.385 ms | Miss |
| Cold batch ≥ 2.80× | Pass |
| Warm batch ≥ 4.50× | Miss |

[Results](results.json) include all pairs and audit counts. [Source provenance](source-provenance.json) binds the executable, corpus and receipts, and the [evidence archive](evidence.tar.gz) preserves the key-free journal, traces, profiles and audit programs. See [reproduction](reproduce.md).
