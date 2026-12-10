---
doc_id: fidx-12k-open-196-seed1-bfi5-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - 12k-open-196-seed1-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX 12 KiB open and seed convergence versus Tide BFI5 v2

0024 won **11/12 cold** and **12/12 warm** scenarios versus fresh
BFI5 v2. It used seed 1 in **195/196** groups and built in
**22.616 s**. It passed **702/702** exact ordered-row
and digest checks, **9/9** file checks and **5/5** CTests.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Exact replay | 702/702 | 702/702 | Pass |
| File checks and CTests | 9/9 and 5/5 | 9/9 and 5/5 | Pass |
| Initial read | 12,288 B | 12,288 B per traced replay | Pass |
| BUCKETS after COLUMNS | All end by 12,288 B | 6,468 / 6,944 / 7,004 B (01 / 02 / 03) | Pass |
| Separate BUCKETS reads on Q3, Q6 and Q9 | 0 | 0 | Pass |
| Seed 1 | 196/196 | 195/196 | Miss |
| Q2 sidecar preads | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Q6 sidecar preads | 3 / 4 / 3 | 4 / 4 / 3 | Miss |
| Q8 sidecar preads | 2 / 3 / 2 | 3 / 3 / 2 | Miss |
| Q9 sidecar preads | 3 / 3 / 3 | 3 / 3 / 3 | Pass |
| Q11 sidecar preads | 2 / 2 / 2 | 2 / 2 / 2 | Pass |
| Storage | At most 52.85 MB | 52,846,228 B | Pass |
| Storage ratio | At most 1.43× | 1.42514× | Pass |
| Complete build | Below 23.0 s | 22.615690 s | Pass |
| Cold sweep | 12/12 | 11/12 | Miss |
| Warm sweep | 12/12 | 12/12 | Pass |
| Warm paired wins | 36/36 | 35/36 | Miss |
| Warm Q2 median | Below 0.389 ms | 0.386539 ms | Pass |
| Warm batch speedup | At least 4.50× | 4.525× | Pass |

## Match and method

[Feedback 0024](../../../../feedback/0024-12k-open-196-seed1.md)
measures `93e73e710c8e8f7fd87adee9f9e5f51ff142bc63` on the same physical Xeon
Platinum 8336C machine as [0023](../prefix-buckets-16k-vs-bfi5/report.md).
The one-minute load ranged from 1.25 to 3.15 over 37
samples on 128 logical CPUs. The corpus has 14,051,789
rows and 49 row groups across three files.

The C API, stock Parquet adapter and Explorer match 0023. The adapter
links the rebuilt FIDX library; all nine freshly generated BFI5 v2
sidecars match the previous control's hashes and structures. The run
receipt confirms CPU 8. The journal confirms alternating arm order
on each source: FIDX first in trials 1 and 3, BFI5 first in trial 2.
Both arms and the full scan verify ordered rows and digests against
the same oracle. Cold means eviction-advised, and warm reopens within
the same process. A scenario win compares medians of three trials,
each summed across the files. A paired win compares individual trials.

## Layout and build

The v1 wire order is retained. The byte audit checks `BUCKETS`
immediately after `COLUMNS`, exact bucket ends against `PAGE_MAP`,
and the three RIBBON1 regions with their guard blocks: tiny groups
from striped columns, small columns, and the full groups in 256
stripes.

