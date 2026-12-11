---
doc_id: fidx-rg-scoped-buddy-rss-bfi5-2026-12-11
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0037
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0037: Row-group scratch release versus fresh Tide BFI5 v2

On `48313e7`, the highest observed FIDX build RSS was **528.66 MiB** (-41.71 MiB versus 0036). Fresh FIDX builds took **22.62731 s** at the median. FIDX won **12/12** warm scenarios by median and **36/36** paired warm trials.

Missed gates: Max peak RSS <= 515.0 MiB.

[Feedback 0037](../../../../feedback/0037-rg-scoped-buddy-release-peak-rss.md) releases seven classes of scratch at the end of each row group and calls `fx_xxh3()` directly for unsliced keys. The four writers stay alive through publish; inactive writers can now give scratch back to the arena for use by the next column. Peak RSS measures the whole process and cannot attribute resident pages to individual buffers.

The three real captures held 14,051,789 rows in 49 row groups. The campaign ran on physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T06:39:10+00:00 through 2026-12-11T06:56:38+00:00; one-minute host load ranged from 2.77 to 3.79. Each source had three fresh build pairs and three replay trials with alternating arm order. The third build pair supplied every replay. Cold replay requested eviction; warm replay reopened inside the same process. A trial total sums three source times. Wins by median compare the two arm medians; paired wins compare matched trials. Batch replays are measured separately.

## Fresh builds and peak RSS

