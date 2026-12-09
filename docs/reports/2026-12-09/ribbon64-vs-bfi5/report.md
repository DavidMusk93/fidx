---
doc_id: fidx-ribbon64-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - ribbon64-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Exact-62 Ribbon64 FIDX versus Tide BFI5 v2

Ribbon met the storage target at **65.71 MB (1.77× BFI5)** and reduced
the warm URI sample hit from **29.02 ms to 24.05 ms**. That hit still
missed its latency, decoded-row and speedup targets. Cold misses did
not improve over 0007, and the full batch remained faster than BFI5
but missed both cold and warm goals.

## Matched comparison

[Feedback 0008](../../../../feedback/0008-ribbon64-exact62-vs-bfi5.md)
reruns [0007](../dual-fuse-v3-vs-bfi5/report.md) on FIDX
`977ab20a69163f32acce238095a1506284438765`. Both arms index exactly
`log_id`, `device_id`, `domain` and `url_uri`. FIDX applies full-value
`h(r)` to each. The same three captured TLB Parquet files hold
**14,051,789 rows in 49 row groups** and **2,765,414,661 compressed
bytes** for the indexed columns. Parquet, workload and oracle hashes
match 0007. The 36 file-local query representatives are unchanged:
one observed value, one first-group frequent value and one verified
absent value in each column and file.

The pinned Tide Arrow/Parquet 8 build includes `fidx-parquet-replay`;
all five CTest checks passed. The timed four-column adapter has the
same generated C++ source as 0007, with the new Ribbon library linked.
Only the section labels changed in the runner. The original native BFI5
and full-scan executable and loaded libraries are unchanged. The
comparison requires four built columns; it does not apply BFI5's
production auto-disable or file budget.

Each file contributes three paired builds and three replay trials.
The runner alternates build order and reverses the scan/FIDX/BFI5 order
on the middle replay trial. Each child runs cold after eviction advice,
then reopens warm. All arms run serially on CPU 8 of a shared Xeon
Platinum 8457C host. The 0007 timings come from a separate session;
fresh BFI5 is the paired control. Reported timings are medians of the
three source-summed trial times; paired ratios remain in the JSON.

## Storage and generation

