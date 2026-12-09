---
doc_id: fidx-dual-fuse-v3-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - dual-fuse-v3-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Exact-60 Dual Fuse FIDX versus Tide BFI5 v2

V3's sidecars totaled **63.85 MB**, **1.72×** BFI5, meeting both storage
limits. Complete generation improved from **26.17 s to 25.37 s** versus
0006, but missed the 24.5 s target; fresh BFI5 took **23.08 s**.
Frequent URI reads fell from **539.22 MB to 343.15 MB**, and batch replay
met both targets at **2.15× cold** and **2.59× warm** versus fresh BFI5.

## Matched run

[Feedback 0007](../../../../feedback/0007-dual-fuse-v3-exact60-fast-build.md)
reruns [0006](../dual-fuse-v2-vs-bfi5/report.md) on FIDX
`0b632d23994a45d1513804918a562eedf46c2630`. V2 and V3 refer to the
0006 and 0007 Dual Fuse layouts; the FIDX header version remains `1`.
Tide BFI5 v2 is the separate native baseline format.

The exact three TLB Parquet captures contain **14,051,789 rows in 49 row
groups**, with **2,765,414,661 bytes** of compressed indexed chunks.
Both indexes cover `log_id`, `device_id`, `domain`, and `url_uri`.
All FIDX columns use full-value `h(r)`. All 36 file-local equality
queries are unchanged: one observed value, one first-group frequent
value, and one verified absent value per column per file.

The pinned Tide Arrow/Parquet 8 build completed, including
`fidx-parquet-replay` and all five CTest checks. The timed four-column
adapter and runner are byte-identical to 0006 at the source level,
linked with the V3 static library. The original BFI5 and full-scan
executable and runtime libraries are unchanged. The BFI5 run uses forced
four-column coverage with native adaptive encodings, outside the
production auto-disable and 1% file-budget policies.

There are three paired builds and three paired replay trials per file.
Build order alternates FIDX/BFI5 and its reverse; replay alternates
scan/FIDX/BFI5 and its reverse. The same child reopens after eviction
advice and then reopens warm. Timed processes ran serially on CPU 8
of a shared Xeon Platinum 8457C host. Cold means eviction-advised,
not proof of a physical device read. 0006 is a historical reference
from a separate session using the same executable inputs and protocol;
the fresh BFI5 results form the paired comparison here.

## Complete sidecars and generation

