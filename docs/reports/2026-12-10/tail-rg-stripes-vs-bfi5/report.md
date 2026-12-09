---
doc_id: fidx-tail-rg-stripes-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - tail-rg-stripes-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX tail row groups and stripe windows versus Tide BFI5 v2

0020 won **10/12 cold** and **12/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **194/196** groups and built in
**22.629 s**. The sidecars use
**52.663 MB (1.42019× BFI5)**.
All **702/702** ordered-row and digest checks, **9/9** file checks and
**5/5** CTests passed.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exactness | 702 exact rows/digests, 9 file checks, 5 CTests | 702/702, 9/9, 5/5 | Pass |
| Layout | Contiguous `domain`, 256 stripes for each large column | 49 contiguous, 147 striped groups | Pass |
| Seed 1 | At least 195/196 | 194/196 | Miss |
| Seed 1 in `url_uri` | 49/49 | 49/49 | Pass |
| Seed 1 in `device_id` | 49/49 | 49/49 | Pass |
| Total storage | At most 52.8 MB | 52,662,964 B | Pass |
| Storage ratio | At most 1.43× BFI5 | 1.42019× | Pass |
| Complete build | Below 23.0 s | 22.629380 s | Pass |
| Cold scenario sweep | 12/12 | 10/12 | Miss |
| Warm scenario sweep | 12/12 | 12/12 | Pass |
| Warm paired wins | 36/36 | 36/36 | Pass |
| Warm batch speedup | At least 4.45× | 4.509× | Pass |
| Source 02 Q5 cold window | Below 60 KiB | 25,680 B | Pass |
| Source 02 Q9 cold window | Below 35 KiB | 12,960 B | Pass |

## Match and method

[Feedback 0020](../../../../feedback/0020-tail-rg-stripe-window-and-seed1-100pct.md)
measures `c375fc6161ad417fd8181ad9f45d9f5ec4dc2e0e` on the same physical
Intel Xeon Platinum 8336C host as
[0019](../../2026-12-09/pread-reader-vs-bfi5/report.md). Its one-minute
load average ranged from 1.52 to 2.80 across 37 samples on
128 logical CPUs. The corpus contains 14,051,789 rows in
49 row groups and 36 file-local equality representatives.

The C API, stock replay adapter, writer layout code and Explorer match
0019 byte for byte. The timed adapter links the new FIDX library.
Each arm freshly builds all four columns against 2,765,414,661
compressed Parquet bytes. All nine fresh BFI5 v2 sidecars match the 0019
control's hashes and structures. BFI5 builds outside production
auto-disable and the file budget. FIDX uses `h(r)` throughout.

Three paired builds and three paired replays per file alternate arm
order on CPU 8. Both arms and the full scan check ordered rows and
digests against the same oracle. Cold means eviction-advised; warm
reopens within the process. Each scenario is scored by the median of
three source-summed trials. A paired win means lower time within that
pair, so the two counts can differ.

## Layout, seed convergence and build

The version field remains 1. The audit checks the 256 KiB split
between contiguous and striped RIBBON1, block guards, exact bucket
bounds, sections and hashes. In a separate compatibility check, the
0020 reader matched all six cold and warm Q2, Q5 and Q9 results on
source 01's hash-verified 0019 sidecar.

| Column | Mode | RIBBON1 bytes by file (01 / 02 / 03) | Seed 1 groups (0019 → 0020) |
| --- | --- | ---: | ---: |
| `domain` | contiguous | 28,800 / 33,696 / 35,208 | 49 → 49 |
| `url_uri` | striped | 6,330,720 / 6,528,120 / 6,125,592 | 49 → 49 |
| `log_id` | striped | 6,940,608 / 7,289,952 / 7,466,808 | 47 → 47 |
| `device_id` | striped | 3,297,504 / 3,338,352 / 3,381,456 | 48 → 49 |

The two remaining seed-2 descriptors both belong to `log_id`:
zero-based row group 4 on source 01 (4,679 RIBBON1 blocks) and group
15 on source 03 (4,715 blocks).

| File | 0019 FIDX (B) | 0020 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| 01 | 17,153,656 | 17,205,304 | 12,007,936 |
| 02 | 17,767,844 | 17,821,700 | 12,520,608 |
| 03 | 17,576,536 | 17,635,960 | 12,552,992 |
| **Total** | **52,498,036** | **52,662,964** | **37,081,536** |

Complete build moved from 22.731 s to
22.629 s (22.629, 22.593, 22.647 s across the three trials;
3/3 below 23 s). Fresh BFI5 took
20.714 s. The FIDX timer includes file
and directory syncs; BFI5 closes without equivalent syncs.
File verification runs outside the build timer.

