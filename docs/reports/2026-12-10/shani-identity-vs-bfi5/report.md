---
doc_id: fidx-shani-identity-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0031
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0031: SHA-NI Parquet identity versus fresh BFI5 v2

On `90d1de6`, **9/9** fresh FIDX sidecars matched [0029](../lossless-burr-12k-vs-bfi5/report.md) and **9/9** matched [0030](../zero-fallback-lean-open-vs-bfi5/report.md), by byte comparison and SHA-256. FIDX took **61.305 µs** for native footer identity and **0.419908 ms** for Warm Q2 versus fresh BFI5's **0.400829 ms**. FIDX won **69/72** cold and warm query pairs.

Missed targets: Strict GCC 8 make test: four DST seeds, zero warnings; Warm Q2 native footer identity ≤ 25 µs; Warm Q2 total ≤ 0.360 ms; Warm scenario wins 12/12; Warm paired wins 36/36; Perfect sweep 72/72; Warm batch ≥ 4.50×.

[Feedback 0031](../../../../feedback/0031-shani-parquet-identity.md) adds SHA-NI dispatch, direct block hashing, and a stack buffer for footers that fit the 64 KiB tail.

The campaign used 14,051,789 rows in 49 row groups on physical CPU 8. The three fresh build pairs and three replay pairs per source alternated FIDX/BFI5, BFI5/FIDX, FIDX/BFI5. Replay used the third build pair and requested eviction before each cold pass; the warm pass reopened in the same process. Each trial total sums the three sources. A scenario win compares arm medians; a paired win compares the two arms within one trial. The batch is a separate all-query replay and does not count toward the 72 pairs.
The host reported `Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz`, SMT siblings `8,72`, and one-minute system load 2.23–3.64.

## Paired timings

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 12/12 | 36/36 | 6.893520 | 19.778050 | 2.8691× |
| warm | 11/12 | 33/36 | 1.782519 | 7.993720 | 4.4845× |

| Query | FIDX cold (ms) | BFI5 cold (ms) | FIDX warm (ms) | BFI5 warm (ms) | Cold / warm paired wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 164.268 | 269.532 | 50.496 | 164.056 | 3/3 / 3/3 |
| Q1 | 122.586 | 311.594 | 77.004 | 249.047 | 3/3 / 3/3 |
| Q2 | 2.398 | 4.331 | 0.420 | 0.401 | 3/3 / 0/3 |
| Q3 | 124.921 | 2180.242 | 11.576 | 830.077 | 3/3 / 3/3 |
| Q4 | 4021.780 | 16338.620 | 801.941 | 6404.913 | 3/3 / 3/3 |
| Q5 | 54.235 | 75.578 | 0.448 | 4.815 | 3/3 / 3/3 |
| Q6 | 62.415 | 246.812 | 3.524 | 66.222 | 3/3 / 3/3 |
| Q7 | 588.560 | 907.550 | 420.842 | 696.233 | 3/3 / 3/3 |
| Q8 | 41.583 | 150.757 | 0.425 | 51.035 | 3/3 / 3/3 |
| Q9 | 77.281 | 100.019 | 9.246 | 31.819 | 3/3 / 3/3 |
| Q10 | 549.874 | 724.733 | 367.410 | 549.477 | 3/3 / 3/3 |
| Q11 | 16.814 | 18.871 | 0.416 | 3.301 | 3/3 / 3/3 |

Warm pairs FIDX did not win: Q2 trial 1, Q2 trial 2, Q2 trial 3.

Warm Q2 trial totals (ms): FIDX 0.414925, 0.419908, 0.422027; BFI5 0.404528, 0.400829, 0.386395.

## What changed in Warm Q2

| FIDX phase, median of three trial sums | 0030 (µs) | 0031 (µs) |
| --- | ---: | ---: |
| Parquet open | 12.301 | 12.240 |
| Footer read + identity | 70.032 | 92.943 |
| Native footer identity alone | — | 61.305 |
| Metadata decode | 278.840 | 283.543 |
| Sidecar open | 13.938 | 13.764 |
| Column reader open | 11.088 | 10.844 |
| Index lookup | 1.470 | 1.387 |
| Total | 392.615 | 419.908 |

