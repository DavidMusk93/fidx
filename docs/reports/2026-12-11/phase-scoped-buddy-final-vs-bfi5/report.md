---
doc_id: fidx-phase-scoped-buddy-final-bfi5-2026-12-11
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0038
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0038: Phase-scoped Buddy reuse versus fresh Tide BFI5 v2

On `664a1cc`, the highest observed FIDX build RSS was **522.89 MiB** (-5.77 MiB versus 0037). Fresh FIDX builds took **22.54318 s** at the median. FIDX won **12/12** warm scenarios by median and **36/36** paired warm trials.

Missed gates: Max peak RSS <= 515.0 MiB; Cold batch >= 2.80x.

[Feedback 0038](../../../../feedback/0038-phase-scoped-buddy-reuse-final-rss.md) shortens scratch lifetimes inside `encode_group_entries()`. The sort path returns `sort_tmp` before allocating `kv1`; after deduplication the writer returns `entries` and `page_ends` before building the first Ribbon. The writer releases `kv1` after the first Ribbon and before the second. Returning a block to the Buddy free list makes it available for reuse and leaves its pages mapped. Peak RSS measures the whole process, so it does not establish which blocks were reused or directly measure the proposed 32 MiB drop in simultaneous scratch.

The three real captures held 14,051,789 rows in 49 row groups. The campaign ran on physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T07:17:21+00:00 through 2026-12-11T07:35:08+00:00; one-minute host load ranged from 1.50 to 2.79. Each source had three fresh build pairs and three replay trials with alternating arm order. The third build pair supplied every replay. Cold replay requested eviction; warm replay reopened inside the same process. A trial total sums three source times. Wins by median compare the two arm medians; paired wins compare matched trials. Batch replays are measured separately.

## Fresh builds and peak RSS

