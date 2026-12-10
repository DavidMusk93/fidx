---
doc_id: fidx-tier1a-8k-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - tier1a-8k-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX tiny-first RIBBON1 and 8 KiB open versus Tide BFI5 v2

0022 won **11/12 cold** and **11/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **195/196** groups and built in
**22.560 s**. The sidecars use
**52.744 MB (1.42239× BFI5)**.
All **702/702** ordered-row and digest checks, **9/9** file checks and
**5/5** CTests passed.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exactness | 702 exact rows/digests, 9 file checks, 5 CTests | 702/702, 9/9, 5/5 | Pass |
| Layout | Tiny groups, then small columns, then full groups in 256 stripes | 3 Tier 1a, 49 Tier 1b, 144 Tier 2 groups | Pass |
| Initial read | 8 KiB | 8 KiB in each traced replay | Pass |
| Tier 1a coverage | Entire prefix within first 8 KiB read | yes / no / yes (01 / 02 / 03) | Miss |
| Seed 1 | At least 195/196 | 195/196 | Pass |
| Total storage | At most 52.8 MB | 52,744,372 B | Pass |
| Storage ratio | At most 1.43× BFI5 | 1.42239× | Pass |
| Complete build | Below 23.0 s | 22.559950 s | Pass |
| Cold scenario sweep | 12/12 | 11/12 | Miss |
| Warm scenario sweep | 12/12 | 11/12 | Miss |
| Warm paired wins | 36/36 | 34/36 | Miss |
| Warm batch speedup | At least 4.45× | 4.512× | Pass |
| Q2 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Q5 sidecar `pread` calls | 2 / 2 / 2 | 2 / 3 / 2 | Miss |
| Q11 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Source 02 targeted 72 B reads | 0 in traced cases | 0 | Pass |

## Match and method

[Feedback 0022](../../../../feedback/0022-tier1a-tiny-before-small-8k-open.md)
measures `a4f7c1f481c497ff6acca06cc0987d64eef581e0` on the same physical
Intel Xeon Platinum 8336C host as
[0021](../two-tier-prefix-vs-bfi5/report.md). Its one-minute
load average ranged from 1.60 to 2.79 across 37 samples on
128 logical CPUs. The corpus contains 14,051,789 rows in
49 row groups and 36 file-local equality representatives.

The C API and stock replay adapter match 0021 byte for byte.
The timed adapter links the newly built FIDX library.
Each arm freshly builds all four columns against 2,765,414,661
compressed Parquet bytes. All nine fresh BFI5 v2 sidecars match the 0021
control's hashes and structures. BFI5 builds outside production
auto-disable and the file budget. FIDX uses `h(r)` throughout.

Three paired builds and three paired replays per file alternate arm
order on CPU 8. Both arms and the full scan check ordered rows and
digests against the same oracle. Cold means eviction-advised; warm
reopens within the process. Each scenario is scored by the median of
three source-summed trials. A paired win means lower time within that
pair, so the two counts can differ.

## Layout, seed convergence and build

The physical RIBBON1 order changed while the version field remains 1.
Use sidecars rebuilt for 0022; a version check alone cannot distinguish
the layouts. The audit derives offsets from descriptor block counts,
checks group guards at those offsets and verifies exact bucket ends
against `PAGE_MAP`. It checks all three regions on all nine rebuilt files.

Tier 1a holds nonempty groups below 256 blocks from striped columns.
Tier 1b follows it and holds all groups of columns at or below 256
KiB. Both use column order, then row-group order. Tier 2 follows both
prefixes. Each large column uses 256 proportional stripes built only
from groups at or above 256 blocks. Membership uses block counts
without the guard; stored byte lengths include it.

| Source | Tier 1a (B) | Tier 1a end offset (B) | Tier 1b (B) | Tier 1b end offset (B) | Tier 2 full groups |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 0 | 1,368 | 28,800 | 30,168 | 45 |
| 02 | 16,992 | 18,496 | 33,696 | 52,192 | 48 |
| 03 | 0 | 1,504 | 35,208 | 36,712 | 51 |

| Column | Seed 1 groups (0021 → 0022) |
| --- | ---: |
| `domain` | 49 → 49 |
| `url_uri` | 49 → 49 |
| `log_id` | 47 → 48 |
| `device_id` | 49 → 49 |

Only `log_id` on source 01, zero-based row group 4, still used seed 2
(4,697 RIBBON1 blocks). Source 03's `log_id` group converged to seed 1.

| File | 0021 FIDX (B) | 0022 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| 01 | 17,218,840 | 17,231,992 | 12,007,936 |
| 02 | 17,834,948 | 17,848,196 | 12,520,608 |
| 03 | 17,649,976 | 17,664,184 | 12,552,992 |
| **Total** | **52,703,764** | **52,744,372** | **37,081,536** |

Complete build moved from 22.637 s to
22.560 s (22.606, 22.522, 22.560 s across the three trials;
3/3 below 23 s). Fresh BFI5 took
20.746 s. The FIDX timer includes file
and directory syncs; BFI5 closes without equivalent syncs.
File verification runs outside the build timer.

## Query and batch results

