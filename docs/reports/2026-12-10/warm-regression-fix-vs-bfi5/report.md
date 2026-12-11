---
doc_id: fidx-warm-regression-fix-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0033
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0033: Warm-cache recovery versus fresh Tide BFI5 v2

On `7792901`, FIDX won **12/12 cold** and **12/12 warm** scenarios by median, with **71/72 paired wins**. Warm Q2 was **0.385496 ms**, Q6 **3.369840 ms**, Q9 **9.082550 ms**, and warm batch **4.473150x**. Sidecars occupied **51,568,530 B** (1.390679x BFI5).

Missed gates: Cold 36/36 paired wins; 72/72 paired wins; Warm Batch >= 4.50x; Warm Q2 <= 0.385 ms; Warm Q9 <= 9.05 ms.

The [feedback](../../../../feedback/0033-fix-warm-regression.md) replaces compressed PAGE_MAP with one direct sidecar read and adds per-column span lengths so `fidx_open()` can skip BUCKETS and BUMP without walking each row group's records. The benchmark used the exact source, pure GCC/G++ 8.3.0 with `-Werror`, and the same generated adapter sources as 0030. All 234 indexed replays used one 65,536 B Parquet footer range per source, with Arrow metadata parsing and OpenSSL identity hashing sharing that buffer. The native SHA-NI check ran separately.

The campaign replayed 14,051,789 rows in 49 row groups on physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T00:46:48+00:00 to 2026-12-11T01:04:35+00:00. The host's one-minute load ranged from 1.64 to 2.81. Each source had three fresh build pairs and three replay pairs, alternating FIDX/BFI5, BFI5/FIDX, FIDX/BFI5. All replays for a source used the third build pair. Cold replay requested eviction; warm replay reopened within the same process. Times sum over the three sources before taking a median or comparing a matched trial. Batch is measured separately from single queries and excluded from the 72 paired outcomes.

## Timings

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 12/12 | 35/36 | 6.906750 | 19.511810 | 2.825035x |
| warm | 12/12 | 36/36 | 1.783714 | 7.978820 | 4.473150x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 159.186 | 293.814 | 50.270 | 164.008 | 3/3 / 3/3 |
| Q1 | 122.372 | 299.268 | 76.808 | 249.027 | 3/3 / 3/3 |
| Q2 | 2.311 | 4.214 | 0.385496 | 0.395094 | 3/3 / 3/3 |
| Q3 | 113.752 | 2203.518 | 11.415 | 826.738 | 3/3 / 3/3 |
| Q4 | 4059.645 | 16332.750 | 799.109 | 6384.601 | 3/3 / 3/3 |
| Q5 | 75.212 | 113.151 | 0.414 | 4.719 | 3/3 / 3/3 |
| Q6 | 86.767 | 350.278 | 3.369840 | 66.053800 | 3/3 / 3/3 |
| Q7 | 589.832 | 948.433 | 418.002 | 699.072 | 3/3 / 3/3 |
| Q8 | 54.872 | 189.683 | 0.396 | 51.074 | 3/3 / 3/3 |
| Q9 | 74.699 | 130.947 | 9.082550 | 31.652500 | 3/3 / 3/3 |
| Q10 | 549.473 | 711.687 | 366.711 | 547.381 | 3/3 / 3/3 |
| Q11 | 17.460 | 18.947 | 0.384 | 3.265 | 2/3 / 3/3 |

Pairs without a FIDX win: cold Q11 trial 3 (23.638404 vs 18.947340 ms).

## Warm phases and historical comparison

| Metric | 0030 stock | 0031 duplicate read | 0033 stock |
| --- | ---: | ---: | ---: |
| Q2 total (ms) | 0.392615 | 0.419908 | 0.385496 |
| Q6 total (ms) | 3.512700 | 3.524280 | 3.369840 |
| Q9 total (ms) | 9.249530 | 9.245870 | 9.082550 |
| Batch FIDX (s) | 1.781892 | 1.782519 | 1.783714 |
| Batch BFI5 (s) | 8.012130 | 7.993720 | 7.978820 |
| Batch speedup | 4.496417x | 4.484508x | 4.473150x |
| Q2 footer read and identity (us) | 70.032 | 92.943 | 70.103 |
| Q2 sidecar open (us) | 13.938 | 13.764 | 12.489 |
| Q2 column reader open (us) | 11.088 | 10.844 | 10.386 |
| Q0 PAGE_MAP load (us) | 173.337 | 167.961 | 24.506 |
| Q1 PAGE_MAP load (us) | 175.249 | 166.154 | 23.684 |
| Q6 PAGE_MAP load (us) | 164.020 | 161.379 | 17.244 |
| Q9 PAGE_MAP load (us) | 172.593 | 165.165 | 24.008 |
| Q6 page entry decoding (us) | 1.855 | 1.874 | 1.826 |
| Q9 page entry decoding (us) | 1.349 | 1.833 | 1.298 |
| Q2 footer ranges / bytes per corpus replay | 3 / 196,608 | 6 / 393,216 | 3 / 196,608 |