| Arm | Median build (s) | Median process wall (s) | Source 01 median peak (MiB) | Source 02 (MiB) | Source 03 (MiB) | Max peak (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX 0037 | 22.62731 | 22.71848 | 528.54 | 462.61 | 441.70 | 528.66 |
| Fresh Tide BFI5 v2 | 20.70020 | 20.76906 | 489.43 | 418.89 | 388.45 | 489.51 |
| FIDX 0036 (published) | 22.87195 | 22.97126 | 547.76 | 570.17 | 498.65 | 570.37 |
| FIDX 0034 (RSS control) | 23.00536 | 23.10535 | 514.57 | 497.79 | 467.67 | 514.59 |

RSS is Linux `wait4().ru_maxrss` on each of nine individual build processes per arm. The maximum and per-source medians include Arrow and the adapter. 0037 changed peak RSS by **+14.06 MiB** versus the supplemental [0034](../../2026-12-10/prefix-48k-vs-bfi5/report.md) binary run published in [0036](../buddy-arena-zero-alloc-vs-bfi5/report.md) and **+39.14 MiB** versus fresh BFI5 v2. Stretch: MISS for <= 490 MiB; MISS for a lower peak than fresh BFI5.

The 0036 maximum was on source 02; its peak changed from 570.37 to 462.84 MiB. The 0037 maximum was on source 01.

The 22.85 s gate uses the stock adapter timer used in the prior reports: [0033](../../2026-12-10/warm-regression-fix-vs-bfi5/report.md) 22.75502 s, 0034 22.78298 s, and 0036 22.87195 s. Full process wall time, including startup and verification, **passed the 22.85 s limit** at **22.71848 s**. Both timings take the median of three sums over sources.

| Stock build phase (s) | 0034 FIDX | 0036 FIDX | 0037 FIDX | Fresh BFI5 v2 |
| --- | ---: | ---: | ---: | ---: |
| Decode and materialize | 13.94845 | 14.02762 | 13.92187 | 13.91585 |
| Encode | 2.55659 | 2.56906 | 2.52801 | 5.23004 |
| Other, including publish | 6.28460 | 6.27527 | 6.18333 | 1.55328 |

The stock adapter does not time publish separately. The FIDX encode counter covers ingest via `fidx_col_writer_add()`. Writer setup, row-group finalization, and publish are included in the residual, computed per trial. The phase medians need not add to the build median.

## Replay performance

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 35/36 | 6.898330 | 19.417870 | 2.814865x |
| warm | 12/12 | 36/36 | 1.780616 | 7.995350 | 4.490216x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 160.266 | 281.064 | 50.013 | 163.693 | 3/3 / 3/3 |
| Q1 | 122.194 | 311.211 | 76.856 | 248.976 | 3/3 / 3/3 |
| Q2 | 2.439646 | 4.233420 | 0.368539 | 0.388881 | 3/3 / 3/3 |
| Q3 | 118.594 | 2206.858 | 11.405 | 827.728 | 3/3 / 3/3 |
| Q4 | 4021.598 | 16305.720 | 797.536 | 6384.962 | 3/3 / 3/3 |
| Q5 | 80.427 | 123.380 | 0.404 | 4.775 | 3/3 / 3/3 |
| Q6 | 75.301 | 349.359 | 3.354 | 66.000 | 3/3 / 3/3 |
| Q7 | 605.620 | 960.155 | 417.949 | 696.133 | 3/3 / 3/3 |
| Q8 | 47.655 | 205.057 | 0.391 | 50.718 | 3/3 / 3/3 |
| Q9 | 80.549 | 143.495 | 9.016 | 31.584 | 3/3 / 3/3 |
| Q10 | 543.579 | 735.059 | 365.461 | 548.120 | 3/3 / 3/3 |
| Q11 | 22.529 | 18.946 | 0.385 | 3.239 | 2/3 / 3/3 |

Pairs without a FIDX win: cold Q11 trial 3 (22.529214 vs 18.945960 ms).

Warm Q2 was **0.368539 ms**. Across the three sources, independent phase medians were 12.809 us for sidecar open, 1.371 us for column open and bookkeeping, and 2.892 us for lookup, including the GLOBAL read.

## Sidecar reads

Separate `strace` runs covered **72 lifetimes**: all 12 queries, three sources, and both cache states. They recorded **474** sidecar preads, including **0** split-buffer fallbacks and 0 targeted BLK preads. Every read matched the corresponding 0036 extent.

| Q2 source | Cold GLOBAL bytes | Warm GLOBAL bytes |
| --- | ---: | ---: |
| 01 | 576 | 576 |
| 02 | 624 | 624 |
| 03 | 624 | 624 |

The largest GLOBAL probe read **624 B** against a 640 B cap. This counts follow-up bytes after the 12 KiB opener.

## Correctness and storage

The library and stock adapter used pure GCC/G++ 8.3.0 with `-Werror`, without source edits or a Clang fallback. Strict `make test` passed all four DST seeds and the shared library built; CMake built `arena.c` and passed 5/5 CTests. A separate FIL-C correctness check passed the same four DST seeds and did not supply the timed binary. Indexed replays used one 65,536 B footer read per source, shared between parsing and the identity check.

Ordered rows and digests matched in **702/702** replays and **9/9** physical sidecars passed native verification. Explorer matched **588/588** native ranges. The exhaustive BUMP audit covered 1,346 stored records and 6,764 matching row occurrences, with **0** native and **0** Explorer omissions.

FIDX used **51,568,530 B** versus 37,081,536 B for BFI5 (1.390679x). Direct file comparisons matched **9/9** against 0033, **9/9** against 0034, **9/9** against 0036.

## Acceptance gates

| Gate | Result |
| --- | --- |
| GCC/G++ 8.3 -Werror make test (4 DST seeds) and shared library | PASS |
| GCC 8.3 CMake and 5/5 CTests | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact ordered-row and digest replays; 9 sidecar verifications | PASS |
| 588/588 Explorer-native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 51,568,530 B; all 9 files match 0033, 0034 and 0036 | PASS |
| GLOBAL per Q2 lookup <= 640 B | PASS |
| Zero split-buffer fallback preads | PASS |
| Max peak RSS <= 515.0 MiB | **MISS** |
| Fresh build <= 22.85 s (stock adapter timer) | PASS |
| Cold batch >= 2.80x | PASS |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| Warm Q2 <= 0.380 ms | PASS |
| Warm batch >= 4.48x | PASS |

See [per-trial results](results.json), [source provenance](source-provenance.json), and [reproduction instructions](reproduce.md).
