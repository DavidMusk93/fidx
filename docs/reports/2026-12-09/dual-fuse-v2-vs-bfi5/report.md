---
doc_id: fidx-dual-fuse-v2-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - dual-fuse-v2-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 4-wise Dual Fuse FIDX versus Tide BFI5 v2

V2 reduced the index to **60.90 MB**, down **17.64%** from 0005 and
**1.64×** the size of BFI5. It reached the storage target. Frequent URI
reads fell **21.47%**, from **686.61 MB to 539.22 MB**, but remained above
both the **420 MB** target and old FIDX's **279.06 MB**. Warm batch time
improved from **5.07 s to 4.26 s** and was **1.97× faster** than fresh
BFI5, below the 2.2× goal.

## Matched run

[Feedback 0006](../../../../feedback/0006-dual-fuse-v2-vs-bfi5-real-corpus.md)
reruns [0005](../../2026-12-08/dual-fuse-vs-bfi5/report.md) with the
4-wise implementation at `8b4cee1df08dfe26f430d7dff93787ac9991c26c`.
This report uses **V1** for the 3-wise Dual Fuse measured in 0005 and
**V2** for this 4-wise layout. Those labels distinguish the experiments;
the FIDX header version remains `1`. Tide BFI5 v2 is a separate format.

Both indexes cover `log_id`, `device_id`, `domain`, and `url_uri` on the
same three TLB captures: **14,051,789 rows, 49 row groups**, and
**2,765,414,661 bytes** of indexed compressed Parquet chunks. FIDX uses
full-value `h(r)` on all four columns. The Parquet, workload, and oracle
hashes match 0005 exactly, including all 36 file-local query representatives.
No keys were resampled. Each file and column contributes an observed value,
a first-group frequent value, and a verified miss.

The stock `fidx-parquet-replay` target was rebuilt against the pinned
Tide Arrow/Parquet 8 SDK, with all five CTest checks passing. The measured
four-column adapter and runner are byte-identical to 0005 at the source
level; the FIDX implementation archive changed. BFI5 and full scan use
the unchanged original executable and DSO closure, including native
FringeDB `40547f42b157158fbe78597a7c032623e292e0e5`. The forced-coverage
BFI configuration excludes production auto-disable and its 1% budget.

Three paired build trials alternate FIDX/BFI5 order; three paired replay
trials alternate scan/FIDX/BFI5 and its reverse, with FIDX in the middle.
Each replay child reopens after eviction advice, then reopens warm in the
same process. These are cache protocols, not proof of device temperature
or resident-index latency. Timed arms run serially on CPU 8 of a shared
Xeon Platinum 8457C host. 0005 used the same runner, binding, and runtime
providers in a separate session; the pre-Fuse FIDX study ran in a CF
container. Historical times are reference measurements. The fresh
BFI5 control provides the head-to-head comparison for this run.

Generation measures Parquet open, decode and nullable materialization,
index construction, file output, and builder cleanup. FIDX's file and
directory syncs and rename are inside its timer. The BFI5 writer closes
without equivalent syncs. Build cache state is unnormalized; post-build
CRC, section readback, and hashing are outside the timer. The raw `encode_s`
subtimers retain their arm-specific boundaries from 0005 and should not be
compared as complete encoding costs.

## Storage accounting