## Query and batch results

| Query | Case | 0019 cold (ms) | 0020 cold (ms) | BFI5 cold (ms) | Cold ratio | 0019 warm (ms) | 0020 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 157.590 | 165.430 | 271.311 | 1.640× | 49.777 | 49.700 | 164.014 | 3.300× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 120.740 | 122.344 | 289.676 | 2.368× | 76.124 | 76.067 | 248.604 | 3.268× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.343 | 2.323 | 4.191 | 1.804× | 0.383 | 0.383 | 0.391 | 1.021× | 3/3 / 3/3 |
| Q3 | `url_uri / sample_hit` | 130.077 | 140.870 | 2,189.760 | 15.545× | 11.495 | 11.406 | 829.666 | 72.736× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,110.013 | 4,061.137 | 16,310.420 | 4.016× | 797.537 | 800.119 | 6,393.468 | 7.991× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 69.837 | 77.232 | 104.037 | 1.347× | 0.434 | 0.412 | 4.817 | 11.690× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 83.952 | 94.403 | 254.988 | 2.701× | 3.392 | 4.160 | 65.972 | 15.859× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 604.107 | 607.136 | 908.229 | 1.496× | 415.847 | 414.210 | 696.601 | 1.682× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 53.001 | 41.731 | 133.279 | 3.194× | 0.441 | 0.404 | 50.696 | 125.518× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 71.223 | 95.273 | 76.592 | 0.804× | 9.037 | 9.018 | 31.711 | 3.517× | 1/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 538.344 | 528.769 | 733.718 | 1.388× | 361.980 | 362.685 | 549.317 | 1.515× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 19.491 | 29.415 | 18.861 | 0.641× | 0.419 | 0.391 | 3.251 | 8.306× | 1/3 / 3/3 |

Cold cases recovered from 0019: none. Losses or ties: Q9, Q11. Paired wins: 32/36.
Warm cases recovered from 0019: none. Losses or ties: none. Paired wins: 36/36.

Cold Q9 and Q11 each won one of three pairs. Compared with 0019,
FIDX's median cold lookup rose from 33.807 to 60.111 ms on Q9 and
from 17.541 to 27.440 ms on Q11. FIDX's process `read_bytes` fell
on both cases, from 2,113,536 to 2,015,232 B on Q9 and from
282,624 to 188,416 B on Q11. Fresh BFI5 also ran substantially
faster on Q9 than in 0019 (76.592 vs 132.315 ms). Smaller reads
did not shorten these two lookups. The trace establishes which
bytes were requested; it does not isolate the delay of each read.

| Cache | 0019 FIDX (s) | 0020 FIDX (s) | Fresh BFI5 (s) | 0019 speedup | 0020 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 6.953720 | 6.988770 | 19.321440 | 2.776× | 2.765× |
| Warm | 1.773178 | 1.773480 | 7.997390 | 4.508× | 4.509× |

## Sidecar syscall trace

The separate trace uses the exact timed FIDX executable with fresh
campaign sidecars. It restricts syscalls to the sidecar file and
verifies the same ordered rows and digests. The initial 8 KiB
metadata read and any following targeted reads are counted
separately from the main stripe window. The window is the first
subsequent read spanning complete stripes of the queried column,
as confirmed against the file layout.

0020 excludes groups under 256 RIBBON1 blocks from sizing the main
window. Those groups still participate in lookup and can trigger
targeted reads when their blocks fall outside that window.

| Source 02 | 0019 cold window (B) | 0020 cold window (B) | 0020 warm window (B) | 0020 cold pread calls | 0020 cold targeted RIBBON1 reads |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q5-cold | 203,256 | 25,680 | 25,680 | 5 | 3 |
| Q9-cold | 116,568 | 12,960 | 12,960 | 7 | 3 |

On source 02, Q5's targeted reads (72, 72, 72 B) all touch the tiny group at zero-based index 2.
On source 02, Q9's targeted reads (72, 72, 72 B) all touch the tiny group at zero-based index 2.

The audit found only `pread` data reads across all 24
scoped replays of Q2, Q5, Q9 and Q11. Cold Q11 issued
2 / 5 / 2 total sidecar reads on files 01 / 02 / 03.
The trace records read sizes and offsets, which are not measurements
of physical seeks.

[Results](results.json) contain the paired trial values and per-file
syscall geometry. [Source provenance](source-provenance.json) pins
the executable, corpus and archive hashes. The
[evidence archive](evidence.tar.gz) and [reproduction steps](reproduce.md)
allow the JSON to be rederived from the published receipts.