| Query | Case | 0021 cold (ms) | 0022 cold (ms) | BFI5 cold (ms) | Cold ratio | 0021 warm (ms) | 0022 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 177.032 | 148.132 | 254.538 | 1.718× | 49.759 | 49.631 | 163.923 | 3.303× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 120.924 | 121.513 | 310.271 | 2.553× | 76.135 | 76.132 | 248.454 | 3.263× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.670 | 2.539 | 4.245 | 1.672× | 0.404 | 0.392 | 0.389 | 0.994× | 3/3 / 1/3 |
| Q3 | `url_uri / sample_hit` | 125.058 | 135.331 | 2,164.022 | 15.991× | 11.456 | 11.406 | 828.721 | 72.657× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,042.980 | 4,088.344 | 16,314.610 | 3.991× | 803.771 | 802.692 | 6,383.757 | 7.953× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 72.312 | 61.952 | 81.497 | 1.315× | 0.449 | 0.416 | 4.791 | 11.526× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 92.308 | 74.532 | 225.535 | 3.026× | 4.280 | 3.333 | 66.104 | 19.831× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 604.634 | 612.827 | 905.448 | 1.477× | 414.307 | 413.849 | 696.413 | 1.683× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 44.537 | 48.021 | 139.800 | 2.911× | 0.436 | 0.402 | 50.782 | 126.399× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 66.606 | 93.943 | 65.539 | 0.698× | 9.071 | 9.028 | 31.592 | 3.500× | 1/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 518.166 | 560.313 | 745.100 | 1.330× | 361.741 | 363.760 | 547.632 | 1.505× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 19.044 | 2.349 | 18.764 | 7.987× | 0.434 | 0.382 | 3.232 | 8.460× | 3/3 / 3/3 |

Cold cases recovered from 0021: Q11. Losses or ties: Q9. Paired wins: 34/36.
Warm cases recovered from 0021: none. Losses or ties: Q2. Paired wins: 34/36.

For warm Q2, median FIDX sidecar open moved from
40.954 to 12.506 µs, while reader setup moved
from 1.610 to 14.303 µs. The median of the
combined open phases went from 42.533 to 26.812 µs.
The stock adapter measures these phases in the timed run.

Warm Q2 improved by 12.284 µs from 0021 and won one of three pairs,
but the median was still 2.506 µs behind fresh BFI5. Cold Q11 won
all three pairs. Its median FIDX lookup dropped from 16.326 ms to
0.350 ms and process `read_bytes` fell from 516,096 B to 172,032 B.
Cold Q9 was the new loss: FIDX slowed from 66.606 ms to 93.943 ms,
while fresh BFI5 improved from 113.844 ms to 65.539 ms. BFI5's
individual Q9 trials ranged from 65.488 ms to 252.053 ms.

| Cache | 0021 FIDX (s) | 0022 FIDX (s) | Fresh BFI5 (s) | 0021 speedup | 0022 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 7.058730 | 7.195250 | 19.676880 | 2.818× | 2.735× |
| Warm | 1.775418 | 1.771629 | 7.993790 | 4.515× | 4.512× |

## Sidecar syscall trace

The separate trace uses the exact timed FIDX executable with fresh
campaign sidecars. It restricts syscalls to the sidecar file and
verifies the same ordered rows and digests. The initial 8 KiB read
contains the metadata and any Tier 1a bytes within that range.
A Tier 2 window must start and end at complete stripe boundaries.
The audit separates whole-column prefix reads from narrower reads
within RIBBON1.

| Case | 0021 cold calls (01 / 02 / 03) | 0022 cold calls | 0022 warm calls | 0022 source 02 targeted 72 B reads, cold / warm |
| --- | ---: | ---: | ---: | ---: |
| **Q2** | 1 / 1 / 1 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |
| **Q5** | 2 / 2 / 2 | 2 / 3 / 2 | 2 / 3 / 2 | 0 / 0 |
| **Q8** | 3 / 2 / 3 | 3 / 3 / 2 | 3 / 3 / 2 | 0 / 0 |
| **Q9** | 4 / 4 / 4 | 4 / 4 / 4 | 4 / 4 / 4 | 0 / 0 |
| **Q11** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |

Source 02's Tier 1a occupies bytes `[1,504, 18,496)`. The `device_id`
extent ends at byte 6,256, so Q9 and Q11 can use it from the initial
read. `log_id` ends at byte 13,456 and `url_uri` at byte 18,496.
Q5's third call was one contiguous 5,040-byte `url_uri` read outside
the initial range; Q8 read its whole 7,200-byte `log_id` extent.
Neither query issued targeted 72-byte reads on that file.

| Source 02 cold case | Initial read (B) | Whole-prefix reads by tier (B) | Tier 2 main window (B) |
| --- | ---: | ---: | ---: |
| **Q2** | 8,192 | 1b: 33,696 | — |
| **Q5** | 8,192 | 1a: 5,040 | 25,680 |
| **Q8** | 8,192 | 1a: 7,200 | 28,608 |
| **Q9** | 8,192 | — | 12,960 |
| **Q11** | 8,192 | — | 12,768 |

The audit found only `pread` data reads
across 30 scoped replays. Q9 also reads buckets and the page map.
Traced calls and byte ranges do not measure physical disk seeks.

| Source 02 cold case | 0021 FIDX elapsed (ms) | 0022 FIDX elapsed (ms) | Fresh BFI5 elapsed (ms) | 0021 → 0022 FIDX lookup (ms) | 0021 → 0022 FIDX `read_bytes` (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q5-cold | 24.899 | 24.118 | 35.154 | 7.250 → 2.717 | 180,224 → 159,744 |
| Q9-cold | 25.880 | 28.147 | 19.482 | 14.467 → 18.213 | 778,240 → 659,456 |
| Q11-cold | 1.032 | 0.753 | 6.245 | 0.094 → 0.099 | 163,840 → 49,152 |

This table shows source 02 alone. The sweep uses medians of pooled
trials across all three sources.

[Results](results.json) contain the paired trial values and per-file
syscall geometry. [Source provenance](source-provenance.json) pins
the executable, corpus and archive hashes. The
[evidence archive](evidence.tar.gz) and [reproduction steps](reproduce.md)
allow the JSON to be rederived from the published receipts.
