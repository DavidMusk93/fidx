---
doc_id: fidx-dual-fuse-bfi5-real-corpus-2026-12-08
kind: study
status: archived
authority: evidence
applies_to:
  - dual-fuse-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Dual Fuse FIDX versus Tide BFI5 v2 on matched TLB data

Dual Fuse reduced complete FIDX storage from **324.34 MB to 73.94 MB**.
It used **1.99×** BFI5's **37.08 MB** and sped up the batch by **1.53× cold**
and **1.70× warm** versus fresh BFI5. The new ranges increased Parquet recheck
work versus old FIDX, and the batch ran slower than the historical FIDX
reference. All arms returned the same exact rows.

## Corpus and comparability

This is the rerun of [feedback 0005](../../../../feedback/0005-dual-fuse-vs-bfi5-real-corpus.md)
on FIDX `5cd0aaa2b0c053d90ba6f84a46c217b7c51f2a58`. Both indexes cover
`log_id`, `device_id`, `domain` and `url_uri`; every FIDX pipeline is `h(r)`.
The three sparse Parquet captures contain **14,051,789 rows in 49 row groups**.
Their indexed chunks total **2,765,414,661 compressed bytes**, excluding sparse
holes and the two other projected columns. Complete Parquet hashes match the
[historical capture evidence](../id-entropy-fairness/entropy.json). The exact
workload and oracle hashes match the [earlier four-column campaign](../bfi5-four-column/report.md).
The three files contribute the same 36 file-local representatives:
an observed value, a first-group frequent value and a verified absent value
for each indexed column in each file.

The rerun uses the same native BFI5 v2 executable, writer and reader from
FringeDB `40547f42b157158fbe78597a7c032623e292e0e5`, and the same pinned
Tide Arrow/Parquet 8 and OpenSSL 1.1 runtime closure. Auto-disable and the
production 1% file budget are outside this forced four-column comparison.
The stock CMake `fidx-parquet-replay` and CTest build against that SDK.
The measured FIDX arm links the same static library, preserves the earlier
materializing generation path, and uses the current replay functions for
block lookup and range refinement. The unchanged historical binary supplies
both the BFI arm and full scan. See [reproduction](reproduce.md) and
[source provenance](source-provenance.json) for exact bindings.

Builds alternate FIDX/BFI order; replay alternates scan/FIDX/BFI and
BFI/FIDX/scan, with FIDX always in the middle. Each child emits a cold sample
after eviction advice, then reopens the files for its warm sample. Advice
does not establish physical-disk coldness. Trials ran serially on CPU 8 of
a shared Xeon Platinum 8457C host. The historical run used a CF container;
fresh inputs were hashed before generation, cache state is unnormalized,
and each build here has a separate retained output path. The fresh arms are
paired observations; the historical times are reference points for the
before/after table.

Generation time includes Parquet open, decoding and nullable materialization,
index construction, file output and builder cleanup. FIDX times file sync,
rename and parent directory sync, whereas the pinned BFI writer closes its
file without those durability steps. Verification, reopening and artifact
hashing after generation are outside the timer. The raw `encode_s` counters
have arm-specific boundaries: the FIDX counter ends before `fidx_col_writer_end`
constructs the Fuse payload, and BFI's counter ends before file finalization.
Use complete elapsed times for generation comparisons.

## Complete sidecar storage

| Source | Old FIDX (B) | Dual Fuse FIDX (B) | Tide BFI5 v2 (B) |
| --- | ---: | ---: | ---: |
| `01` | 109,840,713 | 24,068,756 | 12,007,936 |
| `02` | 105,802,382 | 24,976,108 | 12,520,608 |
| `03` | 108,694,741 | 24,897,180 | 12,552,992 |
| **Total** | **324,337,836** | **73,942,044** | **37,081,536** |

Dual Fuse is **4.39× smaller** than old FIDX (77.20% fewer bytes) and
**1.99× BFI5's size**. That is 2.67% of compressed indexed chunks, down from
11.73% and above BFI5's 1.34%. All nine freshly built BFI5 files are
byte-identical to their corresponding historical outputs. Dual Fuse missed
the 65 MB and 1.8× storage goals.

