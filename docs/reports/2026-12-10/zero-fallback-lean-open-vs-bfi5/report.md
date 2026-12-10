---
doc_id: fidx-zero-fallback-lean-open-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0030
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0030: Per-unit buffer resolution and lean open versus fresh BFI5 v2

On `f139d54`, **9/9** fresh FIDX sidecars matched [0029](../lossless-burr-12k-vs-bfi5/report.md) byte for byte; the SHA-256 hashes also matched. Source 02 Q6 and Q9 went from **12 to 0** split-buffer fallback preads; total traced preads went from **144 to 132**. FIDX stored **51,524,720 B** (1.3895× BFI5) and built in **22.865 s** versus **20.734 s** for fresh BFI5 v2.
Missed targets: FIDX build ≤ 22.8 s; Cold batch ≥ 2.80×; Warm paired wins 36/36; Warm Q2 < 0.390 ms; Warm batch ≥ 4.50×.

[Feedback 0030](../../../../feedback/0030-zero-fallback-lean-open.md) resolves each Ribbon unit against both buffers, collects section pointers in one pass, skips group allocation and parsing for GLOBAL, and batches Tier 2 writes in a 256 KiB buffer.

The campaign used 14,051,789 rows in 49 row groups on physical CPU 8. For each source, three fresh build pairs and three replay pairs alternated FIDX/BFI5, BFI5/FIDX, FIDX/BFI5. All replay trials used the third build pair. The runner requested eviction before cold reads; warm lifetimes reopened in the same process. Each trial total is a sum over all three sources. Scenario wins compare the two arm medians; paired wins compare each matched trial. Batch speedup uses the whole-batch replay.
The host reported `Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz`, SMT siblings `8,72`, and a one-minute system load of 1.71–3.59.

## Paired timings

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 12/12 | 36/36 | 7.089350 | 19.477310 | 2.7474× |
| warm | 12/12 | 35/36 | 1.781892 | 8.012130 | 4.4964× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Cold / warm paired wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 156.791 | 268.415 | 50.460 | 164.617 | 3/3 / 3/3 |
| Q1 | 133.818 | 302.058 | 77.133 | 250.025 | 3/3 / 3/3 |
| Q2 | 2.270 | 4.212 | 0.393 | 0.399 | 3/3 / 2/3 |
| Q3 | 118.387 | 2169.213 | 11.558 | 827.320 | 3/3 / 3/3 |
| Q4 | 4067.014 | 16348.780 | 800.413 | 6388.662 | 3/3 / 3/3 |
| Q5 | 60.715 | 104.750 | 0.402 | 4.742 | 3/3 / 3/3 |
| Q6 | 54.384 | 224.552 | 3.513 | 66.175 | 3/3 / 3/3 |
| Q7 | 593.140 | 907.401 | 421.593 | 698.453 | 3/3 / 3/3 |
| Q8 | 46.652 | 146.993 | 0.400 | 51.268 | 3/3 / 3/3 |
| Q9 | 64.258 | 86.598 | 9.250 | 31.765 | 3/3 / 3/3 |
| Q10 | 530.839 | 733.841 | 365.103 | 547.784 | 3/3 / 3/3 |
| Q11 | 18.065 | 18.837 | 0.390 | 3.210 | 3/3 / 3/3 |

Warm Q2 was **0.392615 ms** versus **0.398871 ms** for fresh BFI5. The FIDX trial totals were 0.392615, 0.391202, 0.398341 ms; BFI5's were 0.399629, 0.398871, 0.396924 ms.
Warm pairs FIDX did not win: Q2 trial 3.

| Warm Q2, FIDX phase | 0029 (ms) | 0030 (ms) |
| --- | ---: | ---: |
| Sidecar open | 0.018003 | 0.013938 |
| Column reader open | 0.011180 | 0.011088 |
| Index lookup | 0.001316 | 0.001470 |
| Parquet open | 0.012243 | 0.012301 |
| Footer identity | 0.069773 | 0.070032 |
| Total | 0.395653 | 0.392615 |

