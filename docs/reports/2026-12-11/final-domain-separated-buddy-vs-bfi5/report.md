---
doc_id: fidx-final-domain-separated-buddy-bfi5-2026-12-11
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0040
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0040: Separate persistent output from Buddy scratch versus fresh Tide BFI5 v2

At `9537a90`, FIDX peaked at **502.11 MiB** across all three sources (-20.82 MiB versus 0039). Fresh build took **22.52916 s**. Cold and warm batch speedups were **2.790707x** and **4.454289x**, with **12/12** warm median wins and **36/36** paired wins.

Missed gates: Cold batch >= 2.80x; Warm batch >= 4.48x.

[Feedback 0040](../../../../feedback/0040-domain-separated-buddy-rss.md) moves persistent `fx_buf` output from the power-of-two Buddy arena to glibc `realloc` and `free`. Growth uses the larger of the requested size and 1.25 times the old capacity, rounded to 4 KiB above the initial 4 KiB. Row-group scratch and reader buffers still use Buddy. Whole-process RSS tests the net effect, including glibc and Arrow. It does not measure arena fragmentation or apportion savings between rounding and allocator reuse.

The three real captures contain 14,051,789 rows and 49 row groups. The physical run used CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T08:13:23+00:00 through 2026-12-11T08:31:12+00:00. The host's one-minute load ranged from 1.50 to 2.76. The campaign paired three fresh builds and three replay trials per source with alternating arm order. The third build supplied each replay. Cold replay requested file eviction; warm replay reopened inside the same process. Each trial total sums the three source timings.

## Build wall time and RSS