Phases are medians taken independently. PAGE_MAP load includes the adapter's allocation and `fidx_page_map_copy()`; page entry decoding is a separate step. 0030 is the same adapter; 0031 used an extra footer read and a mixed compiler build. These are historical runs on the same inputs and CPU, so only the current FIDX/BFI5 pairs support the current win counts.

## Wire format, reads, and correctness

| Source | FIDX (B) | BFI5 v2 (B) | 0030 PAGE_MAP (B) | Raw PAGE_MAP (B) |
| --- | ---: | ---: | ---: | ---: |
| 01 | 16,845,955 | 12,007,936 | 18,973 | 33,136 |
| 02 | 17,451,944 | 12,520,608 | 19,835 | 34,616 |
| 03 | 17,270,631 | 12,552,992 | 20,062 | 34,928 |

Storage grew by **43,810 B** over 0030. The raw maps match the earlier decoded bytes; an independent walk checked the new column span lengths and found the row, Ribbon, BUCKETS, BUMP and GLOBAL sections unchanged. Median fresh builds took 22.755 s for FIDX and 20.628 s for BFI5 v2 across the corpus.

Separate syscall traces found **0 split-buffer fallback preads** and **132 total sidecar preads** across 42 cold/warm lifetimes (Q2/Q3/Q5/Q6/Q8/Q9/Q11). Q6 accounted for 26 and Q9 for 26. The feedback's 132 refers to the full trace set. There were 18 PAGE_MAP reads, one full-section pread per replay that loaded it. All offsets and read sizes matched 0030 except the PAGE_MAP length.

Correctness: **702/702** replays matched exact ordered rows and digests, **9/9** physical FIDX sidecars passed `fidx_verify()`, **5/5** CTests and **4/4** DST seeds passed with zero compiler warnings, and Explorer matched **588/588** native range results (432 striped). The BUMP audits covered all 1,346 stored records and 6,764 exact matching row occurrences, including 4,785 outside the stored groups. Native omissions: **0**; Explorer omissions: **0**.

On CPU 8, a probe linked with the measured GCC 8 archive stepped through `sha256rnds2` inside `fidx_parquet_identity()` on all three inputs. Forcing its existing scalar dispatch produced the same identity, independently checked over the file length and Parquet footer. Separately, **9/9** timed sidecars were byte- and SHA-256-identical to fresh stock builds with OpenSSL CPU acceleration disabled (`OPENSSL_ia32cap=0:0`). That verifies the stored identity while preserving the stock footer path for scored timings.

## Acceptance gates

| Gate | Result |
| --- | --- |
| Pure GCC/G++ 8.3 with -Werror, make test (4 DST seeds), shared library | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact replays and 9 file verifications | PASS |
| 5 CTests | PASS |
| 588 Explorer/native comparisons | PASS |
| Zero BUMP omissions | PASS |
| Zero split-buffer fallback preads and 132 total traced preads | PASS |
| Live native SHA-NI and 9/9 identical sidecars with software SHA-256 | PASS |
| Storage <= 51.65 MB and <= 1.393x BFI5 | PASS |
| Cold 12/12 median wins | PASS |
| Cold 36/36 paired wins | **MISS** |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| 72/72 paired wins | **MISS** |
| Cold Batch >= 2.80x | PASS |
| Warm Batch >= 4.50x | **MISS** |
| Warm Q2 <= 0.385 ms | **MISS** |
| Warm Q6 <= 3.40 ms | PASS |
| Warm Q9 <= 9.05 ms | **MISS** |

See [machine-readable results](results.json) for every paired total and phase, [source provenance](source-provenance.json) for executable and input hashes, and [reproduction instructions](reproduce.md) for raw evidence readback.
