---
doc_id: fidx-seed-invariant-starts-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - seed-invariant-starts-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX seed-invariant Ribbon starts versus Tide BFI5 v2

0025 won **11/12 cold** and **12/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **192/196** groups and built in
**22.929 s**. It passed **702/702** exact ordered-row
and digest checks, **9/9** file checks and **5/5** CTests.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exact replay | 702/702 | 702/702 | Pass |
| File checks and CTests | 9/9 and 5/5 | 9/9 and 5/5 | Pass |
| Strict GCC 8 `make test` | 4/4 DSTs and zero warnings | Two sign-conversion errors at the pinned revision | Miss |
| Explorer parser | Native and JS parity | Passed | Pass |
| Initial read | 12,288 B | 12,288 B per traced replay | Pass |
| BUCKETS after COLUMNS | All end by 12,288 B | 6,468 / 6,944 / 7,004 B (01 / 02 / 03) | Pass |
| Separate BUCKETS reads on Q3, Q6 and Q9 | 0 | 0 | Pass |
| Separate seed > 1 reads of 288 B on Q6 and Q8 | 0 | 0 | Pass |
| Q2 sidecar preads | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Q6 sidecar preads | 3 / 4 / 3 | 3 / 4 / 3 | Pass |
| Q8 sidecar preads | 2 / 3 / 2 | 2 / 4 / 2 | Miss |
| Q9 sidecar preads | 3 / 3 / 3 | 3 / 3 / 3 | Pass |
| Q11 sidecar preads | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Storage | At most 52.40 MB | 52,495,012 B | Miss |
| Storage ratio | At most 1.415× | 1.41566× | Miss |
| Complete build | Below 23.0 s | 22.929300 s | Pass |
| Cold sweep | 12/12 | 11/12 | Miss |
| Warm sweep | 12/12 | 12/12 | Pass |
| Warm paired wins | 36/36 campaign target | 35/36 | Miss |
| Warm Q2 median | Below 0.389 ms | 0.395718 ms | Miss |
| Warm batch speedup | At least 4.50× | 4.505× | Pass |

## Match and method

[Feedback 0025](../../../../feedback/0025-seed-invariant-starts-1042-ov.md)
measures `e56978b51587363ede536c4865642f4691357a60` on the same physical Xeon
Platinum 8336C machine as [0024](../12k-open-196-seed1-vs-bfi5/report.md).
The one-minute load ranged from 2.05 to 6.06 over 37
samples on 128 logical CPUs. The corpus has 14,051,789
rows and 49 row groups across three files.

The C API and stock Parquet adapter match 0024. The Explorer changes
with Ribbon row derivation and passed `test_parser.mjs`. The adapter
links the rebuilt FIDX library; all nine freshly generated BFI5 v2
sidecars match the previous control's hashes and structures. The run
receipt confirms CPU 8. The journal confirms alternating arm order
on each source: FIDX first in trials 1 and 3, BFI5 first in trial 2.
Both arms and the full scan verify ordered rows and digests against
the same oracle. Cold means eviction-advised, and warm reopens within
the same process. A scenario win compares medians of three trials,
each summed across the files. A paired win compares individual trials.

## Layout and build

The v1 section order is retained. Ribbon equation starts now derive
from the unseeded mixed key hash, and the trial seed changes only
the coefficients. Rebuild old sidecars: the shared version field
does not imply that data written with the old hash rule is readable.
The byte audit checks `BUCKETS`
immediately after `COLUMNS`, exact bucket ends against `PAGE_MAP`,
and the three RIBBON1 regions with their guard blocks: tiny groups
from striped columns, small columns, and the full groups in 256
stripes.