| Source | 0007 Fuse (B) | Ribbon64 (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 20,829,436 | 21,470,692 | 12,007,936 |
| `02` | 21,494,170 | 22,126,028 | 12,520,608 |
| `03` | 21,526,108 | 22,108,596 | 12,552,992 |
| **Complete total** | **63,849,714** | **65,705,316** | **37,081,536** |

Ribbon used **65.71 MB** and **1.77×** BFI5's bytes, meeting the 67 MB
and 1.8× limits. It uses 2.91% more bytes than 0007. MB is decimal.

| Complete byte accounting | 0007 Fuse (B) | Ribbon64 (B) |
| --- | ---: | ---: |
| `ROWS` | 196 | 196 |
| `COLUMNS` | 5,124 | 3,556 |
| Primary (`FUSE1` / `RIBBON1`) | 57,892,254 | 60,294,000 |
| Secondary (`FUSE2` / `RIBBON2`) | 5,848,896 | 5,304,320 |
| `PAGE_MAP` | 102,680 | 102,680 |
| Header, directory and CRC | 564 | 564 |
| **Complete total** | **63,849,714** | **65,705,316** |

The primary payload added 2.40 MB, while the secondary saved 0.54 MB.
All nine new BFI5 sidecars matched their historical bytes.

| Column | Ribbon primary (B) | Ribbon secondary (B) | Descriptors and page-map records (B) | Attributed total (B) |
| --- | ---: | ---: | ---: | ---: |
| `device_id` | 12,824,640 | 3,018,752 | 6,591 | 15,849,983 |
| `domain` | 161,400 | 482,816 | 3,630 | 647,846 |
| `log_id` | 27,837,000 | 334,848 | 14,862 | 28,186,710 |
| `url_uri` | 19,470,960 | 1,467,904 | 81,105 | 21,019,969 |

The remaining 808 B are shared row counts, page-map headers, and file overhead.

Ribbon keeps the file header version at 1, replaces the section payloads
at IDs 3 and 4, and uses 16 bytes per group descriptor instead of 24.
The byte audit uses actual section extents and attributes each nonempty
Ribbon table `(nblocks + 1) × width × 8` bytes, where the guard block
accounts for the `+1` and the widths are 15 and 64. It also attributes
column descriptors and page-map records independently and reconciles
them with the whole file.

Build time includes decoding and materializing the original Parquet
values, constructing the index, writing the complete sidecar and
cleanup. FIDX times file sync, rename and parent directory sync;
the pinned BFI writer closes its file without equivalent syncs.
File verification and hashing are outside the timer. Build input cache
state was not normalized.

| Generation, source-summed trial | 0007 Fuse (s) | Ribbon64 (s) | Fresh BFI5 (s) |
| --- | ---: | ---: | ---: |
| 1 | 25.53316 | 26.03287 | 23.52306 |
| 2 | 25.37187 | 26.18871 | 23.30458 |
| 3 | 25.27941 | 25.66988 | 23.02026 |
| **Median** | **25.37187** | **26.03287** | **23.30458** |

Ribbon generation took 0.66 s longer than the 0007 median and 2.73 s
longer than fresh BFI5. BFI5 was faster in every paired trial. Feedback
0008 sets no generation threshold.

## Observed URI

The `url_uri / sample_hit` case is query ordinal `3`, with one exact hit
per file. For a 300,000-row group, 0007's primary tag selects a 10,000-row
pair. Ribbon's primary tag can select one block of about 4,839 rows. Each
retained block can still overlap multiple 4,096-row Parquet pages, so one
row block does not guarantee one Parquet page. Decoded rows count the
positions read after page or chunk selection. Logical Parquet bytes
count compressed requested data, including dictionary reads as needed,
and exclude footer and sidecar reads.

| Warm URI sample hit | Decoded rows | Logical Parquet bytes | Time (ms) |
| --- | ---: | ---: | ---: |
| Old FIDX | 12,288 | 2,996,364 | 16.66 |
| 0007 Fuse | 36,864 | 6,280,601 | 29.02 |
| Ribbon64 | **28,672** | **4,737,471** | **24.05** |
| Fresh BFI5 | 900,000 | 171,430,877 | 883.14 |

Ribbon was **36.73×** faster than fresh BFI5 and lowered decoded rows by
22.22% versus 0007. It missed the targets of 20,000 decoded rows,
20 ms and more than 40× BFI5 speedup. The original first-trial work
counters and historical timing for old FIDX are included as references.

| File | 0007 candidate rows | Ribbon candidate rows | 0007 decoded rows | Ribbon decoded rows | Ribbon data pages |
| --- | ---: | ---: | ---: | ---: | ---: |
| `01` | 10,000 | 4,839 | 12,288 | 8,192 | 2 |
| `02` | 10,000 | 4,839 | 12,288 | 12,288 | 2 |
| `03` | 10,000 | 4,839 | 12,288 | 8,192 | 2 |

The oracle-derived candidate counts and zero fallback groups matched every
warm trial in each layout. File `02` read the same bytes and decoded the
same rows as 0007 despite the narrower mask. V3 and Ribbon both recheck
whole selected pages, whose row counts can vary.

## Cold misses and batch

Ribbon reads a contiguous 240-byte primary window; the secondary
window is 1,024 bytes. Either window can cross a 4 KiB page boundary.
The cold protocol advises eviction and measures fresh open, index
lookup and any exact Parquet recheck. It does not measure the number
of page faults, confirm cache state at each lookup, or isolate the
probe. A miss can still retain candidates and require rechecking.
The three absent representatives per column do not establish an
empirical false-positive rate.

| Isolated cold miss | 0007 Fuse (ms) | Ribbon64 (ms) | Fresh BFI5 (ms) | 0008 target |
| --- | ---: | ---: | ---: | --- |
| `url_uri` | 41.66 | **43.63** | 25.72 | Missed: ≤30 ms |
| `device_id` | 37.41 | **38.87** | 17.89 | Missed: ≤26 ms |
| `log_id` | 39.73 | **40.92** | 82.55 | No threshold |

Ribbon and Fuse both read zero logical Parquet data bytes for these
three misses. BFI5 also read zero for URI and device misses, but
retained chunks covering 900,000 positions and 3,731,371 logical bytes
for `log_id`. All still returned zero exact rows. The expected 25–40%
cold miss improvement did not appear under this protocol.

| 12-case batch | 0007 Fuse (s) | Ribbon64 (s) | Fresh BFI5 (s) | Fresh scan (s) | 0007 speedup | Ribbon speedup |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | 4.38823 | **4.41567** | 9.47667 | 16.03155 | 2.15× | **2.15×** |
| Warm | 3.23494 | **3.31806** | 8.36869 | 14.41328 | 2.59× | **2.52×** |

Speedups divide BFI5's median by FIDX's median from the same campaign.
Individual Ribbon paired ratios ranged from 2.10–2.17× cold and
2.44–2.61× warm. Both median latency and speedup targets missed.
The batch read 483.22 MB versus 479.64 MB in 0007, even as it decoded
4,096 fewer positions. The sparse URI gain did not reduce batch data bytes.

## Verification and reproduction

The matrix has 18 build records and 702 replay records: three files,
three trials, thirteen batch/isolated cases, three arms and two cache
modes. Each native path compares exact ordered `(row group, row)`
positions against the original oracle. The runner compares every
`result_digest` with the original manifest and fresh full scan.
It retains all nine FIDX artifacts and runs `fidx_verify_file` on
each; replay uses the final pair per file, as in 0007.

**702/702 exact ordered row lists and digests matched**, and **9/9** FIDX
sidecars passed `fidx_verify_file`. Independent readback matched all 18
sidecar lengths and hashes, reconciled column/section totals, and checked
the page map against the captured Parquet ordinals. A clean rebuild
reproduced the measured Ribbon archive and executable byte for byte.

The [archive](evidence.tar.gz) contains the build and test logs, trial
journal, readbacks, and reproduction scripts. See [results](results.json)
for paired ratios, work counters and target checks, and
[source provenance](source-provenance.json) for revision, runtime and
data identities. [Reproduction](reproduce.md) covers re-execution and
public re-aggregation.