| Arm | Median build (s) | Median process wall (s) | Source 01 max (MiB) | Source 02 max (MiB) | Source 03 max (MiB) | Overall max (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX 0038 | 22.54318 | 22.63309 | 522.89 | 449.45 | 428.98 | 522.89 |
| Fresh Tide BFI5 v2 | 20.67091 | 20.74053 | 489.51 | 418.95 | 388.65 | 489.51 |
| FIDX 0037 (published) | 22.62731 | 22.71848 | 528.66 | 462.84 | 441.80 | 528.66 |
| FIDX 0036 (published) | 22.87195 | 22.97126 | 547.96 | 570.37 | 498.86 | 570.37 |
| FIDX 0034 (RSS control) | 23.00536 | 23.10535 | 514.59 | 497.79 | 468.05 | 514.59 |

RSS is Linux `wait4().ru_maxrss` on each of nine individual build processes per arm. The maxima include Arrow and the adapter. 0038 peaked on source 01 (+7.89 MiB versus the 515.0 MiB cap). Its overall peak changed by **+8.29 MiB** versus the supplemental [0034](../../2026-12-10/prefix-48k-vs-bfi5/report.md) binary run published in [0036](../buddy-arena-zero-alloc-vs-bfi5/report.md) and **+33.38 MiB** versus fresh BFI5 v2. Sources that did not beat the matching 0034 run: 01 (+8.29 MiB).

The 22.85 s gate uses the stock adapter timer used in the prior reports: [0033](../../2026-12-10/warm-regression-fix-vs-bfi5/report.md) 22.75502 s, 0034 22.78298 s, 0036 22.87195 s, and [0037](../rg-scoped-buddy-rss-vs-bfi5/report.md) 22.62731 s. Full process wall time, including startup and verification, **passed the 22.85 s limit** at **22.63309 s**. Both timings take the median of three sums over sources.

| Stock build phase (s) | 0034 FIDX | 0037 FIDX | 0038 FIDX | Fresh BFI5 v2 |
| --- | ---: | ---: | ---: | ---: |
| Decode and materialize | 13.94845 | 13.92187 | 13.91275 | 13.88812 |
| Encode | 2.55659 | 2.52801 | 2.51626 | 5.22822 |
| Other, including publish | 6.28460 | 6.18333 | 6.11109 | 1.55496 |

The stock adapter does not time publish separately. The FIDX encode counter covers ingest via `fidx_col_writer_add()`. Writer setup, row-group finalization, and publish are included in the residual, computed per trial. The phase medians need not add to the build median.

## Replay performance

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 33/36 | 7.014270 | 19.616030 | 2.796589x |
| warm | 12/12 | 36/36 | 1.775202 | 7.989000 | 4.500333x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 162.022 | 272.405 | 50.261 | 163.847 | 3/3 / 3/3 |
| Q1 | 123.665 | 299.833 | 76.878 | 248.808 | 3/3 / 3/3 |
| Q2 | 2.493735 | 4.313590 | 0.368586 | 0.389277 | 3/3 / 3/3 |
| Q3 | 108.100 | 2185.764 | 11.410 | 830.338 | 3/3 / 3/3 |
| Q4 | 4042.431 | 16273.840 | 799.566 | 6390.413 | 3/3 / 3/3 |
| Q5 | 66.718 | 120.823 | 0.401 | 4.799 | 3/3 / 3/3 |
| Q6 | 67.392 | 335.325 | 3.358 | 65.867 | 3/3 / 3/3 |
| Q7 | 609.417 | 976.127 | 420.013 | 695.513 | 3/3 / 3/3 |
| Q8 | 48.279 | 234.538 | 0.401 | 50.756 | 3/3 / 3/3 |
| Q9 | 88.415 | 140.425 | 9.040 | 31.758 | 3/3 / 3/3 |
| Q10 | 539.198 | 734.402 | 367.917 | 550.512 | 3/3 / 3/3 |
| Q11 | 22.114 | 18.935 | 0.384 | 3.240 | 0/3 / 3/3 |

Pairs without a FIDX win: cold Q11 trial 1 (22.113566 vs 18.720180 ms); cold Q11 trial 2 (21.192115 vs 18.935010 ms); cold Q11 trial 3 (25.587073 vs 19.020270 ms).

Warm Q2 was **0.368586 ms**. Across the three sources, independent phase medians were 12.497 us for sidecar open, 1.358 us for column open and bookkeeping, and 3.058 us for lookup, including the GLOBAL read.

## Sidecar reads

Separate `strace` runs covered **72 lifetimes**: all 12 queries, three sources, and both cache states. They recorded **474** sidecar preads, including **0** split-buffer fallbacks and 0 targeted BLK preads. Every read matched the corresponding 0037 extent.

| Q2 source | Cold GLOBAL bytes | Warm GLOBAL bytes |
| --- | ---: | ---: |
| 01 | 576 | 576 |
| 02 | 624 | 624 |
| 03 | 624 | 624 |

The largest GLOBAL probe read **624 B** against a 640 B cap. This counts follow-up bytes after the 12 KiB opener.

## Correctness and storage

The library and stock adapter used pure GCC/G++ 8.3.0 with `-Werror`, without source edits or a Clang fallback. Strict `make test` passed all four DST seeds and the shared library built; CMake built `arena.c` and passed 5/5 CTests. A separate FIL-C correctness check passed the same four DST seeds and did not supply the timed binary. Indexed replays used one 65,536 B footer read per source, shared between parsing and the identity check.

Ordered rows and digests matched in **702/702** replays and **9/9** physical sidecars passed native verification. Explorer matched **588/588** native ranges. The exhaustive BUMP audit covered 1,346 stored records and 6,764 matching row occurrences, with **0** native and **0** Explorer omissions.

FIDX used **51,568,530 B** versus 37,081,536 B for BFI5 (1.390679x). Direct file comparisons matched **9/9** against 0033, **9/9** against 0034, **9/9** against 0036, **9/9** against 0037.

## Acceptance gates

| Gate | Result |
| --- | --- |
| GCC/G++ 8.3 -Werror make test (4 DST seeds) and shared library | PASS |
| GCC 8.3 CMake and 5/5 CTests | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact ordered-row and digest replays; 9 sidecar verifications | PASS |
| 588/588 Explorer-native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 51,568,530 B; all 9 files match 0033, 0034, 0036 and 0037 | PASS |
| GLOBAL per Q2 lookup <= 640 B | PASS |
| Zero split-buffer fallback preads | PASS |
| Max peak RSS <= 515.0 MiB | **MISS** |
| Fresh build <= 22.85 s (stock adapter timer) | PASS |
| Cold batch >= 2.80x | **MISS** |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| Warm Q2 <= 0.380 ms | PASS |
| Warm batch >= 4.48x | PASS |

See [per-trial results](results.json), [source provenance](source-provenance.json), and [reproduction instructions](reproduce.md).