| Source | BUCKETS start (B) | BUCKETS end (B) | 0024 FIDX storage (B) | 0025 FIDX storage (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 1,368 | 6,468 | 17,265,112 | 17,141,824 | 12,007,936 |
| 02 | 1,504 | 6,944 | 17,881,412 | 17,775,980 | 12,520,608 |
| 03 | 1,504 | 7,004 | 17,699,704 | 17,577,208 | 12,552,992 |

The audited seed 1 counts are `domain` 49/49, `url_uri` 46/49, `log_id` 48/49, `device_id` 49/49.
Seed counts are diagnostic. The read gate checks the higher-seed
groups directly. Section size changes from 0024: `RIBBON1` -351,216 B.
Complete build moved from 22.616 s to 22.929 s
(paired FIDX totals: 22.995, 22.929, 22.876 s; 3/3 under 23 s).
Fresh BFI5 took 20.834 s.
FIDX times include file and directory syncs; BFI5 closes without
equivalent syncs. File verification runs outside the build timer.

The strict GCC 8 check fails at two existing integer promotions in
`src/build.c` and `src/codec.c`. CMake release tests and Explorer pass.
The scored baseline is the exact upstream revision, with no warning
suppression or source patch.

| FIDX build phase | 0024 median (s) | 0025 median (s) |
| --- | ---: | ---: |
| decode_materialize_s | 13.983190 | 14.004330 |
| encode_s | 2.568470 | 2.577297 |
| remaining_s | 5.973460 | 6.307257 |
| elapsed_s | 22.615690 | 22.929300 |

Separate CPU 8 profiles rebuilt and hash-checked all three sidecars
with `perf stat` and again with `perf record`. Among
63,634 user-space cycle samples,
`fx_ribbon_build16`, `fx_xxh3` and `sort_entries` were the leading
FIDX symbols. Zstd decompression was the largest sampled library
cost. The profiles are diagnostic and do not enter timed medians.

| Leading FIDX symbol | Samples | Share of all sampled cycles |
| --- | ---: | ---: |
| `fx_ribbon_build16` | 7,900 | 12.41% |
| `fx_xxh3` | 6,937 | 10.90% |
| `sort_entries` | 2,489 | 3.91% |
| `fidx_col_writer_end` | 803 | 1.26% |
| `_ZN12_GLOBAL__N_111visitColumnIZNS_12buildSidecarERN5arrow2io12ReadableFileERSt6vectorISt5arrayINS_5ChunkELm4EESaIS8_EERK11bw_workloadRKS6_IbLm4EERKS6_IhLm32EEPKcRNS_7MetricsEEUljSt17basic_string_viewIcSt11char_traitsIcEEE_EEvSt10unique_ptrIN7parquet10PageReaderESt14default_deleteISW_EERKS7_jT_.isra.705` | 593 | 0.93% |

## Query and batch results

| Query | Case | 0024 cold (ms) | 0025 cold (ms) | BFI5 cold (ms) | Cold ratio | 0024 warm (ms) | 0025 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 147.731 | 167.801 | 267.121 | 1.592× | 49.607 | 49.855 | 164.370 | 3.297× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 122.254 | 134.250 | 299.774 | 2.233× | 75.950 | 76.619 | 249.214 | 3.253× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.784 | 2.817 | 4.265 | 1.514× | 0.387 | 0.396 | 0.398 | 1.006× | 3/3 / 2/3 |
| Q3 | `url_uri / sample_hit` | 126.810 | 127.698 | 2,161.255 | 16.925× | 11.414 | 11.434 | 829.729 | 72.566× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,074.335 | 4,103.184 | 16,291.630 | 3.970× | 798.207 | 796.285 | 6,400.397 | 8.038× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 72.485 | 68.976 | 105.249 | 1.526× | 0.410 | 0.408 | 4.829 | 11.848× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 75.474 | 51.907 | 253.116 | 4.876× | 3.384 | 3.372 | 66.279 | 19.658× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 612.771 | 587.258 | 912.692 | 1.554× | 415.245 | 414.775 | 697.689 | 1.682× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 57.666 | 49.392 | 131.757 | 2.668× | 0.400 | 1.322 | 50.792 | 38.420× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 62.657 | 61.511 | 88.893 | 1.445× | 9.087 | 9.130 | 31.744 | 3.477× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 561.502 | 529.673 | 747.988 | 1.412× | 363.237 | 363.712 | 550.268 | 1.513× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 21.743 | 19.288 | 18.872 | 0.978× | 0.387 | 0.394 | 3.300 | 8.381× | 1/3 / 3/3 |

Cold losses or ties: Q11. Paired wins: 34/36.
Warm losses or ties: none. Paired wins: 35/36.

Warm Q2 index open (file open plus reader setup) moved from
28.123 to 29.994 µs. These are medians of pooled
per-trial phase sums from the stock replay.

Cold Q11 was the only lost median, at 19.288 ms versus 18.872 ms
for BFI5. Warm Q2 beat fresh BFI5 (0.395718 versus 0.398273 ms)
but missed the absolute 0.389 ms cap. The batch results below use
the separate 12-case replay, not a sum of single-case medians.

| Cache | 0024 FIDX (s) | 0025 FIDX (s) | Fresh BFI5 (s) | 0024 speedup | 0025 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 7.092440 | 6.987970 | 19.592780 | 2.741× | 2.804× |
| Warm | 1.768067 | 1.777291 | 8.006150 | 4.525× | 4.505× |

## Sidecar syscall trace

The separate `strace` pass uses the timed FIDX binary and the verified
sidecars. It filters to the sidecar and excludes eviction. A separate
BUCKETS read is any request after the initial read whose interval
intersects the section. The trace records byte ranges and data calls.

| Case | 0024 cold calls (01 / 02 / 03) | 0025 cold calls | 0025 warm calls | Separate BUCKETS reads, cold / warm |
| --- | ---: | ---: | ---: | ---: |
| **Q2** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |
| **Q3** | 3 / 4 / 3 | 3 / 4 / 3 | 3 / 4 / 3 | 0 / 0 |
| **Q5** | 2 / 3 / 2 | 2 / 3 / 2 | 2 / 3 / 2 | 0 / 0 |
| **Q6** | 4 / 4 / 3 | 3 / 4 / 3 | 3 / 4 / 3 | 0 / 0 |
| **Q8** | 3 / 3 / 2 | 2 / 4 / 2 | 2 / 4 / 2 | 0 / 0 |
| **Q9** | 3 / 3 / 3 | 3 / 3 / 3 | 3 / 3 / 3 | 0 / 0 |
| **Q11** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |

| Cold case | Source 01 pread lengths (B) | Source 02 lengths (B) | Source 03 lengths (B) |
| --- | ---: | ---: | ---: |
| **Q2** | 12,288 + 22,980 | 12,288 + 33,696 | 12,288 + 29,924 |
| **Q6** | 12,288 + 26,880 + 33,136 | 12,288 + 6,608 + 56,928 + 34,616 | 12,288 + 58,032 + 34,928 |
| **Q8** | 12,288 + 26,976 | 12,288 + 6,608 + 28,032 + 34,616 | 12,288 + 28,920 |
| **Q9** | 12,288 + 12,960 + 33,136 | 12,288 + 26,112 + 34,616 | 12,288 + 38,976 + 34,928 |
| **Q11** | 12,288 + 12,864 | 12,288 + 13,152 | 12,288 + 39,552 |

Q8's fourth read on source 02 is `PAGE_MAP`. Its remaining reads are
open, the Tier 1a column tail, and the main stripe window. It did
not issue a separate read for the higher-seed group. The Q8 total
read count still misses the brief's target.

| Q2 source | Domain bytes reused from open | Domain tail read (B) | Total requested by pread, 0024 → 0025 (B) |
| --- | ---: | ---: | ---: |
| 01 | 5,820 | 22,980 | 35,268 → 35,268 |
| 02 | 0 | 33,696 | 45,984 → 45,984 |
| 03 | 5,284 | 29,924 | 42,212 → 42,212 |

Across all three files, Q2 requested 123,464 B in 0024 and 123,464 B in 0025.

[Results](results.json) contain every paired trial and the per-file
trace. [Source provenance](source-provenance.json) binds the corpus
and executable hashes. The [evidence archive](evidence.tar.gz) and
[reproduction steps](reproduce.md) allow the JSON to be rederived.