| Dual Fuse section (B) | `01` | `02` | `03` | Total |
| --- | ---: | ---: | ---: | ---: |
| `ROWS` | 60 | 68 | 68 | 196 |
| `COLUMNS` | 1,580 | 1,772 | 1,772 | 5,124 |
| `FUSE1` | 23,459,328 | 24,362,816 | 24,262,912 | 72,085,056 |
| `FUSE2` | 574,464 | 576,648 | 597,312 | 1,748,424 |
| `PAGE_MAP` | 33,136 | 34,616 | 34,928 | 102,680 |
| Header, directory and CRC | 188 | 188 | 188 | 564 |
| **Complete file** | **24,068,756** | **24,976,108** | **24,897,180** | **73,942,044** |

`FUSE1` accounts for **97.49%** of complete Dual Fuse bytes; `FUSE2` is
**2.36%**, and `PAGE_MAP` **0.14%**. Changing either of the smaller sections
cannot close the remaining storage gap to BFI5. One reason the nominal
bits-per-key calculation cannot predict complete bytes is that each
per-group table allocates rounded segments, includes two extra segments,
and can grow after failed peel attempts. The file sizes above come from
`stat` and native section entries, with an independent directory read and
footer/checksum overhead reconciliation.

| Column, summed across files | `FUSE1` (B) | `FUSE2` (B) |
| --- | ---: | ---: |
| `log_id` | 32,785,408 | 115,448 |
| `url_uri` | 23,354,368 | 494,416 |
| `device_id` | 15,689,728 | 992,640 |
| `domain` | 255,552 | 145,920 |

The two largest primary tables, `log_id` and `url_uri`, account for nearly 78%
of `FUSE1`. The column accounting is derived directly from each group
descriptor's segment length and count and reconciles with the section sizes.

## Generation

| Paired trial, sum across three files | Dual Fuse FIDX | Fresh BFI5 v2 | BFI5 / Dual Fuse |
| --- | ---: | ---: | ---: |
| 1 | 26.84069 s | 23.73835 s | 0.8844 |
| 2 | 26.19720 s | 23.84337 s | 0.9101 |
| 3 | 25.72181 s | 23.45552 s | 0.9119 |
| Median of each arm | **26.19720 s** | **23.73835 s** | **0.9061** |

BFI5 was faster in all three paired builds. Dual Fuse missed the 25 s goal;
its historical FIDX reference was 24.54043 s. These are end-to-end generation
times under the write and cache boundaries above. They do not isolate the
incremental build cost of the format change.

## Filtering

Each time is the median of three trial sums across the three files.
Batch and isolated cases are timed separately. BFI5 / Dual Fuse is a ratio
of those medians; the per-trial paired ratios are retained.

| 12-case batch | Old FIDX | Historical BFI5 | Dual Fuse FIDX | Fresh BFI5 | Fresh full scan | Fresh BFI5 / Dual Fuse |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | 4.13233 s | 9.43523 s | 6.09835 s | 9.33844 s | 16.21449 s | 1.53× |
| Warm | 2.98605 s | 8.39382 s | 5.06782 s | 8.62840 s | 14.77938 s | 1.70× |

The fresh paired ratios ranged from 1.52× to 1.55× cold and 1.67× to 1.71×
warm, below the requested 2×/2.5× targets. The 4.5 s cold and 3.2 s warm
absolute targets also missed.

| File-local representative | Matches across files | Cold scan (s) | Cold Dual Fuse (s) | Cold BFI5 (s) | Warm scan (s) | Warm Dual Fuse (s) | Warm BFI5 (s) | Warm BFI5 / Dual Fuse |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `domain` observed | 54 | 0.37061 | 0.23403 | 0.20271 | 0.32192 | 0.17507 | 0.16066 | 0.92× |
| `domain` frequent | 696,698 | 0.37749 | 0.36179 | 0.30747 | 0.33040 | 0.25715 | 0.24027 | 0.93× |
| `domain` miss | 0 | 0.38574 | 0.01143 | 0.00907 | 0.30926 | 0.00067 | 0.00054 | 0.80× |
| `url_uri` observed | 3 | 14.17518 | 0.08060 | 0.96873 | 13.14362 | 0.02346 | 0.85156 | 36.30× |
| `url_uri` frequent | 50,392 | 14.30126 | 4.48757 | 7.52852 | 12.85599 | 3.43455 | 6.63450 | 1.93× |
| `url_uri` miss | 0 | 14.49092 | 0.04211 | 0.02524 | 12.61017 | 0.00129 | 0.00564 | 4.36× |
| `log_id` observed | 3 | 0.75096 | 0.05356 | 0.10729 | 0.64695 | 0.00747 | 0.07091 | 9.50× |
| `log_id` frequent | 43,115 | 0.77483 | 0.84312 | 0.80558 | 0.68483 | 0.66298 | 0.66118 | 1.00× |
| `log_id` miss | 0 | 0.78307 | 0.04281 | 0.08493 | 0.66437 | 0.00266 | 0.04906 | 18.45× |
| `device_id` observed | 3 | 0.59839 | 0.06761 | 0.06240 | 0.49345 | 0.01456 | 0.03362 | 2.31× |
| `device_id` frequent | 6,945,034 | 0.73369 | 0.76330 | 0.71667 | 0.59737 | 0.56667 | 0.56275 | 0.99× |
| `device_id` miss | 0 | 0.59646 | 0.04067 | 0.01832 | 0.46584 | 0.00108 | 0.00390 | 3.59× |