Phase medians are calculated independently. The phase comparison uses 0029's earlier campaign; the FIDX/BFI5 wins and speedups use the fresh pairs above.

## Wire format and traced reads

| Source | FIDX (B) | BFI5 (B) | FIDX SHA-256 matches to 0029 | Primary solves at seed 1 |
| --- | ---: | ---: | ---: | ---: |
| 01 | 16,831,792 | 12,007,936 | 3/3 | 60/60 |
| 02 | 17,437,163 | 12,520,608 | 3/3 | 68/68 |
| 03 | 17,255,765 | 12,552,992 | 3/3 | 68/68 |

The solver wrapper counted 196 primary solves, including 49 whose tables were later replaced by GLOBAL. Its three diagnostic sidecars matched the timed file hashes. The production replay used the ordinary uninstrumented library.

| Source 02 query | Cache | All preads, 0029 → 0030 | Split-buffer calls, 0029 → 0030 | Redundant bytes removed |
| --- | --- | ---: | ---: | ---: |
| Q6 | cold | 8 → 5 | 3 → 0 | 96 |
| Q6 | warm | 8 → 5 | 3 → 0 | 96 |
| Q9 | cold | 8 → 5 | 3 → 0 | 72 |
| Q9 | warm | 8 → 5 | 3 → 0 | 72 |

The separate trace covered 42 cold/warm sidecar lifetimes. The classifier locates each 0029 triplet in the stored block planes and checks that both buffers were filled before its reads. The eliminated reads account for 336 requested bytes. The ordered offsets and sizes of all other reads matched in 42/42 lifetimes.
Each first pread was 12,288 B. Separate BUCKETS and BUMP reads totaled 0 and 0; 6 GLOBAL tail reads remained.

## Build and acceptance

| FIDX build phase | 0029 median (s) | 0030 median (s) |
| --- | ---: | ---: |
| `decode_materialize_s` | 14.087450 | 13.993240 |
| `encode_s` | 2.563642 | 2.574348 |
| `remaining_s` | 6.338947 | 6.295754 |
| `elapsed_s` | 22.973090 | 22.864950 |

Remaining time is elapsed minus decode/materialize and encode, calculated per trial. It includes Tier 2 output and other unseparated work, so it is not an isolated write measurement.

The FIDX build trial totals were 22.94000, 22.86495, 22.81633 s; fresh BFI5's were 20.71727, 20.73358, 20.74928 s.

The campaign passed 702/702 exact ordered-row and digest checks, and 9/9 `fidx_verify_file` checks. Strict GCC 8 passed four DST seeds and five CTests with zero warnings. Explorer passed the parser test and 588/588 workload range comparisons against 0030 native, including 432 on striped columns.

A separate regression audit enumerated all 1,346 stored BUMP records. Across 6,764 matching rows in all groups, the 0030 native reader omitted 0 and Explorer omitted 0.

| Feedback target | Result |
| --- | --- |
| 702 exact replays and 9 file verifications | Pass |
| Strict GCC 8: four DST seeds, zero warnings; five CTests | Pass |
| Explorer: 588 native range comparisons | Pass |
| All nine FIDX builds byte-identical to 0029 | Pass |
| 51,524,720 B and 1.3895× BFI5 | Pass |
| 196/196 primary solves at seed 1 | Pass |
| Zero split-buffer fallback preads on source 02 Q6/Q9 | Pass |
| 144 → 132 total traced preads; remaining extents unchanged | Pass |
| FIDX build ≤ 22.8 s | Miss |
| Build remaining time below 0029 | Pass |
| Cold scenario wins 12/12 | Pass |
| Cold batch ≥ 2.80× | Miss |
| Warm scenario wins 12/12 | Pass |
| Warm paired wins 36/36 | Miss |
| Warm Q2 < 0.390 ms | Miss |
| Warm batch ≥ 4.50× | Miss |

[Results](results.json) include every timing pair, byte-identity check and pread extent. [Source provenance](source-provenance.json) binds the executable and corpus to the receipts. The [evidence archive](evidence.tar.gz) contains the key-free journal and checks. See [reproduction](reproduce.md).
