---
doc_id: fidx-two-tier-prefix-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - two-tier-prefix-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX two-tier RIBBON1 versus Tide BFI5 v2

0021 won **11/12 cold** and **11/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **194/196** groups and built in
**22.637 s**. The sidecars use
**52.704 MB (1.42129× BFI5)**.
All **702/702** ordered-row and digest checks, **9/9** file checks and
**5/5** CTests passed.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exactness | 702 exact rows/digests, 9 file checks, 5 CTests | 702/702, 9/9, 5/5 | Pass |
| Layout | Small columns and tiny groups before 256-stripe bodies | 52 prefix, 144 striped groups | Pass |
| Tier 1 coverage | Entire prefix within first 64 KiB read | All three files | Pass |
| Seed 1 | At least 195/196 | 194/196 | Miss |
| Total storage | At most 52.8 MB | 52,703,764 B | Pass |
| Storage ratio | At most 1.43× BFI5 | 1.42129× | Pass |
| Complete build | Below 23.0 s | 22.637350 s | Pass |
| Cold scenario sweep | 12/12 | 11/12 | Miss |
| Warm scenario sweep | 12/12 | 11/12 | Miss |
| Warm paired wins | 36/36 | 33/36 | Miss |
| Warm batch speedup | At least 4.45× | 4.515× | Pass |
| Q2 sidecar `pread` calls | 1 / 1 / 1 | 1 / 1 / 1 | Pass |
| Q5 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Q11 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Source 02 targeted 72 B reads | 0 in traced cases | 0 | Pass |

## Match and method

[Feedback 0021](../../../../feedback/0021-two-tier-ribbon1-prefix-zero-tail-seeks.md)
measures `342793e79cc7f991c83004e3239f7b36aef4798f` on the same physical
Intel Xeon Platinum 8336C host as
[0020](../tail-rg-stripes-vs-bfi5/report.md). Its one-minute
load average ranged from 1.73 to 2.83 across 37 samples on
128 logical CPUs. The corpus contains 14,051,789 rows in
49 row groups and 36 file-local equality representatives.

The C API and stock replay adapter match 0020 byte for byte.
The timed adapter links the newly built FIDX library.
Each arm freshly builds all four columns against 2,765,414,661
compressed Parquet bytes. All nine fresh BFI5 v2 sidecars match the 0020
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
Use sidecars rebuilt for 0021; a version check alone cannot distinguish
the layouts. The audit derives offsets from descriptor block counts,
checks group guards at those offsets and verifies exact bucket ends
against `PAGE_MAP`. It checks both tiers on all nine rebuilt files.

Tier 1 holds all RIBBON1 groups of columns at or below 256 KiB, plus
nonempty groups below 256 blocks from larger columns. It orders the
extents by column name, then row-group number. Tier 2 follows the
entire prefix. For each large column it writes 256 proportional
stripes using only groups at or above 256 blocks. The block counts
used to decide group membership exclude guard blocks; stored byte
lengths include them.

| Source | Tier 1 (B) | Tier 1 ends at file offset (B) | Tiny groups in Tier 1 | Tier 2 full groups |
| --- | ---: | ---: | ---: | ---: |
| 01 | 28,800 | 30,168 | 0 | 45 |
| 02 | 50,688 | 52,192 | 3 | 48 |
| 03 | 35,208 | 36,712 | 0 | 51 |

| Column | Seed 1 groups (0020 → 0021) |
| --- | ---: |
| `domain` | 49 → 49 |
| `url_uri` | 49 → 49 |
| `log_id` | 47 → 47 |
| `device_id` | 49 → 49 |

Both seed-2 groups are in `log_id`: zero-based group 4 on source 01
(4,688 RIBBON1 blocks) and group 15 on source 03 (4,724 blocks).

| File | 0020 FIDX (B) | 0021 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| 01 | 17,205,304 | 17,218,840 | 12,007,936 |
| 02 | 17,821,700 | 17,834,948 | 12,520,608 |
| 03 | 17,635,960 | 17,649,976 | 12,552,992 |
| **Total** | **52,662,964** | **52,703,764** | **37,081,536** |

Complete build moved from 22.629 s to
22.637 s (22.721, 22.637, 22.571 s across the three trials;
3/3 below 23 s). Fresh BFI5 took
20.786 s. The FIDX timer includes file
and directory syncs; BFI5 closes without equivalent syncs.
File verification runs outside the build timer.

## Query and batch results