The sparse warm URI and log hit cases met both their absolute and
relative goals. The log miss missed both its 1.5 ms and 30× goals.
The sampled domain cases favor BFI5; warm frequent ID cases are close.
These 36 file-local representatives do not establish query-latency
percentiles or behavior across other workloads.

## Why batch replay does more work

Old FIDX returned candidate row positions. Dual Fuse returns fine blocks for
single-block keys, coarse super-blocks for multi-block keys, and falls back to
the full group for hot keys that span more than eight super-blocks. A 300,000-row
group has about 4,839 rows per fine block. BFI5 returns whole row groups. All
three designs still need to compare original bytes.

| Warm case, trial 1 summed across files | Old FIDX decoded rows | Dual Fuse decoded rows | Old FIDX Parquet bytes | Dual Fuse Parquet bytes |
| --- | ---: | ---: | ---: | ---: |
| 12-case batch | 42,983,603 | 45,203,744 | 415,547,785 | 821,234,830 |
| `url_uri` sparse hit | 12,288 | 28,672 | 2,996,364 | 4,737,471 |
| `url_uri` frequent hit | 1,726,400 | 3,954,368 | 279,062,897 | 686,613,858 |
| `log_id` sparse hit | 86,016 | 114,688 | 384,488 | 504,051 |
| `log_id` miss | 0 | 28,672 | 0 | 110,952 |
| `device_id` sparse hit | 376,832 | 376,832 | 1,698,442 | 1,698,442 |

The URI frequent case explains most of the extra batch data traffic: it reads
roughly 408 MB more in isolation, and the full batch reads roughly 406 MB more.
These comparisons use logical compressed Parquet data bytes, excluding footer
and sidecar reads. Batching unions pages, so individual cases cannot be added
to recover batch work. `candidates` counts query-weighted rows offered by each
plan, while `decoded_rows` counts actual positions decoded from unioned pages
or retained chunks. Neither counter is a device read count.

The log miss still returns zero exact rows; its additional decode comes from
a nonempty candidate range. The 10-bit fingerprint's nominal uniform-match
probability is `2^-10`; this panel has only 12 absent representatives and does
not establish an empirical false-positive rate or a false-positive ratio
against BFI5.

## Exactness and evidence

The matrix contains 18 build records and 702 filtering records
(`3 files × 3 trials × 13 batch/isolated cases × 3 arms × 2 cache modes`).
Every arm checks exact ordered `(row group, row)` positions against the
independently prepared original-byte oracle before emitting a digest. The
driver binds that digest to the original query ordinal, checks each cold/warm
identity, and compares the arms with the fresh full scan. **702/702 filtering
records matched exactly**, with zero missing or extra rows and zero digest
mismatches. All nine `.fidx` artifacts passed `fidx_verify_file` after build.
The final build pair per file is replayed, as in the earlier study. The three
builds per format and file are byte-identical, and post-run readback verified
the hashes and lengths of all 18 artifacts. A clean rebuild produced the
same FIDX static archive and measured replay executable byte for byte.

The [evidence archive](evidence.tar.gz) includes the native build/test logs,
raw per-trial measurements, verification receipts, and source-bound
reproduction scripts. The [machine-readable results](results.json) keep all
cold/warm paired totals, digest identities and available counters. Workload
literals, Parquet files, binary sidecars and the native SDK are excluded.
