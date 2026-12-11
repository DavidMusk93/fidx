---
doc_id: fidx-zero-thrift-and-pushdown-plan-bfi5-2026-12-11
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0039
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0039: Zero-Thrift open and pushdown plans versus fresh Tide BFI5 v2

On `f6f1ed7`, the stock adapter matched **702/702** exact replays and won **12/12** warm scenarios by median and **36/36** paired warm trials. Cold and warm batch speedups were **2.850019x** and **4.496000x**. Fresh build took **22.53518 s** at the median with **522.93 MiB** maximum RSS.

Missed gates: Max peak RSS <= 515.0 MiB.

[Feedback 0039](../../../../feedback/0039-zero-thrift-and-pushdown-plan.md) adds trusted and raw Parquet open paths, column stats, and predicate plans while keeping the wire format unchanged. The scored comparison uses the stock single-read adapter. Separate real-corpus tests exercise the additive APIs and measure the zero-hit path.

The three real captures held 14,051,789 rows in 49 row groups. The campaign ran on physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T07:42:59+00:00 through 2026-12-11T08:00:48+00:00; one-minute host load ranged from 1.58 to 3.01. Each source had three fresh build pairs and three replay trials with alternating arm order. The third build pair supplied every replay. Cold replay requested eviction; warm replay reopened inside the same process. A trial total sums three source times. Wins by median compare the two arm medians; paired wins compare matched trials. Batch replays are measured separately.

## Fresh builds and peak RSS

