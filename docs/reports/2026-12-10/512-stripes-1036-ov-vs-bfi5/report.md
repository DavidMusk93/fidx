---
doc_id: fidx-512-stripes-1036-ov-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0026
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0026: 512 stripes and tighter Ribbon tables versus fresh BFI5 v2

On physical CPU 8, `399ea69` built in **22.725 s** versus **20.775 s** for fresh BFI5 v2.
FIDX used **52,219,452 B** (1.408233× BFI5).
Tier 2 preads for Q5/Q6/Q8/Q9/Q11 dropped **49.3%** in aggregate versus [0025](../seed-invariant-starts-vs-bfi5/report.md).
See the target table for the measured misses: No additional sidecar preads per traced case vs. 0025; Every target window at least 40% smaller; Build ≤ 22.5 s; Cold batch ≥ 2.85×; Warm batch ≥ 4.52×.

The [0026 change](../../../../feedback/0026-512-stripes-tight-1036-ov.md) doubles the proportional stripe count to 512, uses 1.032/1.036× base Ribbon capacities, and grows capacity on every retry. The AVX-512 primary solve from the [vector report](../vector-ribbon-backsub-vs-bfi5/report.md) remains enabled.

The timed runs used the same three sources, 14,051,789 rows, 49 row groups, and exact workloads. Each source had three pairs; the relative order was FIDX/BFI5, BFI5/FIDX, FIDX/BFI5. All 18 builds wrote fresh sidecars; queries used the third pair. Cold replays used the same eviction advice, and warm replays reopened in the same process. Each trial total sums the three sources, then the report takes the median of the three totals. The 256-stripe I/O control is 0025; the previous build comparison is its vector writer successor.

| Cache | Scenario median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Batch speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 12/12 | 34/36 | 7.523380 | 19.473740 | 2.5884× |
| warm | 12/12 | 36/36 | 1.778599 | 8.008510 | 4.5027× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 161.330 | 248.048 | 50.155 | 163.879 | 3/3 / 3/3 |
| Q1 | 122.911 | 299.133 | 76.902 | 249.563 | 3/3 / 3/3 |
| Q2 | 2.672 | 4.226 | 0.379 | 0.394 | 3/3 / 3/3 |
| Q3 | 136.980 | 2154.872 | 14.204 | 829.483 | 3/3 / 3/3 |
| Q4 | 3993.512 | 16331.810 | 796.577 | 6395.466 | 3/3 / 3/3 |
| Q5 | 67.765 | 84.335 | 0.410 | 4.808 | 3/3 / 3/3 |
| Q6 | 69.019 | 238.981 | 3.351 | 66.013 | 3/3 / 3/3 |
| Q7 | 604.563 | 914.044 | 419.493 | 696.749 | 3/3 / 3/3 |
| Q8 | 50.880 | 140.918 | 0.397 | 51.013 | 3/3 / 3/3 |
| Q9 | 86.815 | 89.461 | 8.990 | 31.772 | 2/3 / 3/3 |
| Q10 | 548.590 | 735.049 | 365.810 | 547.530 | 3/3 / 3/3 |
| Q11 | 18.881 | 18.969 | 0.387 | 3.243 | 2/3 / 3/3 |

Cold paired losses were Q9 (2/3) and Q11 (2/3). Warm Q2 was **0.378601 ms**. The cold batch spent **7.203 s** in Parquet work. The separate read-size comparison does not establish a corresponding end-to-end speedup.

## Tier 2 and seed reads

The 42 separate trace lifetimes started with a 12,288 B pread, with 0 separate BUCKETS reads and 0 targeted primary reads for a higher seed (0 targeted 288 B reads). Total preads across these lifetimes were 112 → 118. All captured Tier 2 windows matched the stripe intervals computed from the actual keys and descriptors.

Primary descriptor seeds across the three files: `1`: 184, `2`: 10, `3`: 1, `4`: 1. A higher solve seed changes coefficients but leaves the row-start calculation independent of the seed. Those groups' blocks are read inside the same window as the other groups.

The table compares the Tier 2 pread only. Each source cell is **0025 → 0026** bytes; cold and warm geometry is identical when reported on one row.

