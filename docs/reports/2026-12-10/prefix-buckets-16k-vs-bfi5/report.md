---
doc_id: fidx-prefix-buckets-16k-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - prefix-buckets-16k-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX prefix BUCKETS and 16 KiB open versus Tide BFI5 v2

0023 won **12/12 cold** and **12/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **195/196** groups and built in
**22.593 s**. The sidecars use
**52.744 MB (1.42239× BFI5)**.
All **702/702** ordered-row and digest checks, **9/9** file checks and
**5/5** CTests passed.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exactness | 702 exact rows/digests, 9 file checks, 5 CTests | 702/702, 9/9, 5/5 | Pass |
| RIBBON1 layout | Tiny groups, then small columns, then full groups in 256 stripes | 3 Tier 1a, 49 Tier 1b, 144 Tier 2 groups | Pass |
| Initial read | 16 KiB | 16 KiB in each traced replay | Pass |
| BUCKETS coverage | Immediately after COLUMNS; end at most 16,384 B | 6,468 / 6,944 / 7,004 B (01 / 02 / 03) | Pass |
| Separate BUCKETS reads on Q3, Q6, Q9 | 0 | 0 | Pass |
| Seed 1 | At least 195/196 | 195/196 | Pass |
| Total storage | At most 52.8 MB | 52,744,372 B | Pass |
| Storage ratio | At most 1.43× BFI5 | 1.42239× | Pass |
| Complete build | Below 23.0 s | 22.592560 s | Pass |
| Cold scenario sweep | 12/12 | 12/12 | Pass |
| Warm scenario sweep | 12/12 | 12/12 | Pass |
| Warm paired wins | 36/36 | 35/36 | Miss |
| Warm Q2 elapsed | Below 0.389 ms | 0.389938 ms | Miss |
| Warm batch speedup | At least 4.50× | 4.504× | Pass |
| Q2 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Q9 sidecar `pread` calls | 3 / 3 / 3 | 3 / 3 / 3 | Pass |
| Q11 sidecar `pread` calls | 2 / 2 / 2 | 2 / 2 / 2 | Pass |

## Match and method

[Feedback 0023](../../../../feedback/0023-inline-buckets-zero-alloc-open.md)
measures `3186b4bda03ca132d23353cf9718bbeaf005725a` on the same physical
Intel Xeon Platinum 8336C host as
[0022](../tier1a-8k-vs-bfi5/report.md). Its one-minute
load average ranged from 1.49 to 2.93 across 37 samples on
128 logical CPUs. The corpus contains 14,051,789 rows in
49 row groups and 36 file-local equality representatives.

The C API, stock replay adapter and codec match 0022 byte for byte.
The timed adapter links the newly built FIDX library.
Each arm freshly builds all four columns against 2,765,414,661
compressed Parquet bytes. All nine fresh BFI5 v2 sidecars match the 0022
control's hashes and structures. BFI5 builds outside production
auto-disable and the file budget. FIDX uses `h(r)` throughout.

Three paired builds and three paired replays per file alternate arm
order on CPU 8. The journal confirms FIDX goes first in trials 1 and 3
and BFI5 goes first in trial 2. Both arms and the full scan check ordered rows and
digests against the same oracle. Cold means eviction-advised; warm
reopens within the process. Each scenario is scored by the median of
three source-summed trials. A paired win means lower time within that
pair, so the two counts can differ.

## Layout, seed convergence and build

The stored order is `HEADER`, `SECTIONS`, `ROWS`, `COLUMNS`, `BUCKETS`,
`RIBBON1`, `RIBBON2`, `PAGE_MAP`, then `CRC32C`. The audit checks the
contiguous section offsets, verifies exact bucket boundaries against
`PAGE_MAP`, and checks the Ribbon guards. RIBBON1 retains Tier 1a
for tiny groups from striped columns, Tier 1b for small columns, and
Tier 2 for full groups in 256 stripes. The version field remains 1;
the run uses freshly rebuilt files for the new layout.

