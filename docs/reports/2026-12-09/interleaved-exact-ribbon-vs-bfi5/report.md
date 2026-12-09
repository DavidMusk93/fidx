---
doc_id: fidx-interleaved-exact-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - interleaved-exact-ribbon-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Exact-page interleaved Ribbon FIDX versus Tide BFI5 v2

0012 restored a one-page URI sparse hit on each file: **12,288 decoded
rows** total and **15.779 ms** warm, **53.43×** faster than fresh BFI5.
Batch replay met both targets at **2.754× cold** and **3.131× warm**.
Storage and build improved over 0010 but missed their targets. Cold
domain and log misses met target; URI and device misses still needed
an exact recheck on one file each.

## Matched run

[Feedback 0012](../../../../feedback/0012-exact-pages-interleaved-ribbon-l1-dedup.md)
supersedes 0011 and repeats [0010](../entropy-ribbon-vs-bfi5/report.md)
at `d71ab3bf6763f1eb18bd7c3f67d8ad6fcbd6f6b8`. Both indexes cover only
`log_id`, `device_id`, `domain`, and `url_uri`, with FIDX using full-value
`h(r)`. The same Parquet, workload, and oracle hashes bind the three
TLB captures (**14,051,789 rows, 49 groups**) and all 36 representatives.
BFI5 uses forced four-column coverage with its native adaptive payloads.
The production file budget and auto-disable policy are outside this run.

The stock Parquet replay build and all five CTest cases passed with
the pinned Tide Arrow/Parquet 8 SDK. The timed adapter preserves the
materializing ingestion path and incorporates the exact page-end writer
API, exact range emitter, lazy page map, and current equality refinement.
The runner is unchanged except for acknowledging `BUCKETS` in the file
directory. The BFI5 executable, full scan, and native runtime are unchanged.

Three paired builds and three cold/warm replay trials run per file, with
alternating order and serial execution on CPU 8 of a shared Xeon Platinum
8457C host. Cold means eviction-advised; warm reopens in the same process.
Each metric is the median of three source-summed trial values. The 0010
times are from a separate session, and fresh BFI5 is the paired control.
Complete generation includes Parquet decode, value materialization,
construction, publication, and cleanup. FIDX times file sync, rename and
directory sync; BFI5 closes without equivalent syncs. CRC verification,
file hashing, and readback are outside the generation timer.

## Storage and interleaving

The reader derives `RIBBON1` widths from 8- or 9-bit fingerprints plus
`blk_bits`, and the accounting includes guard bands. An exact group
records its bucket ends in `BUCKETS` as little-endian 32-bit row offsets.
The audit matches them against `PAGE_MAP`. When a group has more pages
than buckets, some buckets span multiple whole pages. This avoids partial
page boundaries without promising one page for every sparse hit.

An interleaved run is a maximal sequence of at least two flagged groups
in the same file and column with the same primary block count, seed, and
width. A run of `K` groups uses a probe window of two stripes of `K`
blocks each. Advice aligns its range to 4 KiB; a stripe smaller than a
page can still cross a page boundary. Run counts are read from the file
layout and do not measure the number of faults, accepted advice calls,
or device reads. The dedup fast path can use its bounded hash table or
fall back to sorting; this experiment measures complete generation,
not dedup-only time or cache residency.