| Query | Source 01 | Source 02 | Source 03 | Three-source reduction | 0026 total preads per source |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q5 | 24,840 → 12,600 | 25,680 → 12,600 | 47,664 → 12,120 | 62.0% | 2/3/3 |
| Q6 | 26,880 → 13,440 | 56,928 → 27,840 | 58,032 → 43,296 | 40.4% | 3/4/3 |
| Q8 | 26,976 → 13,440 | 28,032 → 14,400 | 28,920 → 29,016 | 32.3% | 2/3/2 |
| Q9 | 12,960 → 12,672 | 26,112 → 12,768 | 38,976 → 13,056 | 50.7% | 3/3/4 |
| Q11 | 12,864 → 6,432 | 13,152 → 6,336 | 39,552 → 6,816 | 70.1% | 2/2/3 |

The five queries used 935,136 → 473,664 B over 30 cold and warm trace cases. 28/30 windows shrank, and 24/30 shrank by at least 40%.
On source 03, Q11 spans 3 → 1 stripes; Q8 spans 1 → 2, so halving individual stripe widths does not halve Q8's read there.

The 512-block Tier 1a cutoff moves source 03 row group 9 into the prefix for `device_id` and `url_uri` (69,576 B total). Those two columns each need a prefix-tail read in cold and warm Q3/Q5/Q9/Q11, adding eight preads. Q8 on source 02 uses one fewer PAGE_MAP read in each cache mode, so the net change is six extra preads. None is a seed-specific primary seek.

## Build and verification

FIDX storage fell by **275,560 B** from the 0025 vector writer.

| Build phase | 0025 vector median (s) | 0026 median (s) |
| --- | ---: | ---: |
| `decode_materialize_s` | 13.954030 | 14.068960 |
| `encode_s` | 2.565226 | 2.578136 |
| `remaining_s` | 5.914954 | 6.043852 |
| `elapsed_s` | 22.434210 | 22.724620 |

The median build missed the cap by 0.225 s.
12 primary groups needed a retry. The remaining phase includes Ribbon elimination and other work outside the decode and encode timers. `fx_ribbon_build16` accounts for 10.4% of recorded CPU samples. This run varied both capacity and stripes and does not isolate the cause of the build-time change.

All **702/702 exact ordered-row and digest checks** and **9/9 `fidx_verify_file`** checks passed. Strict GCC 8 passed four DST seeds and 5/5 CTests with zero compiler warnings. Explorer passed its parser test and matched the native reader's row ranges in **588/588** query/group checks across three byte-identical rebuilds, including **426** striped checks. Separate `perf stat`, `perf record`, and `strace` evidence is outside the scored timings.

The standalone native DST created no threads. The pinned allocator in the replay creates one statistics thread at startup; FIDX build and indexed replay added none.

| Target | Result |
| --- | --- |
| 702 exact replays and 9 file checks | Pass |
| Strict GCC 8 and CTest | Pass |
| Explorer parser and native range parity | Pass |
| 12,288 B initial read | Pass |
| Zero separate BUCKETS preads | Pass |
| Zero extra primary reads for seed > 1 | Pass |
| No additional sidecar preads per traced case vs. 0025 | Miss |
| Tier 2 target windows at least 40% smaller in aggregate | Pass |
| Every target window at least 40% smaller | Miss |
| Storage ≤ 52.30 MB | Pass |
| Storage ≤ 1.410× BFI5 | Pass |
| Build ≤ 22.5 s | Miss |
| Cold medians 12/12 | Pass |
| Warm medians 12/12 | Pass |
| Warm pairs 36/36 | Pass |
| Warm Q2 < 0.389 ms | Pass |
| Cold batch ≥ 2.85× | Miss |
| Warm batch ≥ 4.52× | Miss |

[Results](results.json) retain all paired observations. [Source provenance](source-provenance.json) binds the executable, corpus and evidence hashes. [Evidence](evidence.tar.gz) holds the key-free journal, traces, layout audit, profiles, test receipts and analysis scripts. See [reproduction](reproduce.md) for the physical rerun and report calculations.