| Source | BUCKETS start (B) | BUCKETS size (B) | BUCKETS end (B) | Tier 1a end (B) | Tier 1b end (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 1,368 | 5,100 | 6,468 | 6,468 | 35,268 |
| 02 | 1,504 | 5,440 | 6,944 | 23,936 | 57,632 |
| 03 | 1,504 | 5,500 | 7,004 | 7,004 | 42,212 |

| Column | Seed 1 groups (0022 → 0023) |
| --- | ---: |
| `domain` | 49 → 49 |
| `url_uri` | 49 → 49 |
| `log_id` | 48 → 48 |
| `device_id` | 49 → 49 |

| File | 0022 FIDX (B) | 0023 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| 01 | 17,231,992 | 17,231,992 | 12,007,936 |
| 02 | 17,848,196 | 17,848,196 | 12,520,608 |
| 03 | 17,664,184 | 17,664,184 | 12,552,992 |
| **Total** | **52,744,372** | **52,744,372** | **37,081,536** |

Every FIDX section retained its 0022 length on each file.

Complete build moved from 22.560 s to
22.593 s (22.676, 22.593, 22.547 s across the three trials;
3/3 below 23 s). Fresh BFI5 took
20.756 s. The FIDX timer includes file
and directory syncs; BFI5 closes without equivalent syncs.
File verification runs outside the build timer.

## Query and batch results

| Query | Case | 0022 cold (ms) | 0023 cold (ms) | BFI5 cold (ms) | Cold ratio | 0022 warm (ms) | 0023 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 148.132 | 149.386 | 257.031 | 1.721× | 49.631 | 49.734 | 164.077 | 3.299× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 121.513 | 122.470 | 287.535 | 2.348× | 76.132 | 76.286 | 248.681 | 3.260× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.539 | 2.810 | 4.339 | 1.544× | 0.392 | 0.390 | 0.395 | 1.013× | 3/3 / 2/3 |
| Q3 | `url_uri / sample_hit` | 135.331 | 106.264 | 2,165.799 | 20.381× | 11.406 | 11.446 | 829.294 | 72.454× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,088.344 | 4,090.720 | 16,365.270 | 4.001× | 802.692 | 801.536 | 6,400.895 | 7.986× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 61.952 | 64.596 | 73.457 | 1.137× | 0.416 | 0.422 | 4.783 | 11.324× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 74.532 | 86.110 | 214.100 | 2.486× | 3.333 | 3.369 | 66.422 | 19.714× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 612.827 | 604.014 | 931.232 | 1.542× | 413.849 | 415.880 | 698.757 | 1.680× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 48.021 | 60.690 | 132.274 | 2.180× | 0.402 | 0.402 | 50.894 | 126.698× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 93.943 | 71.755 | 88.260 | 1.230× | 9.028 | 9.104 | 31.717 | 3.484× | 2/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 560.313 | 570.171 | 748.572 | 1.313× | 363.760 | 361.958 | 550.710 | 1.521× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 2.349 | 14.775 | 18.798 | 1.272× | 0.382 | 0.387 | 3.233 | 8.357× | 3/3 / 3/3 |

Cold cases recovered from 0022: Q9. Losses or ties: none. Paired wins: 35/36.
Warm cases recovered from 0022: Q2. Losses or ties: none. Paired wins: 35/36.

For warm Q2, median FIDX sidecar open moved from
12.506 to 13.570 µs, while reader setup moved
from 14.303 to 17.214 µs. The median of the
combined open phases went from 26.812 to 30.784 µs.
The stock adapter measures these phases in the timed run.

Warm Q2 won two of three pairs and beat fresh BFI5 by 4.933 µs by
median. It missed the separate 0.389 ms cap by 0.938 µs and was the
only lost warm pair. Cold Q9 recovered: FIDX fell from 93.943 to
71.755 ms and beat fresh BFI5's 88.260 ms by median, winning two of
three pairs. Cold Q11 won all three pairs, though its FIDX median
rose from 2.349 to 14.775 ms.

| Cache | 0022 FIDX (s) | 0023 FIDX (s) | Fresh BFI5 (s) | 0022 speedup | 0023 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 7.195250 | 7.028240 | 19.718150 | 2.735× | 2.806× |
| Warm | 1.771629 | 1.774690 | 7.992750 | 4.512× | 4.504× |

## Sidecar syscall trace

The separate trace uses the exact timed FIDX executable with fresh
campaign sidecars. It restricts syscalls to the sidecar file and
verifies the same ordered rows and digests. The initial 16 KiB read
includes BUCKETS. A separate BUCKETS `pread` is any later request
whose byte interval intersects that section. A Tier 2 window must
start and end at complete stripe boundaries. A column tail read
starts where the initial read stops, or at the start of the column
if there was no overlap.

| Case | 0022 cold calls (01 / 02 / 03) | 0023 cold calls | 0023 warm calls | Separate BUCKETS reads (cold / warm, all files) |
| --- | ---: | ---: | ---: | ---: |
| **Q2** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |
| **Q3** | — | 3 / 4 / 3 | 3 / 4 / 3 | 0 / 0 |
| **Q5** | 2 / 3 / 2 | 2 / 3 / 2 | 2 / 3 / 2 | 0 / 0 |
| **Q6** | — | 4 / 4 / 3 | 4 / 4 / 3 | 0 / 0 |
| **Q8** | 3 / 3 / 2 | 3 / 3 / 2 | 3 / 3 / 2 | 0 / 0 |
| **Q9** | 4 / 4 / 4 | 3 / 3 / 3 | 3 / 3 / 3 | 0 / 0 |
| **Q11** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |

The audit found only `pread` data reads
across 42 scoped replays. The following table lists the cold read
lengths in call order. The trace records byte ranges and call counts,
which do not measure physical seeks.

| Cold case | Source 01 reads (B) | Source 02 reads (B) | Source 03 reads (B) |
| --- | ---: | ---: | ---: |
| **Q2** | 16,384 + 18,884 | 16,384 + 33,696 | 16,384 + 25,828 |
| **Q5** | 16,384 + 24,480 | 16,384 + 5,040 + 25,680 | 16,384 + 48,024 |
| **Q9** | 16,384 + 12,960 + 33,136 | 16,384 + 12,960 + 34,616 | 16,384 + 26,136 + 34,928 |
| **Q11** | 16,384 + 12,960 | 16,384 + 12,768 | 16,384 + 39,744 |

| Q2 source | Domain bytes reused from open | Domain tail read (B) | Total requested by pread, 0022 → 0023 (B) |
| --- | ---: | ---: | ---: |
| 01 | 9,916 | 18,884 | 36,992 → 35,268 |
| 02 | 0 | 33,696 | 41,888 → 50,080 |
| 03 | 9,380 | 25,828 | 43,400 → 42,212 |

Q2 reused `domain` bytes on sources 01 and 03. On source 02 the
column starts at byte 23,936, beyond the initial read, so the full
extent still needs a second call. Across all three files the traced
Q2 requests increased from 122,280 B to 127,560 B.

The source implements one file-handle allocation here: the section
directory, four column descriptors and initial metadata all fit in
the inline storage. The syscall trace verifies file reads; allocation
counts follow from the reader code and observed file layout.

| Source 02 cold case | 0022 FIDX elapsed (ms) | 0023 FIDX elapsed (ms) | Fresh BFI5 elapsed (ms) | 0022 → 0023 FIDX lookup (ms) | 0022 → 0023 FIDX `read_bytes` (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q5-cold | 24.118 | 20.873 | 29.960 | 2.717 → 5.243 | 159,744 → 143,360 |
| Q9-cold | 28.147 | 26.003 | 31.133 | 18.213 → 15.304 | 659,456 → 671,744 |
| Q11-cold | 0.753 | 0.794 | 6.248 | 0.099 → 0.101 | 49,152 → 65,536 |

This table shows source 02 alone. The sweep uses medians of pooled
trials across all three sources.

[Results](results.json) contain the paired trial values and per-file
syscall geometry. [Source provenance](source-provenance.json) pins
the executable, corpus and archive hashes. The
[evidence archive](evidence.tar.gz) and [reproduction steps](reproduce.md)
allow the JSON to be rederived from the published receipts.