| Query | Case | 0020 cold (ms) | 0021 cold (ms) | BFI5 cold (ms) | Cold ratio | 0020 warm (ms) | 0021 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 165.430 | 177.032 | 257.592 | 1.455× | 49.700 | 49.759 | 163.818 | 3.292× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 122.344 | 120.924 | 299.803 | 2.479× | 76.067 | 76.135 | 249.341 | 3.275× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.323 | 2.670 | 4.291 | 1.607× | 0.383 | 0.404 | 0.385 | 0.954× | 3/3 / 0/3 |
| Q3 | `url_uri / sample_hit` | 140.870 | 125.058 | 2,181.096 | 17.441× | 11.406 | 11.456 | 829.012 | 72.362× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,061.137 | 4,042.980 | 16,331.490 | 4.039× | 800.119 | 803.771 | 6,405.302 | 7.969× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 77.232 | 72.312 | 103.423 | 1.430× | 0.412 | 0.449 | 4.803 | 10.700× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 94.403 | 92.308 | 288.440 | 3.125× | 4.160 | 4.280 | 65.886 | 15.395× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 607.136 | 604.634 | 919.153 | 1.520× | 414.210 | 414.307 | 697.432 | 1.683× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 41.731 | 44.537 | 151.554 | 3.403× | 0.404 | 0.436 | 50.603 | 116.009× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 95.273 | 66.606 | 113.844 | 1.709× | 9.018 | 9.071 | 31.621 | 3.486× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 528.769 | 518.166 | 734.814 | 1.418× | 362.685 | 361.741 | 548.194 | 1.515× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 29.415 | 19.044 | 18.822 | 0.988× | 0.391 | 0.434 | 3.254 | 7.491× | 2/3 / 3/3 |

Cold cases recovered from 0020: Q9. Losses or ties: Q11. Paired wins: 35/36.
Warm cases recovered from 0020: none. Losses or ties: Q2. Paired wins: 33/36.

Warm Q2 lost all three pairs. With the stock adapter, median FIDX
sidecar open rose from 12.140 to 40.954 µs,
while reader setup fell from 14.398 to 1.610 µs.
Combined index open rose from 26.651 to 42.533 µs.
Lookup stayed near 2.8 µs and neither arm recorded storage reads.
One fewer read moved work into open but did not reduce total time.

Cold Q11 won two of three pairs, but its pooled median
was 0.222 ms behind BFI5. Cold Q9 recovered and won all three pairs.

| Cache | 0020 FIDX (s) | 0021 FIDX (s) | Fresh BFI5 (s) | 0020 speedup | 0021 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 6.988770 | 7.058730 | 19.893700 | 2.765× | 2.818× |
| Warm | 1.773480 | 1.775418 | 8.016340 | 4.509× | 4.515× |

## Sidecar syscall trace

The separate trace uses the exact timed FIDX executable with fresh
campaign sidecars. It restricts syscalls to the sidecar file and
verifies the same ordered rows and digests. The initial 64 KiB read
contains the metadata and Tier 1 where the prefix end lies inside it.
A Tier 2 window must start and end at complete stripe boundaries.
Later reads are classified by section.

| Case | 0020 cold calls (01 / 02 / 03) | 0021 cold calls | 0021 warm calls | 0021 source 02 targeted 72 B reads, cold / warm |
| --- | ---: | ---: | ---: | ---: |
| **Q2** | 2 / 2 / 2 | 1 / 1 / 1 | 1 / 1 / 1 | 0 / 0 |
| **Q5** | 2 / 5 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |
| **Q8** | — | 3 / 2 / 3 | 3 / 2 / 3 | 0 / 0 |
| **Q9** | 4 / 7 / 4 | 4 / 4 / 4 | 4 / 4 / 4 | 0 / 0 |
| **Q11** | 2 / 5 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |

The initial read covered all of Tier 1 on all three files. The audit
found only `pread` data reads across 30 scoped replays. Q8 missed the
brief's two-read expectation on sources 01 and 03: each made one
extra 288-byte read in the striped body, at offsets belonging to its
seed-2 `log_id` group. Those reads are separate from the eliminated
tail reads on source 02. The trace measures byte ranges and call
counts, not physical disk seeks.

| Source 02 cold case | 0020 FIDX elapsed (ms) | 0021 FIDX elapsed (ms) | Fresh BFI5 elapsed (ms) | 0020 → 0021 FIDX lookup (ms) | 0020 → 0021 FIDX `read_bytes` (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q5-cold | 29.694 | 24.899 | 39.487 | 14.468 → 7.250 | 73,728 → 180,224 |
| Q9-cold | 33.307 | 25.880 | 30.744 | 24.422 → 14.467 | 675,840 → 778,240 |
| Q11-cold | 27.853 | 1.032 | 6.250 | 27.189 → 0.094 | 61,440 → 163,840 |

Source 02's cold Q11 fell from 27.853 to 1.032 ms even as its
`read_bytes` rose. The pooled cold Q11 still missed on the median
of trials summed across all three files.

[Results](results.json) contain the paired trial values and per-file
syscall geometry. [Source provenance](source-provenance.json) pins
the executable, corpus and archive hashes. The
[evidence archive](evidence.tar.gz) and [reproduction steps](reproduce.md)
allow the JSON to be rederived from the published receipts.