| Source | 0010 files (B) | 0012 files (B) | 0012 `BUCKETS` (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: | ---: |
| `01` | 18,262,396 | 17,730,068 | 4,920 | 12,007,936 |
| `02` | 18,890,396 | 18,341,580 | 5,248 | 12,520,608 |
| `03` | 18,696,980 | 18,200,524 | 5,304 | 12,552,992 |
| **Total** | **55,849,772** | **54,272,172** | **15,472** | **37,081,536** |

The total fell by 1.58 MB (2.82%) versus 0010, but exceeded 53.5 MB and
the 1.44× BFI5 limit. All sizes use decimal MB. Median complete build
took **24.906 s**, versus **25.737 s** in 0010 and **23.846 s** for
fresh BFI5. It missed the 24.5 s goal.

| Section | 0010 total (B) | 0012 total (B) |
| --- | ---: | ---: |
| `ROWS` | 196 | 196 |
| `COLUMNS` | 3,556 | 3,556 |
| `RIBBON1` | 53,905,016 | 52,422,912 |
| `RIBBON2` | 1,837,760 | 1,726,720 |
| `BUCKETS` | Absent | 15,472 |
| `PAGE_MAP` | 102,680 | 102,680 |
| Header, directory and CRC | 564 | 636 |
| **Complete total** | **55,849,772** | **54,272,172** |

The new files are **1.464×** BFI5. `BUCKETS` accounts for about 0.029%
of the total. It contains exact offsets for **142** column-group
layouts: 47 device, 47 log, and 48 URI. The 49 domain layouts are
membership-only and need no bucket table.

| Column | `BUCKETS` (B) | Run lengths `01` | Run lengths `02` | Run lengths `03` | Runs | Groups in runs |
| --- | ---: | --- | --- | --- | ---: | ---: |
| `domain` | 0 | 2, 2 | None | 2 | 3 | 6 |
| `device_id` | 1,128 | 2, 2 | 2, 2 | 2, 3 | 6 | 13 |
| `log_id` | 2,632 | 2, 10 | 2, 5, 3, 3 | 9 | 7 | 34 |
| `url_uri` | 11,712 | 2, 2, 2 | 2 | 2, 2, 2 | 7 | 14 |
| **Total** | **15,472** | **9 runs** | **7 runs** | **7 runs** | **23** | **67** |

These counts use one sidecar per file because builds were byte-identical
across the three trials. The largest run has ten groups; its two-stripe
window is 1,920 bytes before advice alignment.

## URI sparse hit and domain

Logical Parquet bytes include requested dictionaries and compressed data
pages or chunks, and exclude sidecar and footer reads. `decoded_rows`
counts positions decoded prior to exact refinement. With equality-only
predicates, 0012 does not run the dictionary-rejection pass. It still
reads dictionaries needed for decoding.

| URI sparse hit | 0010 FIDX | 0012 FIDX | Fresh BFI5 |
| --- | ---: | ---: | ---: |
| Decoded rows | 28,672 | **12,288** | 900,000 |
| Logical Parquet bytes | 4,737,471 | **2,996,364** | 171,430,877 |
| Cold time | 52.051 ms | **40.594 ms** | 971.537 ms |
| Warm time | 21.660 ms | **15.779 ms** | 843.100 ms |

All three representatives returned one exact match per file. The
measured 0012 path decoded one 4,096-row page in each of the nine
warm file/trial observations; 0010 decoded two pages per file. The
warm hit met its 18 ms, decoded-row, and
greater-than-48× targets.

| Domain representative | 0010 ms | 0012 ms | Fresh BFI5 ms | Logical Parquet bytes, all three arms |
| --- | ---: | ---: | ---: | ---: |
| Warm `sample_hit` | 178.767 | **168.629** | 155.230 | 6,816,004 |
| Warm `sample_hot` | 255.579 | **245.773** | 262.988 | 9,994,795 |
| Cold `miss` | 13.710 | **6.464** | 8.893 | 0 |

The two warm cases improved over 0010 but missed their 165 ms and
240 ms caps. The hit was 8.6% slower than fresh BFI5, while the
frequent value was 6.5% faster. The cold domain miss met 9 ms.

## Cold misses and batch

The index can reject a miss before copying the Parquet page map.
`map_bytes=0` in replay establishes that the adapter did not copy the
map, not that no kernel page could contain map bytes. A probabilistic
candidate can still cause the map to load and require a recheck.
`kernel_bytes` is Linux process-accounted `read_bytes`, not file-specific
device traffic or an OS page-fault count.

| Cold miss | 0010 ms | 0012 ms | BFI5 ms | 0010 kernel B | 0012 kernel B | BFI5 kernel B | 0012 files skipping map, each trial |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `domain` | 13.710 | **6.464** | 8.893 | 282,624 | 159,744 | 1,179,648 | 3/3 |
| `url_uri` | 13.987 | **12.339** | 25.027 | 389,120 | 569,344 | 15,261,696 | 2/3 |
| `log_id` | 14.446 | **5.518** | 83.798 | 393,216 | 155,648 | 23,834,624 | 3/3 |
| `device_id` | 14.279 | **23.450** | 17.703 | 380,928 | 1,736,704 | 7,528,448 | 2/3 |

0010 copied the map on every file. In 0012, the URI miss copied it on
file `02` and decoded 4,096 rows (290,164 logical Parquet bytes). The
device miss copied it on file `01` and decoded 300,000 rows (1,464,033
bytes). Both returned zero exact matches. The URI miss still beat BFI5
but missed 10 ms; the device miss missed the cap and was slower than
BFI5. The log miss met 10 ms without reading Parquet pages.

| 12-case batch | 0010 FIDX (s) | 0012 FIDX (s) | Fresh BFI5 (s) | 0010 speedup against its BFI5 | 0012 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 4.208818 | **3.416022** | 9.408910 | 2.239× | **2.754×** |
| Warm | 3.339900 | **2.618017** | 8.196590 | 2.537× | **3.131×** |

Both batch time and speedup goals passed. These ratios divide each
campaign's BFI5 median by its FIDX median. The cold paired ratios were
2.701–2.764× and warm 2.986–3.138×. FIDX batch requests fell from
484,146,115 to 358,348,045 logical Parquet bytes. The isolated frequent
URI case fell from 348,489,765 to 222,404,191 bytes, close to the batch
savings. The batch unions pages and comparisons across sessions do not
isolate the latency contribution of any one change.

## Exactness and evidence

Every native replay compares exact ordered `(row group, row)` positions
against the original-byte oracle. The runner checks each `result_digest`
against the manifest and the matching full scan. Each of nine retained
FIDX builds must pass `fidx_verify_file`. The last fresh pair per file
feeds replay as in the earlier studies.

All **702/702** replay records matched ordered rows and digests, and
all **9/9** FIDX artifacts passed native verification. Independent
readback verified the lengths and hashes of all 18 artifacts and
reconciled every stored bucket end. All nine BFI5 files match their
0010 hashes. A clean rebuild reproduced the measured FIDX library and
executable byte for byte.

The parity result covers this benchmark's single-term equality path,
which pairs `fidx_probe_groups()` with `fidx_emit_group_ranges()`.
At the measured revision, `fidx_lookup_blocks()` and `fidx_probe_groups()`
return bucket bits for exact-page groups. Passing those bits directly to
the older `fidx_emit_ranges()` interprets them as uniform row blocks and
can omit matching rows. The 702-record result does not validate that
caller combination or Explorer's uniform-range trace.

The [evidence archive](evidence.tar.gz) contains the raw trial journal,
build logs, test receipt, layout audit and reproduction scripts.
[Results](results.json) retain the paired trials, cohort counts,
per-source lazy map observations and scorecard. See
[source provenance](source-provenance.json) for corpus and executable
identities, and [reproduction](reproduce.md) for the commands.