0030's 70 µs came from the replay's Arrow footer read plus OpenSSL digest. That adapter never called `fidx_parquet_identity()`. The 0031 replay calls the native API for builds and indexed queries, then reads the footer via Arrow to retain the same metadata parser. Its native phase times open, stat, reads, and hashing; the combined footer phase includes both readers. The BFI5 and scan arms use the unchanged baseline executable. Independent phase medians need not sum to the total median.
For Warm Q2 the footer requests totalled 3 reads (196,608 B requested) in 0030 and 6 reads (393,216 B requested) in 0031 across the three sources.

A separate Q2 control after the campaign paired the same adapter and sidecars with the original scalar 0030 C library and with the measured 0031 library. It used CPU 8 and the same alternating order. Both returned the same exact oracle rows and digests. It measures the combined effect of 0031's hashing and buffer changes.

| Matched control, warm median (µs) | Scalar 0030 | SHA-NI 0031 |
| --- | ---: | ---: |
| Native footer identity | 202.416 | 63.858 |
| Combined footer work | 224.881 | 98.206 |
| Total Q2 | 537.373 | 417.404 |

In that control, native identity was 3.17× as fast with SHA-NI, a reduction of 138.558 µs. The campaign does not time hashing separately from the native file operations. The duplicate footer read is part of total Q2 but outside the native identity timer.

## Wire identity and validation

FIDX stored **51,524,720 B** versus BFI5's **37,081,536 B** (1.3895×). The median fresh build pair took 22.658 s for FIDX and 20.654 s for BFI5.

| Source | FIDX (B) | BFI5 (B) | FIDX sidecar SHA-256, all three trials |
| --- | ---: | ---: | --- |
| 01 | 16,831,792 | 12,007,936 | `d71de02fa014c0c38da6f601e14dfdb4bb6a0e8a43677db556e64c9a1fba824b` |
| 02 | 17,437,163 | 12,520,608 | `dd34fcf3b02c56d73057d52f3c560ed3044f1a6db7869e1a6c59b7d9221bff22` |
| 03 | 17,255,765 | 12,552,992 | `f5f9dddc802a5ded37224acfe0f74b740b63378aab89ae11b2766393ec14008b` |

An independent SHA-256 oracle matched the 32-byte identity in 9/9 headers and 3/3 direct native API calls. 0/3 real footers needed the secondary footer read. The probe also checked digest padding boundaries and the 64 KiB tail transition using 17 deterministic footer envelopes. A debugger on the physical host hit a `sha256rnds2` instruction in a probe linked with the timed codec object.

Strict GCC 8 `make test` stopped at `src/codec.c:506`: `error: Parameter to builtin not valid: sha`. The timed binary used GCC 12.2 for the exact `90d1de6` `codec.c` and the matching libgcc CPU initializer. The other C objects and C++ adapter used GCC 8.3. The unmodified Makefile passed four DST seeds on GCC 12.2 with zero warnings. Five CTests, including all four DST seeds, passed with the measured mixed-toolchain library. Explorer passed its parser test and 588 native range comparisons on three hash-matched sidecars.

The campaign passed 702/702 exact ordered-row and digest checks and 9/9 `fidx_verify_file` checks.

| Feedback target | Result |
| --- | --- |
| 702 exact replays and 9 file verifications | Pass |
| Five CTests (measured mixed-toolchain library) | Pass |
| Strict GCC 8 make test: four DST seeds, zero warnings | Miss |
| Explorer: 588 native range comparisons | Pass |
| Nine byte and SHA-256 matches to each of 0029 and 0030 | Pass |
| Nine header, three native API, and 17 boundary digests independently match | Pass |
| 51,524,720 B and 1.3895× BFI5 | Pass |
| Warm Q2 native footer identity ≤ 25 µs | Miss |
| Warm Q2 total ≤ 0.360 ms | Miss |
| Cold scenario wins 12/12 | Pass |
| Cold paired wins 36/36 | Pass |
| Warm scenario wins 12/12 | Miss |
| Warm paired wins 36/36 | Miss |
| Perfect sweep 72/72 | Miss |
| Warm batch ≥ 4.50× | Miss |

[Results](results.json) include every timing pair and identity check. [Source provenance](source-provenance.json) binds sources, binaries and inputs to the [evidence archive](evidence.tar.gz). See [reproduction](reproduce.md).