| Arm | Median build (s) | Median process wall (s) | Source 01 max (MiB) | Source 02 max (MiB) | Source 03 max (MiB) | Overall max (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX 0039 | 22.53518 | 22.62446 | 522.93 | 449.46 | 428.62 | 522.93 |
| Fresh Tide BFI5 v2 | 20.71090 | 20.78034 | 489.41 | 419.16 | 388.63 | 489.41 |
| FIDX 0038 (published) | 22.54318 | 22.63309 | 522.89 | 449.45 | 428.98 | 522.89 |
| FIDX 0037 (published) | 22.62731 | 22.71848 | 528.66 | 462.84 | 441.80 | 528.66 |
| FIDX 0036 (published) | 22.87195 | 22.97126 | 547.96 | 570.37 | 498.86 | 570.37 |
| FIDX 0034 (RSS control) | 23.00536 | 23.10535 | 514.59 | 497.79 | 468.05 | 514.59 |

RSS is Linux `wait4().ru_maxrss` on each of nine individual build processes per arm. The maxima include Arrow and the adapter. 0039 peaked on source 01 (+7.93 MiB versus the 515.0 MiB cap). Its overall peak changed by **+0.05 MiB** versus [0038](../phase-scoped-buddy-final-vs-bfi5/report.md), **+8.34 MiB** versus the supplemental [0034](../../2026-12-10/prefix-48k-vs-bfi5/report.md) binary run published in [0036](../buddy-arena-zero-alloc-vs-bfi5/report.md) and **+33.53 MiB** versus fresh BFI5 v2. Sources that did not beat the matching 0034 run: 01 (+8.34 MiB).

The 22.85 s gate uses the stock adapter timer used in the prior reports: [0033](../../2026-12-10/warm-regression-fix-vs-bfi5/report.md) 22.75502 s, 0034 22.78298 s, 0036 22.87195 s, [0037](../rg-scoped-buddy-rss-vs-bfi5/report.md) 22.62731 s, and 0038 22.54318 s. Full process wall time, including startup and verification, **passed the 22.85 s limit** at **22.62446 s**. Both timings take the median of three sums over sources.

| Stock build phase (s) | 0034 FIDX | 0038 FIDX | 0039 FIDX | Fresh BFI5 v2 |
| --- | ---: | ---: | ---: | ---: |
| Decode and materialize | 13.94845 | 13.91275 | 13.89627 | 13.92116 |
| Encode | 2.55659 | 2.51626 | 2.51615 | 5.23278 |
| Other, including publish | 6.28460 | 6.11109 | 6.11939 | 1.55738 |

The stock adapter does not time publish separately. The FIDX encode counter covers ingest via `fidx_col_writer_add()`. Writer setup, row-group finalization, and publish are included in the residual, computed per trial. The phase medians need not add to the build median.

## Replay performance

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 34/36 | 6.942430 | 19.786060 | 2.850019x |
| warm | 12/12 | 36/36 | 1.781519 | 8.009710 | 4.496000x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 171.935 | 278.209 | 50.028 | 163.749 | 3/3 / 3/3 |
| Q1 | 133.081 | 299.824 | 77.192 | 248.776 | 3/3 / 3/3 |
| Q2 | 2.475389 | 4.265560 | 0.371067 | 0.393943 | 3/3 / 3/3 |
| Q3 | 110.637 | 2225.033 | 11.451 | 828.609 | 3/3 / 3/3 |
| Q4 | 4110.863 | 16375.760 | 798.706 | 6399.749 | 3/3 / 3/3 |
| Q5 | 77.253 | 73.081 | 0.401 | 4.794 | 1/3 / 3/3 |
| Q6 | 84.245 | 358.894 | 3.402 | 65.960 | 3/3 / 3/3 |
| Q7 | 598.210 | 946.852 | 418.560 | 696.058 | 3/3 / 3/3 |
| Q8 | 49.695 | 177.488 | 0.398 | 50.733 | 3/3 / 3/3 |
| Q9 | 95.623 | 143.661 | 9.091 | 31.652 | 3/3 / 3/3 |
| Q10 | 533.232 | 733.823 | 365.823 | 549.062 | 3/3 / 3/3 |
| Q11 | 16.109 | 19.006 | 0.391 | 3.248 | 3/3 / 3/3 |

Pairs without a FIDX win: cold Q5 trial 2 (221.345700 vs 163.633500 ms); cold Q5 trial 3 (77.253000 vs 73.081310 ms).

Warm Q2 was **0.371067 ms**. Across the three sources, independent phase medians were 13.014 us for sidecar open, 1.327 us for column open and bookkeeping, and 2.902 us for lookup, including the GLOBAL read.

## Sidecar reads

Separate `strace` runs covered **72 lifetimes**: all 12 queries, three sources, and both cache states. They recorded **474** sidecar preads, including **0** split-buffer fallbacks and 0 targeted BLK preads. Every read matched the corresponding 0038 extent.

| Q2 source | Cold GLOBAL bytes | Warm GLOBAL bytes |
| --- | ---: | ---: |
| 01 | 576 | 576 |
| 02 | 624 | 624 |
| 03 | 624 | 624 |

The largest GLOBAL probe read **624 B** against a 640 B cap. This counts follow-up bytes after the 12 KiB opener.

## Correctness and storage

The library and stock adapter used pure GCC/G++ 8.3.0 with `-Werror`, without source edits or a Clang fallback. Strict `make test` passed all four DST seeds and the shared library built; CMake built `arena.c` and passed 5/5 CTests. A separate FIL-C correctness check passed the same four DST seeds and did not supply the timed binary. Indexed replays used one 65,536 B footer read per source, shared between parsing and the identity check.

Ordered rows and digests matched in **702/702** replays and **9/9** physical sidecars passed native verification. Explorer matched **588/588** native ranges. The exhaustive BUMP audit covered 1,346 stored records and 6,764 matching row occurrences, with **0** native and **0** Explorer omissions.

FIDX used **51,568,530 B** versus 37,081,536 B for BFI5 (1.390679x). Direct file comparisons matched **9/9** against 0033, **9/9** against 0034, **9/9** against 0036, **9/9** against 0037, **9/9** against 0038.

## Zero-hit open and lookup

A standalone GCC 8.3 executable linked FIDX and the stock workload reader without Arrow or Thrift. It used each capture's Q2 domain miss and third physical sidecar. The timed interval starts before open and ends after one-term `fidx_eval_and()`, range counts and close. The opener is also timed on its own. Each source supplied 31 samples per mode and cache state, alternating the two modes and taking the warm sample immediately after the eviction-advised sample. `POSIX_FADV_DONTNEED` requests eviction; it cannot prove the device cache was cold.

| Source | Cache | Trusted open / total (us) | Raw open / total (us) | Stock Q2 total (us) | Stock metadata (us) |
| --- | --- | ---: | ---: | ---: | ---: |
| 01 | eviction advised | 107.360 / 108.504 | 201.794 / 203.023 | 694.300 | 121.508 |
| 01 | warm | 2.416 / 3.477 | 17.216 / 18.284 | 116.531 | 83.831 |
| 02 | eviction advised | 108.023 / 109.126 | 205.323 / 206.457 | 716.979 | 142.151 |
| 02 | warm | 2.447 / 3.397 | 18.300 / 19.263 | 126.003 | 89.334 |
| 03 | eviction advised | 111.650 / 398.631 | 208.321 / 494.945 | 1064.110 | 141.972 |
| 03 | warm | 2.644 / 3.684 | 19.014 / 20.057 | 130.092 | 92.606 |

Median total for a three-source trial in trusted / raw mode: 615.102 / 903.491 us (eviction advised); 10.580 / 57.607 us (warm). These are medians of sums. The stock Q2 columns are context from the separately timed replay; the stock metadata phase includes chunk bookkeeping. The timers cover different code paths and the comparison does not isolate a Thrift-only speedup or score the illustrative 40 us figure as an acceptance cutoff.

`fidx_open(..., NULL, FIDX_OPEN_FAST)` requires the caller to have validated the sidecar-to-Parquet binding. The trusted trace opened no Parquet FD. `fidx_open_parquet(..., FIDX_OPEN_FAST)` checked the identity from one 65,536 B EOF pread on each capture; a larger footer can require a second read. Both modes used the same 12 KiB sidecar prefix and 576/624/624 B GLOBAL span as stock Q2. In six separate traced tests URI was placed first in the AND input. The domain miss still stopped the plan before any URI read. All timed and traced misses produced zero surviving row groups and ranges.

## Column stats and plan parity

Explicit identity, trusted NULL and raw Parquet opens returned the same stats. Explicit and raw opens rejected a mismatched identity and a different real capture, respectively. All 12 stats entries matched independent sidecar descriptors for cardinality, average block bits, GLOBAL and striping. Descending estimates were `log_id > url_uri > device_id > domain` on all three sources. The planner gives GLOBAL priority over cardinality, as the miss traces demonstrate.

| Source | log_id | url_uri | device_id | domain |
| --- | ---: | ---: | ---: | ---: |
| 01 | 4,387,368 | 3,201,246 | 2,083,882 | 5,952 |
| 02 | 4,609,700 | 3,302,616 | 2,110,852 | 6,758 |
| 03 | 4,731,096 | 3,103,410 | 2,142,162 | 6,944 |

| Plan | Group comparisons | Range mismatches | Exact row occurrences | Omitted exact rows |
| --- | ---: | ---: | ---: | ---: |
| AND | 980 | 0 | 6 | 0 |
| IN | 980 | 0 | 23,205,906 | 0 |

The reference used scalar ranges with independent integer bitmap intersection or union, including the library's dense-range widening rule. A separate ordered-row oracle checked coverage. AND tested both predicate orders for each domain/URI combination and included a domain value taken from the URI singleton row. It pruned 898 group occurrences, emitted 56 with multiple disjoint ranges, and matched the exact URI page ranges after GLOBAL pruning. `domain` is GLOBAL on every source, so this requested pairing does not independently exercise the merge of two different non-GLOBAL page lists. IN tested hits, a miss, reversed and duplicated keys, and the empty list for all four columns. The alive flags and survivor counts also matched the references.

## Acceptance gates

| Gate | Result |
| --- | --- |
| GCC/G++ 8.3 -Werror make test (4 DST seeds) and shared library | PASS |
| GCC 8.3 CMake and 5/5 CTests | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact ordered-row and digest replays; 9 sidecar verifications | PASS |
| 588/588 Explorer-native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 51,568,530 B; all 9 files match 0033, 0034, 0036, 0037 and 0038 | PASS |
| GLOBAL per Q2 lookup <= 640 B | PASS |
| Zero split-buffer fallback preads | PASS |
| Max peak RSS <= 515.0 MiB | **MISS** |
| Fresh build <= 22.85 s (stock adapter timer) | PASS |
| Cold batch >= 2.80x | PASS |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| Warm Q2 <= 0.380 ms | PASS |
| Warm batch >= 4.48x | PASS |
| Trusted NULL FAST and raw FAST agree with explicit identity on all sources | PASS |
| Column stats match descriptors and expected cardinality order (12/12) | PASS |
| AND exact candidate range parity (980 groups), zero exact row omissions | PASS |
| IN exact candidate range parity (980 groups), zero exact row omissions | PASS |
| Standalone Q2 returns zero surviving groups and zero ranges in all 372 timings and six traces | PASS |
| Trusted Q2 skips Parquet; raw Q2 reads one EOF tail; GLOBAL short-circuit matches stock I/O | PASS |

See [per-trial results](results.json), [source provenance](source-provenance.json), and [reproduction instructions](reproduce.md).