| Arm | Median build (s) | Median process wall (s) | Source 01 max (MiB) | Source 02 max (MiB) | Source 03 max (MiB) | Overall max (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX 0040 | 22.52916 | 22.61647 | 502.11 | 439.12 | 419.23 | 502.11 |
| Fresh Tide BFI5 v2 | 20.67059 | 20.73855 | 489.51 | 418.92 | 388.34 | 489.51 |
| FIDX 0039 (published) | 22.53518 | 22.62446 | 522.93 | 449.46 | 428.62 | 522.93 |
| FIDX 0038 (published) | 22.54318 | 22.63309 | 522.89 | 449.45 | 428.98 | 522.89 |
| FIDX 0034 (RSS control) | 23.00536 | 23.10535 | 514.59 | 497.79 | 468.05 | 514.59 |

Peak RSS comes from Linux `wait4().ru_maxrss` for each of nine build processes per arm. The overall FIDX maximum was **-12.89 MiB** relative to the cap. The [0034 reference](../buddy-arena-zero-alloc-vs-bfi5/report.md) is the supplemental same-host run of its published binary.

| Source | 0040 minus 0039 (MiB) | 0040 minus 0034 control (MiB) | 0040 minus fresh BFI5 (MiB) |
| --- | ---: | ---: | ---: |
| 01 | -20.82 | -12.48 | +12.61 |
| 02 | -10.34 | -58.66 | +20.21 |
| 03 | -9.39 | -48.82 | +30.88 |

0040 beat the matching 0034 peak on **3/3** sources. The 22.85 s gate uses the stock adapter's build timer, which includes publish and ends before file verification. Full process wall includes startup and verification and **also met** 22.85 s. Both time columns use the median of three trial totals.

| Stock build phase (s) | 0039 FIDX | 0040 FIDX | Fresh BFI5 v2 |
| --- | ---: | ---: | ---: |
| Decode and materialize | 13.89627 | 13.88224 | 13.87793 |
| Encode | 2.51615 | 2.53198 | 5.23914 |
| Other, including publish | 6.11939 | 6.11567 | 1.55352 |

The stock FIDX encode counter covers ingest. Writer setup, row-group finalization and publish sit in the per-trial residual. Independent phase medians need not sum to the overall median.

## Replay performance

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 v2 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 33/36 | 7.032050 | 19.624390 | 2.790707x |
| warm | 12/12 | 36/36 | 1.801935 | 8.026340 | 4.454289x |

Median wins compare per-query arm medians; paired wins compare matched trials. Batch speedups come from separate batch replays. [0039](../zero-thrift-and-pushdown-plan-vs-bfi5/report.md) measured 2.850019x cold and 4.496000x warm. Each campaign built and timed both arms on its own, so the change in ratios alone does not isolate the writer allocation change's effect on replay.

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 158.168 | 278.173 | 51.949 | 164.277 | 3/3 / 3/3 |
| Q1 | 135.870 | 300.080 | 79.677 | 249.125 | 3/3 / 3/3 |
| Q2 | 2.426012 | 4.295560 | 0.376464 | 0.394139 | 3/3 / 3/3 |
| Q3 | 107.656 | 2249.482 | 11.414 | 828.370 | 3/3 / 3/3 |
| Q4 | 4039.626 | 16368.850 | 801.444 | 6402.391 | 3/3 / 3/3 |
| Q5 | 74.141 | 75.964 | 0.401 | 4.780 | 2/3 / 3/3 |
| Q6 | 68.127 | 367.364 | 3.316 | 66.378 | 3/3 / 3/3 |
| Q7 | 607.340 | 1000.312 | 423.934 | 697.353 | 3/3 / 3/3 |
| Q8 | 47.898 | 237.837 | 0.404 | 50.877 | 3/3 / 3/3 |
| Q9 | 90.233 | 163.655 | 9.056 | 31.774 | 3/3 / 3/3 |
| Q10 | 549.183 | 724.614 | 367.994 | 550.409 | 3/3 / 3/3 |
| Q11 | 21.613 | 18.915 | 0.389 | 3.250 | 1/3 / 3/3 |

Pairs without a FIDX win: cold Q5 trial 3 (87.872500 vs 74.985580 ms); cold Q11 trial 1 (21.612746 vs 18.914610 ms); cold Q11 trial 3 (19.007948 vs 18.772370 ms).

Warm Q2 was **0.376464 ms**. Its phase medians across the three sources were 12.478 us for sidecar open, 1.287 us for column open and bookkeeping, and 3.001 us for lookup including the GLOBAL probe.

## Sidecar reads

The separate syscall trace covered **72 lifetimes** across all 12 queries, all three sources, and both cache states. It recorded **474** sidecar preads with **0** split-buffer fallbacks and 0 targeted BLK reads. Every read matched the corresponding 0039 extent.

| Q2 source | Cold GLOBAL bytes | Warm GLOBAL bytes |
| --- | ---: | ---: |
| 01 | 576 | 576 |
| 02 | 624 | 624 |
| 03 | 624 | 624 |

The maximum GLOBAL probe was **624 B** after the 12 KiB opener.

## Correctness and storage

Pure GCC/G++ 8.3.0 with `-Werror` compiled the unchanged source and stock adapter without warnings or a Clang fallback. `make test` passed four DST seeds and `make build/libfidx.so` built the shared library. CMake included `arena.c` and passed 5/5 CTests. The stock adapter used one 65,536 B footer read per indexed replay, shared by identity and metadata parsing (three reads and 196,608 B across the three captures).

Ordered rows and digests matched in **702/702** replays. Native verification passed **9/9** physical sidecars. Explorer matched **588/588** native ranges. The BUMP audit covered 1,346 stored records and 6,764 matching row occurrences, with **0** native and **0** Explorer omissions.

FIDX used **51,568,530 B** per build trial versus 37,081,536 B for BFI5 v2 (1.390679x). Direct comparison matched **9/9** files against 0033, **9/9** files against 0034, **9/9** files against 0036, **9/9** files against 0037, **9/9** files against 0038, **9/9** files against 0039.

## Acceptance gates

| Gate | Result |
| --- | --- |
| GCC/G++ 8.3 -Werror make test (4 DST seeds) and shared library | PASS |
| GCC 8.3 CMake and 5/5 CTests | PASS |
| One 65,536 B footer read on each of 234 FIDX replays | PASS |
| 702 exact ordered-row and digest replays; 9 sidecar verifications | PASS |
| 588/588 Explorer-native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 51,568,530 B per trial; all 9 files match each historical control | PASS |
| GLOBAL per Q2 lookup <= 640 B | PASS |
| Zero split-buffer fallback preads | PASS |
| Max peak RSS across all sources <= 515.0 MiB | PASS |
| Peak RSS below the matching 0034 control on all three sources | PASS |
| Fresh build <= 22.85 s (stock adapter timer) | PASS |
| Cold batch >= 2.80x | **MISS** |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| Warm Q2 <= 0.380 ms | PASS |
| Warm batch >= 4.48x | **MISS** |

See [per-trial results](results.json), [source provenance](source-provenance.json), and [reproduction instructions](reproduce.md).
