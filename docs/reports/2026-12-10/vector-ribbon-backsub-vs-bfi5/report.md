---
doc_id: fidx-vector-ribbon-backsub-real-corpus-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - vector-ribbon-backsub
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Vector Ribbon back substitution versus fresh BFI5 v2

The writer uses AVX-512 vector popcount where available to solve eight
independent Ribbon planes at a time. The scalar writer remains available
on other CPUs. The two implementations write the same v1 bytes.
The reader and its API are unchanged. Both previously failing integer
promotions are now explicit; strict GCC 8 passes without warning suppressions.

The median build was **22.434 s**, versus
**22.929 s** in [0025](../seed-invariant-starts-vs-bfi5/report.md)
and **20.756 s** for fresh BFI5 v2.
FIDX used **52,495,012 B** (1.415664× BFI5).
All 702 exact ordered-row and digest checks, all nine file checks,
four strict DST seeds, five CTests and Explorer parser verification passed.

The run used the same three Parquet sources (14,051,789 rows, 49 row
groups), exact workload, adapter, pinned providers and native BFI5 v2
as 0025. Every arm was pinned to CPU 8. Each source has three paired
trials, with arm order alternating on trial two. Cold runs use the
stock eviction advice; warm runs reopen in the same process.
File verification occurs outside the build timer.

| Cache | Median scenario wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Batch speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 34/36 | 6.962680 | 19.768730 | 2.8392× |
| warm | 12/12 | 36/36 | 1.775118 | 8.007110 | 4.5107× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 134.989 | 267.198 | 50.274 | 164.072 | 3/3 / 3/3 |
| Q1 | 123.518 | 299.309 | 76.859 | 248.783 | 3/3 / 3/3 |
| Q2 | 2.805 | 4.279 | 0.387 | 0.401 | 3/3 / 3/3 |
| Q3 | 141.279 | 2180.108 | 11.421 | 828.827 | 3/3 / 3/3 |
| Q4 | 4046.940 | 16313.260 | 799.180 | 6389.519 | 3/3 / 3/3 |
| Q5 | 72.469 | 79.565 | 0.420 | 4.828 | 3/3 / 3/3 |
| Q6 | 47.720 | 255.520 | 3.354 | 66.207 | 3/3 / 3/3 |
| Q7 | 587.212 | 911.889 | 420.576 | 697.833 | 3/3 / 3/3 |
| Q8 | 44.872 | 132.368 | 1.311 | 50.844 | 3/3 / 3/3 |
| Q9 | 52.345 | 99.665 | 9.100 | 31.804 | 3/3 / 3/3 |
| Q10 | 521.454 | 734.245 | 365.612 | 549.287 | 3/3 / 3/3 |
| Q11 | 18.917 | 18.857 | 0.391 | 3.275 | 1/3 / 3/3 |

| Check | Result |
| --- | --- |
| `build_faster_than_0025` | Pass |
| `build_faster_than_bfi` | Miss |
| `wire_bytes_equal_to_0025` | Pass |
| `storage_at_most_52_4_MB` | Miss |
| `storage_at_most_1_415x` | Miss |
| `storage_no_regression` | Pass |
| `no_lost_scenario_median_wins` | Pass |
| `no_lost_scenario_pair_wins` | Pass |
| `batch_floors` | Pass |
| `batch_no_regression` | Pass |
| `warm_q2_below_0_389_ms` | Pass |

| FIDX build phase | 0025 median (s) | Candidate median (s) |
| --- | ---: | ---: |
| `decode_materialize_s` | 14.004330 | 13.954030 |
| `encode_s` | 2.577297 | 2.565226 |
| `remaining_s` | 6.307257 | 5.914954 |
| `elapsed_s` | 22.929300 | 22.434210 |

The source 02 build screen ran separately with `perf stat`. The
candidate cut median cycles from 23.180 to 22.772 billion and retired
instructions from 55.765 to 53.117 billion. It completed all three
builds faster, with unchanged file hashes. The full campaign's
`strace` samples and separate `perf stat` and `perf record` passes
are included in the evidence; instrumentation is outside the scored
trial medians.

[Results](results.json) retain individual paired trials and the
storage accounting. [Source provenance](source-provenance.json)
binds the verified artifacts. [Evidence](evidence.tar.gz) contains
the journals, test receipts, trace, profiles and scoring scripts.
Use the [0025 reproduction instructions](../seed-invariant-starts-vs-bfi5/reproduce.md)
with this revision's native library and the same stock adapter.