| Source | BUCKETS start (B) | BUCKETS end (B) | 0023 FIDX storage (B) | 0024 FIDX storage (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 1,368 | 6,468 | 17,231,992 | 17,265,112 | 12,007,936 |
| 02 | 1,504 | 6,944 | 17,848,196 | 17,881,412 | 12,520,608 |
| 03 | 1,504 | 7,004 | 17,664,184 | 17,699,704 | 12,552,992 |

The audited seed 1 counts are `domain` 49/49, `url_uri` 49/49, `log_id` 48/49, `device_id` 49/49.
Section size changes from 0023: `RIBBON1` +101,856 B.
Complete build moved from 22.593 s to 22.616 s
(paired FIDX totals: 22.705, 22.616, 22.499 s; 3/3 under 23 s).
Fresh BFI5 took 20.799 s.
FIDX times include file and directory syncs; BFI5 closes without
equivalent syncs. File verification runs outside the build timer.

The new unsliced 32-bit-offset ingest path calls `fx_xxh3` directly;
the sliced path still calls `fx_hash`. The replay's encode phase
includes other work, so the build data does not isolate hashing time.

| FIDX build phase | 0023 median (s) | 0024 median (s) |
| --- | ---: | ---: |
| decode_materialize_s | 14.018040 | 13.983190 |
| encode_s | 2.591389 | 2.568470 |
| remaining_s | 5.993050 | 5.973460 |
| elapsed_s | 22.592560 | 22.615690 |

Source 01 `log_id` group 4 (zero-based) still uses seed 2 with 4,719 RIBBON1 blocks.

## Query and batch results

| Query | Case | 0023 cold (ms) | 0024 cold (ms) | BFI5 cold (ms) | Cold ratio | 0023 warm (ms) | 0024 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 149.386 | 147.731 | 256.172 | 1.734× | 49.734 | 49.607 | 163.999 | 3.306× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 122.470 | 122.254 | 299.629 | 2.451× | 76.286 | 75.950 | 248.660 | 3.274× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.810 | 2.784 | 4.321 | 1.552× | 0.390 | 0.387 | 0.394 | 1.019× | 3/3 / 2/3 |
| Q3 | `url_uri / sample_hit` | 106.264 | 126.810 | 2,157.431 | 17.013× | 11.446 | 11.414 | 829.422 | 72.670× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,090.720 | 4,074.335 | 16,377.790 | 4.020× | 801.536 | 798.207 | 6,389.339 | 8.005× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 64.596 | 72.485 | 106.869 | 1.474× | 0.422 | 0.410 | 4.815 | 11.736× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 86.110 | 75.474 | 239.530 | 3.174× | 3.369 | 3.384 | 65.948 | 19.486× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 604.014 | 612.771 | 905.020 | 1.477× | 415.880 | 415.245 | 697.722 | 1.680× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 60.690 | 57.666 | 133.424 | 2.314× | 0.402 | 0.400 | 50.676 | 126.547× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 71.755 | 62.657 | 89.236 | 1.424× | 9.104 | 9.087 | 31.691 | 3.487× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 570.171 | 561.502 | 734.635 | 1.308× | 361.958 | 363.237 | 550.252 | 1.515× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 14.775 | 21.743 | 18.853 | 0.867× | 0.387 | 0.387 | 3.255 | 8.403× | 1/3 / 3/3 |

Cold losses or ties: Q11. Paired wins: 34/36.
Warm losses or ties: none. Paired wins: 35/36.

Warm Q2 index open (file open plus reader setup) moved from
30.784 to 28.123 µs. These are medians of pooled
per-trial phase sums from the stock replay. Warm Q2 was the only
lost warm pair. FIDX won its median by 7.310 µs and met the absolute
cap, but lost trial 3 by 6.897 µs.

Cold Q11 was the only lost cold median: 21.743 ms versus 18.853 ms.
It won one of three pairs; FIDX's median lookup rose from 12.702 ms
in 0023 to 19.483 ms despite unchanged process `read_bytes`
(225,280 B). The trace confirms the read counts, but it does not
isolate the cause of the lookup delay. Cold Q9 won all three pairs.

| Cache | 0023 FIDX (s) | 0024 FIDX (s) | Fresh BFI5 (s) | 0023 speedup | 0024 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 7.028240 | 7.092440 | 19.443760 | 2.806× | 2.741× |
| Warm | 1.774690 | 1.768067 | 8.000940 | 4.504× | 4.525× |

## Sidecar syscall trace

The separate `strace` pass uses the timed FIDX binary and the verified
sidecars. It filters to the sidecar and excludes eviction. A separate
BUCKETS read is any request after the initial read whose interval
intersects the section. The trace records byte ranges and data calls.

| Case | 0023 cold calls (01 / 02 / 03) | 0024 cold calls | 0024 warm calls | Separate BUCKETS reads, cold / warm |
| --- | ---: | ---: | ---: | ---: |
| **Q2** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |
| **Q3** | 3 / 4 / 3 | 3 / 4 / 3 | 3 / 4 / 3 | 0 / 0 |
| **Q5** | 2 / 3 / 2 | 2 / 3 / 2 | 2 / 3 / 2 | 0 / 0 |
| **Q6** | 4 / 4 / 3 | 4 / 4 / 3 | 4 / 4 / 3 | 0 / 0 |
| **Q8** | 3 / 3 / 2 | 3 / 3 / 2 | 3 / 3 / 2 | 0 / 0 |
| **Q9** | 3 / 3 / 3 | 3 / 3 / 3 | 3 / 3 / 3 | 0 / 0 |
| **Q11** | 2 / 2 / 2 | 2 / 2 / 2 | 2 / 2 / 2 | 0 / 0 |

| Cold case | Source 01 pread lengths (B) | Source 02 lengths (B) | Source 03 lengths (B) |
| --- | ---: | ---: | ---: |
| **Q2** | 12,288 + 22,980 | 12,288 + 33,696 | 12,288 + 29,924 |
| **Q6** | 12,288 + 54,528 + 288 + 33,136 | 12,288 + 6,608 + 28,512 + 34,616 | 12,288 + 29,400 + 34,928 |
| **Q8** | 12,288 + 27,264 + 288 | 12,288 + 6,608 + 28,704 | 12,288 + 58,896 |
| **Q9** | 12,288 + 12,960 + 33,136 | 12,288 + 12,960 + 34,616 | 12,288 + 26,136 + 34,928 |
| **Q11** | 12,288 + 12,960 | 12,288 + 12,768 | 12,288 + 39,744 |

Cold Q6 makes a separate 288 B RIBBON1 read on source 01 for group 4 (seed 2).

Cold Q8 makes a separate 288 B RIBBON1 read on source 01 for group 4 (seed 2).

| Q2 source | Domain bytes reused from open | Domain tail read (B) | Total requested by pread, 0023 → 0024 (B) |
| --- | ---: | ---: | ---: |
| 01 | 5,820 | 22,980 | 35,268 → 35,268 |
| 02 | 0 | 33,696 | 50,080 → 45,984 |
| 03 | 5,284 | 29,924 | 42,212 → 42,212 |

Across all three files, Q2 requested 127,560 B in 0023 and 123,464 B in 0024.

[Results](results.json) contain every paired trial and the per-file
trace. [Source provenance](source-provenance.json) binds the corpus
and executable hashes. The [evidence archive](evidence.tar.gz) and
[reproduction steps](reproduce.md) allow the JSON to be rederived.
