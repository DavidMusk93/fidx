---
doc_id: fidx-buddy-arena-bfi5-2026-12-11
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0036
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0036: Buddy arena and lazy GLOBAL probe versus fresh Tide BFI5 v2

On `c7f637a`, FIDX won **11/12 cold** and **12/12 warm** scenarios by median and **70/72** paired trials. The median fresh FIDX build took **22.87195 s**, with peak RSS of **570.37 MiB**. The largest traced Q2 GLOBAL probe read **624 B**.

Missed gates: Fresh build <= 22.0 s; Cold 12/12 median wins.

[Feedback 0036](../../../../feedback/0036-buddy-arena-zero-alloc-and-zero-provenance.md) moves reader and writer scratch into a buddy arena, clears only the Ribbon occupancy array, and writes solved blocks directly to the writer buffers. It also carries forward 0035's 12 KiB opener and lazy three-block GLOBAL probe.

The three real captures held 14,051,789 rows in 49 row groups. The campaign ran on physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T05:53:57+00:00 through 2026-12-11T06:11:47+00:00; one-minute host load ranged from 1.55 to 2.84. Each source had three fresh build pairs and three replay trials with alternating arm order. The third build pair supplied every replay. Cold replay requested eviction; warm replay reopened inside the process. A trial total sums three source times. Scenario wins compare arm medians; paired wins compare matched trials. Batch replays are measured separately.

## Fresh builds and peak RSS

| Arm | Median build (s) | Median summed process wall (s) | Source 01 median peak (MiB) | Source 02 | Source 03 | Max peak (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX 0036 | 22.87195 | 22.97126 | 547.76 | 570.17 | 498.65 | 570.37 |
| Tide BFI5 v2 | 20.70446 | 20.77372 | 489.45 | 418.93 | 388.79 | 489.53 |
| FIDX 0034 RSS control | 23.00536 | 23.10535 | 514.57 | 497.79 | 467.67 | 514.59 |

The published adapter timers for 0033 and 0034 were 22.75502 s and 22.78298 s. The 0036 timer changed by **+0.08897 s** versus 0034. The 22.0 s gate uses that same adapter timer, which covers construction and writing the file. The process wall timer also includes startup and post-build verification.

Peak RSS is Linux `wait4().ru_maxrss` for each of the nine individual build processes per arm. The table shows the maximum observed peak, with per-source medians for context. The supplemental 0034 control reused the archived binary, loader, inputs and CPU 8 after the timed campaign. 0036's observed maximum changed by **+55.78 MiB** against that control. The process RSS includes Arrow, the adapter, and FIDX or BFI5.

| Stock build phase (s) | 0033 FIDX | 0034 FIDX | 0036 FIDX | Fresh BFI5 v2 |
| --- | ---: | ---: | ---: | ---: |
| Decode and materialize | 13.94508 | 13.94845 | 14.02762 | 13.90003 |
| Encode | 2.55287 | 2.55659 | 2.56906 | 5.24053 |

These are partial phase timings. The stock harness does not count every allocation or isolate the effects of arena reuse, occupancy clearing and direct writes.

## Replay performance

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 34/36 | 6.842280 | 19.935440 | 2.913567x |
| warm | 12/12 | 36/36 | 1.785342 | 8.037260 | 4.501804x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 137.402 | 269.478 | 50.094 | 164.196 | 3/3 / 3/3 |
| Q1 | 122.721 | 299.628 | 77.097 | 248.987 | 3/3 / 3/3 |
| Q2 | 2.418074 | 4.327040 | 0.372958 | 0.397660 | 3/3 / 3/3 |
| Q3 | 122.538 | 2189.711 | 11.401 | 828.138 | 3/3 / 3/3 |
| Q4 | 4034.437 | 16313.520 | 798.651 | 6400.934 | 3/3 / 3/3 |
| Q5 | 71.131 | 92.441 | 0.397 | 4.786 | 2/3 / 3/3 |
| Q6 | 71.003 | 381.844 | 3.371 | 66.032 | 3/3 / 3/3 |
| Q7 | 603.033 | 943.505 | 418.723 | 697.590 | 3/3 / 3/3 |
| Q8 | 50.322 | 180.384 | 0.398 | 50.948 | 3/3 / 3/3 |
| Q9 | 89.702 | 138.253 | 9.061 | 31.696 | 3/3 / 3/3 |
| Q10 | 533.604 | 733.585 | 367.786 | 548.834 | 3/3 / 3/3 |
| Q11 | 22.039 | 18.884 | 0.390 | 3.230 | 2/3 / 3/3 |

Pairs without a FIDX win: cold Q5 trial 1 (71.131200 vs 58.343440 ms); cold Q11 trial 1 (22.038600 vs 18.833850 ms).

Warm Q2 was **0.372958 ms**. Across all three sources, the independent phase medians were 13.040 us to open the sidecars, 1.261 us for the column open phase, and 2.766 us for lookup, which includes the lazy GLOBAL read. Column open includes adapter bookkeeping.

## Sidecar reads

Separate `strace` runs covered **72 lifetimes** (all 12 queries, three sources and both cache states). They recorded 474 sidecar preads, including **0 split-buffer fallback preads** and 0 targeted BLK preads.

| Q2 source | Cold GLOBAL bytes | Warm GLOBAL bytes | Width of three blocks (B) |
| --- | ---: | ---: | ---: |
| 01 | 576 | 576 | 576 |
| 02 | 624 | 624 | 624 |
| 03 | 624 | 624 | 624 |

The GLOBAL counts exclude the opener. A probe already inside that prefix needs zero follow-up bytes. On the same 42 lifetimes traced in the prior campaigns, 0036 requested 2,127,584 B in 132 calls, versus 3,605,120 B in 114 calls for 0034 and 2,233,276 B in 132 calls for 0033. These byte counts include data served from the page cache.

## Correctness and storage

The native build and stock adapter used GCC/G++ 8.3.0 with `-Werror`. The `make test` and shared library build passed all four DST seeds, and CMake linked `arena.c` and passed 5/5 CTests. An independent FIL-C DST check used a separate build. The release source and generated stock adapter stayed unchanged during measurement. The adapter issued one 65,536 B footer read per source, which it reused for the identity hash.

Ordered rows and digests matched in **702/702** replays, and **9/9** physical files passed native verification. Explorer matched **588/588** native ranges (432 striped). The BUMP audit checked 1,346 stored records and 6,764 exact matching row occurrences. Native and Explorer omissions were 0 and 0, respectively.

FIDX used **51,568,530 B** versus 37,081,536 B for BFI5 (1.390679x). Direct comparisons matched **9/9** files against 0033 and **9/9** against 0034.

## Acceptance gates

| Gate | Result |
| --- | --- |
| Pure GCC/G++ 8.3 -Werror make test (4 DST seeds) and shared library | PASS |
| Pure GCC 8.3 CMake with arena.c and 5/5 CTests | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact ordered-row and digest replays; 9 sidecar verifications | PASS |
| 588/588 Explorer-native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 51,568,530 B; all 9 files match both 0033 and 0034 | PASS |
| GLOBAL per Q2 lookup <= 640 B | PASS |
| Zero split-buffer fallback preads | PASS |
| Fresh build <= 22.0 s | **MISS** |
| Cold 12/12 median wins | **MISS** |
| Cold batch >= 2.80x | PASS |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| Warm Q2 <= 0.382 ms | PASS |
| Warm batch >= 4.48x | PASS |

See [per-trial results](results.json), [source provenance](source-provenance.json), and [reproduction instructions](reproduce.md).