| Source | Old FIDX (B) | 0005 Dual Fuse (B) | V2 Dual Fuse (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: | ---: |
| `01` | 109,840,713 | 24,068,756 | 19,848,508 | 12,007,936 |
| `02` | 105,802,382 | 24,976,108 | 20,537,338 | 12,520,608 |
| `03` | 108,694,741 | 24,897,180 | 20,511,004 | 12,552,992 |
| **Total** | **324,337,836** | **73,942,044** | **60,896,850** | **37,081,536** |

| V2 section | `01` (B) | `02` (B) | `03` (B) | V2 total (B) | 0005 total (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `ROWS` | 60 | 68 | 68 | 196 | 196 |
| `COLUMNS` | 1,580 | 1,772 | 1,772 | 5,124 | 5,124 |
| `FUSE1` | 18,852,072 | 19,558,710 | 19,481,472 | 57,892,254 | 72,085,056 |
| `FUSE2` | 961,472 | 941,984 | 992,576 | 2,896,032 | 1,748,424 |
| `PAGE_MAP` | 33,136 | 34,616 | 34,928 | 102,680 | 102,680 |
| Header, directory and CRC | 188 | 188 | 188 | 564 | 564 |
| **Complete file** | **19,848,508** | **20,537,338** | **20,511,004** | **60,896,850** | **73,942,044** |

The primary table shrank by **14,192,802 bytes**; the wider secondary
table added **1,147,608 bytes**. The other sections stayed the same size.
The complete V2 files are 2.20% of indexed compressed chunks versus
2.67% for V1 and 1.34% for BFI5. Decimal MB means 1,000,000 bytes.

| Column | V1 `FUSE1` (B) | V2 `FUSE1` (B) | V1 `FUSE2` (B) | V2 `FUSE2` (B) | V2 `COLUMNS` (B) | V2 `PAGE_MAP` (B) | V2 attributed total (B) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `device_id` | 15,689,728 | 12,475,106 | 992,640 | 1,667,456 | 1,287 | 5,696 | 14,149,545 |
| `domain` | 255,552 | 171,864 | 145,920 | 251,728 | 1,278 | 2,744 | 427,614 |
| `log_id` | 32,785,408 | 26,523,042 | 115,448 | 162,512 | 1,278 | 13,976 | 26,700,808 |
| `url_uri` | 23,354,368 | 18,722,242 | 494,416 | 814,336 | 1,281 | 80,216 | 19,618,075 |

The V2 column totals sum to 60,896,042 B. The remaining 808 B are
196 row-count bytes, 48 PMAP header bytes, and 564 file overhead bytes.
`log_id` contains the largest primary table; `device_id` contains the
largest secondary table.

| Fresh BFI5 column | Summary bytes | Detail bytes |
| --- | ---: | ---: |
| `device_id` | 0 | 7,419,744 |
| `domain` | 514,952 | 1,889,837 |
| `log_id` | 0 | 16,036,384 |
| `url_uri` | 0 | 11,219,392 |

BFI5 has 1,227 additional bytes outside those descriptor extents.
All nine new BFI5 builds match the corresponding historical sidecars
byte for byte.

The native section directory provides actual extents for `ROWS`, `COLUMNS`,
`FUSE1`, `FUSE2`, and `PAGE_MAP`. The remainder is 64 header bytes,
120 directory bytes, and four CRC bytes per file. The per-column accounting
attributes each column descriptor, the full payload of its two Fuse tables,
and its PMAP directory entries and page records. Only `ROWS`, the 16-byte
PMAP header, and the file overhead are shared. The reader checks each PMAP
slot against the producer's logical column order and the physical ordinal
from the hash-verified Parquet schema.

Each nonempty primary table contributes
`ceil(14 × segment_length × segment_count / 8) + 2` bytes, including its
two guard bytes. The secondary contributes
`4 × segment_length × segment_count` bytes. This is measured capacity
accounting, including allocation and segmentation overhead. The 9-bit
primary fingerprint's nominal uniform-match probability is `2^-9`; the
panel does not estimate an empirical false-positive rate or its ratio to BFI5.

## Generation

| Paired trial, source sum | V2 FIDX (s) | Fresh BFI5 (s) |
| --- | ---: | ---: |
| 1 | 25.98179 | 23.49514 |
| 2 | 26.40897 | 23.65974 |
| 3 | 26.17257 | 23.65247 |
| **Median** | **26.17257** | **23.65247** |

The V2 generation median was close to V1's 26.19720 s. Fresh BFI5 generated
its smaller files faster in all three paired trials. The timer boundaries
differ as described above.

## Filtering

Times are medians of the three trial sums across files. Ratios divide the
fresh BFI5 median by the fresh FIDX median; the journal retains paired ratios.

| 12-case batch | Old FIDX (s) | 0005 Dual Fuse (s) | V2 Dual Fuse (s) | Fresh BFI5 (s) | Fresh scan (s) | Fresh BFI5 / V2 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | 4.13233 | 6.09835 | 5.41011 | 9.45735 | 16.32105 | 1.75× |
| Warm | 2.98605 | 5.06782 | 4.26218 | 8.38258 | 14.73694 | 1.97× |

V2 improved over 0005 in both cache modes. All fresh paired speedups fall
short of the batch goals: **1.69–1.77× cold** versus 1.9×, and
**1.97–1.99× warm** versus 2.2×. V2's absolute latency also exceeds the
4.8 s cold and 3.8 s warm thresholds.

| Isolated representative | Matches | V2 cold (s) | BFI5 cold (s) | 0005 warm (s) | V2 warm (s) | BFI5 warm (s) | Warm BFI5 / V2 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `domain` observed | 54 | 0.23498 | 0.20973 | 0.17507 | 0.18640 | 0.15991 | 0.86× |
| `domain` frequent | 696,698 | 0.35703 | 0.31304 | 0.25715 | 0.26436 | 0.25027 | 0.95× |
| `domain` miss | 0 | 0.01045 | 0.00819 | 0.00067 | 0.00060 | 0.00048 | 0.79× |
| `url_uri` observed | 3 | 0.08908 | 1.00068 | 0.02346 | 0.03008 | 0.91147 | 30.30× |
| `url_uri` frequent | 50,392 | 3.25161 | 7.52289 | 3.43455 | 2.67652 | 6.82537 | 2.55× |
| `url_uri` miss | 0 | 0.04275 | 0.02566 | 0.00129 | 0.00114 | 0.00580 | 5.09× |
| `log_id` observed | 3 | 0.04993 | 0.10237 | 0.00747 | 0.00626 | 0.06894 | 11.01× |
| `log_id` frequent | 43,115 | 0.85903 | 0.81906 | 0.66298 | 0.66557 | 0.68193 | 1.02× |
| `log_id` miss | 0 | 0.04017 | 0.08682 | 0.00266 | 0.00125 | 0.05064 | 40.45× |
| `device_id` observed | 3 | 0.06660 | 0.06238 | 0.01456 | 0.01494 | 0.03239 | 2.17× |
| `device_id` frequent | 6,945,034 | 0.79392 | 0.70504 | 0.56667 | 0.61289 | 0.57865 | 0.94× |
| `device_id` miss | 0 | 0.03869 | 0.01750 | 0.00108 | 0.00112 | 0.00393 | 3.51× |

The sparse log hit met both goals (6.260 ms and 11.01×). The sparse URI
hit met the relative goal (30.30× versus a 25× target) but just missed
the 30 ms absolute goal at **30.082 ms**. The results describe these
representatives; they are not latency percentiles.

## Frequent URI

V1 mapped a multi-block key to four-block coarse buckets and expanded
each bucket at read time, or fell back to the full group above eight
occupied coarse buckets. V2 stores the exact 30-block mask and falls back
above 15 occupied blocks. Exact block membership removes V1's coarse
expansion, but V2's individual blocks are larger and retained ranges
still select whole Parquet pages. The effect on logical data read depends
on where the original values land in each file.

The isolated frequent URI case is query ordinal `4`. `decoded_rows`
counts positions decoded after selecting pages or chunks. `parquet_bytes`
counts logical compressed Parquet data bytes and excludes footer and sidecar
bytes. Report medians of the three source-summed warm trials for V1, V2, and
fresh BFI5; the pre-Fuse comparison uses its published first-trial counters.
The raw journal retains per-source counters, timings, and cache modes.

| Frequent `url_uri`, warm | Decoded rows | Logical Parquet bytes | Fallback groups |
| --- | ---: | ---: | ---: |
| Old FIDX | 1,726,400 | 279,062,897 | 2 |
| 0005 Dual Fuse | 3,954,368 | 686,613,858 | 9 |
| V2 Dual Fuse | 3,152,672 | 539,222,523 | 5 |
| Fresh BFI5 | 7,145,798 | 1,362,078,255 | 0 |

| Source | V1 decoded rows | V2 decoded rows | V1 Parquet bytes | V2 Parquet bytes | V1 → V2 fallback groups |
| --- | ---: | ---: | ---: | ---: | ---: |
| `01` | 196,608 | 143,360 | 46,247,530 | 33,296,888 | 0 → 0 |
| `02` | 710,592 | 669,632 | 104,014,103 | 92,352,902 | 2 → 2 |
| `03` | 3,047,168 | 2,339,680 | 536,352,225 | 413,572,733 | 7 → 3 |

File `03` accounts for 122.78 MB of the 147.39 MB reduction. It still
dominates V2's frequent URI read cost. The experiment changes primary
fingerprints, block geometry, and hot-key classification together with
secondary expansion. The aggregate work change does not isolate the effect
of any one format change.

The exact-row occupancy model matched the native candidate counts and
fallback counts on every file in all three warm trials. Candidates fell
from 159,677 to 100,000 on `01`, from 703,365 to 653,405 on `02`,
and from 2,922,495 to 1,980,437 on `03`. That explains the candidate
change through the layouts' masks and hot rules for this query. It
does not model compressed page I/O or measure fingerprint false positives.

The warm batch dropped from 821,234,830 to 673,843,495 logical Parquet
bytes and from 45,203,744 to 44,402,048 decoded positions. Those drops
match the isolated frequent URI deltas, even after the batch unions its
page ranges. The work counters explain the recovered read volume;
they do not assign the wall-time change to a single code path.

## Verification and reproduction

The accepted matrix requires 18 generation records and 702 replay records:
three files, three replay trials, 13 batch/isolated cases, three arms, and
two cache modes. Each native filtering path compares exact ordered
`(row group, row)` positions with the original-byte oracle. The driver
also checks every `result_digest` against the immutable original manifest and
against the corresponding fresh full scan. **All 702 replay records matched,
with zero missing or extra rows and zero digest mismatches**. All nine `.fidx`
files passed `fidx_verify_file`. Post-run readback confirmed lengths and hashes
for all 18 artifacts. Each file's build outputs are byte-identical across
its three trials per format; the last pair per file feeds replay as in 0005.
Rebuilding from the pinned source reproduced the measured FIDX library and
executable byte for byte.

The [evidence archive](evidence.tar.gz) contains the raw accepted journal,
key-free readback receipts, CTest logs, and reproduction scripts. The
[machine-readable results](results.json) include paired measurements,
historical counter references and per-column bytes.
[Source provenance](source-provenance.json) binds the measured commit,
clean rebuild, original inputs, and SDK. Only key-free evidence is
published. Follow the [reproduction guide](reproduce.md) to rerun with
authorized private inputs.