| Source | 0006 V2 (B) | 0007 V3 (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 19,848,508 | 20,829,436 | 12,007,936 |
| `02` | 20,537,338 | 21,494,170 | 12,520,608 |
| `03` | 20,511,004 | 21,526,108 | 12,552,992 |
| **Total** | **60,896,850** | **63,849,714** | **37,081,536** |

| Section | V2 total (B) | V3 `01` (B) | V3 `02` (B) | V3 `03` (B) | V3 total (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `ROWS` | 196 | 60 | 68 | 68 | 196 |
| `COLUMNS` | 5,124 | 1,580 | 1,772 | 1,772 | 5,124 |
| `FUSE1` | 57,892,254 | 18,852,072 | 19,558,710 | 19,481,472 | 57,892,254 |
| `FUSE2` | 2,896,032 | 1,942,400 | 1,898,816 | 2,007,680 | 5,848,896 |
| `PAGE_MAP` | 102,680 | 33,136 | 34,616 | 34,928 | 102,680 |
| Header, directory and CRC | 564 | 188 | 188 | 188 | 564 |
| **Complete files** | **60,896,850** | **20,829,436** | **21,494,170** | **21,526,108** | **63,849,714** |

The **2,952,864 B** increase (4.85%) is entirely in `FUSE2`. The full
V3 files consume 2.31% of indexed compressed chunk bytes versus 2.20%
for V2 and 1.34% for BFI5. MB here is decimal.

Both layouts use a packed 14-bit primary table: a 9-bit fingerprint
and a five-bit tag. V3 uses an eight-byte secondary slot that stores a
60-block mask and a four-bit fingerprint, versus V2's four-byte
secondary slot. The independent byte readback computes primary bytes as
`ceil(14 × capacity / 8) + 2` for a nonempty table and secondary bytes
as `8 × capacity`, then reconciles the column totals with native section
extents and complete file lengths.

| Column | `FUSE1` both layouts (B) | V2 `FUSE2` (B) | V3 `FUSE2` (B) | V3 attributed total (B) |
| --- | ---: | ---: | ---: | ---: |
| `device_id` | 12,475,106 | 1,667,456 | 3,334,912 | 15,817,001 |
| `domain` | 171,864 | 251,728 | 530,080 | 705,966 |
| `log_id` | 26,523,042 | 162,512 | 325,536 | 26,863,832 |
| `url_uri` | 18,722,242 | 814,336 | 1,658,368 | 20,462,107 |

The attributed totals include each column's descriptors and page-map
records. Their sum is 808 B short of the full files: 196 B for `ROWS`,
48 B for the shared page-map headers, and 564 B for outer file overhead.
All nine BFI5 files match their historical sidecar hashes byte for byte.

The generation timer covers loading the original chunks, nullable
materialization, building and writing the complete sidecar, and cleanup.
FIDX's file sync, rename and parent directory sync are timed; the BFI5
writer closes the file without equivalent syncs. Verification and
post-run hashing are outside the timer. Input cache state before generation
is unnormalized. The 0007 pure-C build claim does not predict total
Parquet generation time; this benchmark does not isolate the effect of
the builder's row tracking, sort, lazy secondary allocation, or peel changes.

| Generation, source-summed trial | 0006 V2 (s) | V3 (s) | Fresh BFI5 (s) |
| --- | ---: | ---: | ---: |
| 1 | 25.98179 | 25.53316 | 23.32725 |
| 2 | 26.40897 | 25.37187 | 23.07745 |
| 3 | 26.17257 | 25.27941 | 23.02346 |
| **Median** | **26.17257** | **25.37187** | **23.07745** |

The V3 median was **0.80 s (3.06%)** below the 0006 reference and
**2.29 s** above the fresh BFI5 median. BFI5 took less time in all three
paired trials. The earlier TPC-H pure-C improvement and this complete
generation comparison measure different work.

## Batch filtering

Times are medians of three trial sums across files. The speedup divides
the BFI5 median by the FIDX median in each run, with the per-trial ratios
retained separately.

| 12-case batch | 0006 V2 (s) | 0006 BFI5 (s) | V3 (s) | Fresh BFI5 (s) | Fresh full scan (s) | V2 speedup | V3 speedup |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | 5.41011 | 9.45735 | **4.38823** | 9.42577 | 16.21589 | 1.75× | **2.15×** |
| Warm | 4.26218 | 8.38258 | **3.23494** | 8.36462 | 14.32624 | 1.97× | **2.59×** |

V3 lowered the historical batch times by 18.89% cold and 24.10% warm.
All fresh paired ratios beat the 1.9×/2.2× goals: **2.15–2.17× cold** and
**2.49–2.62× warm**. Both absolute targets (4.8 s cold, 3.8 s warm) passed.

Warm batch replay read **479,638,528 B** and decoded **43,394,560 positions**
in V3, versus **673,843,495 B** and **44,402,048 positions** in V2.
The 194.20 MB batch reduction is close to the 196.07 MB isolated frequent
URI reduction. Batch replay unions selected pages, so isolated-case byte
reductions do not sum directly to the batch reduction. This is a work
comparison; it does not assign the entire elapsed-time improvement to URI.

## Frequent URI work

V2 selects one 10,000-row block for a primary tag in a 300,000-row group.
V3 divides the group into sixty 5,000-row blocks but still selects the
whole 10,000-row pair for a primary tag. Its secondary table can select
the individual fine blocks when a key spans more than one pair. V2
falls back above fifteen occupied blocks; V3 falls back above thirty fine
blocks. So V3 can retain a fine mask for some groups where V2 fell back,
while both layouts still read whole selected Parquet pages.

Two adjacent V3 blocks form each V2 block. For a present key, any mask
with more than 30 fine blocks must cover more than 15 V2 blocks. The
reverse does not follow: a key can touch many V2 blocks but only one
fine block within each. This is why a wider payload can avoid fallback
as well as prune within a retained V2 block. Absent-key fingerprint
matches and total decode work are separate effects.

The frequent URI is isolated query ordinal `4`, with 50,392 matching
rows across the three files. Logical data bytes count compressed reads
of selected Parquet pages or BFI5-retained chunks, including dictionary
reads as needed. They exclude footer and sidecar bytes and do not measure
storage-device traffic. `decoded_rows` counts the positions decoded after
selection. The URI occupancy model starts from exact oracle rows and
predicts candidate rows and hot fallback, not decoded pages or elapsed time.

| Frequent `url_uri`, warm | Decoded rows | Logical Parquet bytes | Fallback groups |
| --- | ---: | ---: | ---: |
| Old FIDX | 1,726,400 | 279,062,897 | 2 |
| 0006 V2 | 3,152,672 | 539,222,523 | 5 |
| V3 | **2,136,992** | **343,150,980** | **0** |
| Fresh BFI5 | 7,145,798 | 1,362,078,255 | 0 |

The work counters are medians of the three source-summed warm trials;
old FIDX uses the first-trial counters from the original study. V3 met the
420 MB goal: bytes decreased **36.36%** and decoded positions **32.22%**
from 0006. V3 still read 64.09 MB more than pre-Fuse FIDX on this case.

| Source | V2 rows | V3 rows | V2 bytes | V3 bytes | V2 → V3 fallback |
| --- | ---: | ---: | ---: | ---: | ---: |
| `01` | 143,360 | 90,112 | 33,296,888 | 23,098,358 | 0 → 0 |
| `02` | 669,632 | 376,832 | 92,352,902 | 51,889,555 | 2 → 0 |
| `03` | 2,339,680 | 1,670,048 | 413,572,733 | 268,163,067 | 3 → 0 |

File `03` accounted for 145.41 MB of the 196.07 MB reduction and still
dominates the remaining URI work.

The oracle occupancy model matches measured candidate and fallback counts
for each file in all three warm trials of both layouts. Candidate rows
fell from **2,733,842 to 1,266,764**. These counts include fallback rows.
The narrower masks and the change from five fallback groups to zero
account for the candidate change on these representatives; page overlap
still determines actual decoding. Warm frequent URI time fell from
2.67652 s to **1.66718 s**, versus **6.69142 s** for fresh BFI5 (4.01×).
This panel does not estimate a fingerprint false-positive rate.

## Verification and reproduction

The run accepted 18 build records and **702 replay records**: three
files, three trials, thirteen batch/isolated cases, three arms, and two
cache modes. Every native filter arm compares exact ordered `(row group,
row)` positions to the original-byte oracle. Every `result_digest` must
also match the immutable case manifest and the corresponding full scan.
The runner retains three sidecars of each format per file and verifies
each `.fidx` with `fidx_verify_file`; the final pair feeds replay as in
0006. All **702/702** ordered row lists and digests matched, with zero
missing or extra rows. All **9/9** FIDX files passed native verification;
the readback matched lengths and hashes for all **18/18** sidecars and
checked PMAP physical column ordinals against the rehashed Parquet
footers. A clean rebuild reproduced the measured FIDX executable and
static library byte for byte.

The [evidence archive](evidence.tar.gz) contains build and CTest logs,
the full trial journal, the column readback, the occupancy model and
reproduction scripts. [Machine-readable results](results.json) retain
all timing and work counters, paired ratios, and 0007 target checks.
[Source provenance](source-provenance.json) identifies the measured
revision, original input hashes, same runner, and pinned SDK and
executable hashes. For authorized re-execution, see [reproduction](reproduce.md).
