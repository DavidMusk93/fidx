---
doc_id: fidx-bfi5-four-column-2026-12-08
kind: study
status: archived
authority: evidence
applies_to:
  - four-column-fidx-bfi5-comparison
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - coverage.json
  - evidence.tar.gz
---

# Matched four-column FIDX h(r) versus current Tide BFI5 v2

Both indexes contain exactly `log_id`, `device_id`, `domain` and logical `uri` (physical `url_uri`). All FIDX pipelines use full-value `h(r)`. On **14,051,789 real rows / 49 row groups**, FIDX files total **324.338 MB** versus BFI5 **37.082 MB** (8.75x). MB uses decimal bytes. [cite:1](#cite-1)
Measured on 2026-12-08; all timing, count and storage tables below use the original paired records and accepted results [cite:1](#cite-1).
The indexed four-column Parquet chunks total **2765.415 MB** compressed. Index-to-chunk ratios are 11.73% for FIDX and 1.34% for BFI; this denominator excludes other original columns and sparse holes.

| Metric, three real files | FIDX h(r) | BFI5 v2 | BFI / FIDX |
| --- | ---: | ---: | ---: |
| Complete four-column files | 324,337,836 B | 37,081,536 B | 0.114 |
| Generation, median paired sum | 24.540 s | 23.902 s | 0.974 |
| 12-case batch per file, cold | 4.1323 s | 9.4352 s | 2.28 |
| 12-case batch per file, warm | 2.9860 s | 8.3938 s | 2.81 |

These are matched offline observations. BFI is smaller; any speed advantage below refers to this corpus, representative queries and reader path.

The [BFI architecture](architecture.md) describes native payload construction,
finalization and pruning. [Run details](run-details.md) expose the complete
trial matrix, accepted and failed controls, test evidence and sanitized receipts.

## Current deployed version

Read-only `tm_ops` SSH through `ssh -J j` identified four worker processes using Tide **1.1.0.8194**, StreamEngine `6225112be738776a8acb32875e0a6aa616dca8da`, and FringeDB `40547f42b157158fbe78597a7c032623e292e0e5`. The bounded census found **49 BFI5 version-2 headers and 7 unavailable files** among 56 selected paths. Selection is not a whole-fleet census. The common archive and 158 exported headers matched the immutable revision. Only `bfi5_writer.cc.o` was extracted from its native v2 archive.

BFI's builder starts with exact values and abandons them above 4,096 distinct values or 1 MiB of distinct bytes. It uses native HLL geometry and a 9-bit split-block Bloom payload after abandonment. Finalization chooses one representation for the whole column and promotes exact groups when another group needs SBBF. This revision skips SBBF summaries and reads detail. The native writer and reader are used unchanged.

## Fairness and data

The three authentic TLB Parquet files are sparse six-column footer projections captured from a different host from the runtime inspection. Original selected compressed chunk bytes are retained at their offsets; the footer preserves the full schema. Both arms decode only the same four chunks once into nullable original strings. Extra projected columns are not indexed.

The offline adapter reconstructs the schema fingerprint for its native writer/reader pair. Exact-row equality does not independently qualify that reconstruction for the live producer. This campaign validates the pinned offline path and does not deploy a production-compatible replacement.

Both formats are required to build all four members. Table auto-disable and the finalizer's 1% file budget are deliberately absent; native adaptive payload selection remains. This compares equal built coverage, not deployed policy storage. Complete file sizes include descriptors, padding, checksums and FIDX's page map.

## Filtering

Each file contributes one observed value, one first-group frequent value and one verified absent value per column. These are 36 file-local representatives, not globally unique values or globally hottest keys. Each arm runs three paired trials with eviction advice followed by a same-process warm reopen. Full scan, FIDX and BFI all match the independent exact original-row oracle.

| Column / representative | Matches across files | Warm scan | Warm FIDX | Warm BFI | BFI / FIDX |
| --- | ---: | ---: | ---: | ---: | ---: |
| domain / sample_hit | 54 | 0.30711 s | 0.17218 s | 0.15577 s | 0.90 |
| domain / sample_hot | 696,698 | 0.35805 s | 0.25821 s | 0.23780 s | 0.92 |
| domain / miss | 0 | 0.30544 s | 0.00062 s | 0.00065 s | 1.04 |
| uri / sample_hit | 3 | 12.82679 s | 0.01666 s | 0.88866 s | 53.35 |
| uri / sample_hot | 50,392 | 13.02567 s | 1.33558 s | 6.80267 s | 5.09 |
| uri / miss | 0 | 13.69585 s | 0.00117 s | 0.00575 s | 4.91 |
| log_id / sample_hit | 3 | 0.64518 s | 0.00608 s | 0.06577 s | 10.81 |
| log_id / sample_hot | 43,115 | 0.70512 s | 0.69909 s | 0.68859 s | 0.98 |
| log_id / miss | 0 | 0.66717 s | 0.00111 s | 0.04992 s | 44.93 |
| device_id / sample_hit | 3 | 0.47676 s | 0.01485 s | 0.03407 s | 2.29 |
| device_id / sample_hot | 6,945,034 | 0.62075 s | 0.59017 s | 0.57115 s | 0.97 |
| device_id / miss | 0 | 0.47909 s | 0.00117 s | 0.00410 s | 3.50 |

FIDX provides row/page candidates followed by exact byte recheck. BFI retains row groups and rechecks their column chunks. Candidate counts are query-weighted; decoded rows count work performed after batching, and may cover whole pages or chunks. FIDX's unavailable groups also count their fallback rows. See [results.json](results.json) for cold trials, paired ratios and I/O work.

The benefit depends on selectivity and recheck size. BFI is slightly faster for the sampled domain hits and several dense hot cases. Sparse URI, log and device hits favor FIDX. Their measured work is:

| Sparse hit | FIDX decoded rows | BFI decoded rows | FIDX Parquet bytes | BFI Parquet bytes |
| --- | ---: | ---: | ---: | ---: |
| uri | 12,288 | 900,000 | 2,996,364 | 171,430,877 |
| log_id | 86,016 | 1,200,000 | 384,488 | 5,161,791 |
| device_id | 376,832 | 900,000 | 1,698,442 | 3,860,413 |

All three sparse-hit categories have three exact FIDX candidates. Their page/dictionary rechecks differ substantially: device hits decode more rows than log hits. The earlier [entropy and page-layout study](../id-entropy-fairness/report.md) covers this same corpus and explains the lower device entropy and larger page/dictionary dependencies. These current counters show why full hashing alone does not make device and log lookups equally cheap. [cite:1](#cite-1)

## Generation and storage

| File | Rows | FIDX complete bytes | BFI complete bytes | FIDX median generation | BFI median generation |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 4,500,000 | 109,840,713 | 12,007,936 | 7.9222 s | 7.7964 s |
| 02 | 4,707,060 | 105,802,382 | 12,520,608 | 8.1913 s | 8.0246 s |
| 03 | 4,844,729 | 108,694,741 | 12,552,992 | 8.4269 s | 8.0813 s |

Generation includes opening/footer work, compressed reads, decode, nullable materialization, encoding, writing and cleanup for both arms. Reopen validation and output digesting are outside the timers. Three build trials alternate order. Input cache state is not normalized; these are sequence-dependent offline costs, not live-ingest/fsync throughput. Earlier outputs are overwritten and only final outputs are independently replayed. The complete-file sizes are also checked against filesystem lengths and hashed.

The paired generation ratios (BFI/FIDX) are 0.9432, 1.0090, 0.9701. They straddle one; the small difference between medians does not establish a general generation-speed winner. Filtering table ratios divide the separately pooled medians; per-trial paired ratios remain in results.

## Exact-size boundary discovered during verification

A retained negative fixture had 4,096 long keys totaling `1 MiB - 1` distinct bytes. EXST serialization adds length fields, a sparse offset table and a header. Its encoded payload exceeded the native 1 MiB promotion bound. The pinned finalizer emitted NOT_BUILT for all four affected columns, and forced-coverage acceptance correctly failed. The producer's source uses the same distinct-byte gate and promotion rule. This is a source-backed boundary limitation; no live production occurrence is asserted.

The accepted below-budget fixture uses **1,039,835 distinct bytes plus 8,740 encoded overhead bytes = 1 MiB - 1**. The above-budget fixture has **1 MiB + 1 distinct bytes**. Native emitted choices and final descriptors are checked, with positive and absent queries for both encodings. Small 64-row groups, all-null groups, empty bytes, distinct column domains and shuffled physical column order also pass.

## Verification and reproduction

**1,312 records verified**, with exact source/trial/arm/query/cache coverage, passed CF steps, checked input/artifact hashes and independent row digests. Local Python tests: **44/44**; native failure/publication tests: **27/27**. Measured added-line coverage: **1565/1696 (92.3%)**. Native coverage excludes campaign main under the test macro; subprocess Python CLI lines are not traced. Coverage controls are separate O0 executions, not timing samples. Full CF development oracle: 483 tests, 91% coverage; both jparser modes pass. Seven changed C++ files pass cpp-lint.

CF source: [`a308cb4604bd4b7e7c67848b4d48bb67eb5c51fa`](https://code.byted.org/sunmingqiang/cmake-foundation/commit/a308cb4604bd4b7e7c67848b4d48bb67eb5c51fa). [CF MR !124](https://code.byted.org/sunmingqiang/cmake-foundation/merge_requests/124) is merged; current-source native, development, in-place and frontend gates plus the jitkit probe passed. The [source snapshot](code/README.md), [reproduction guide](reproduce.md), [source provenance](source-provenance.json), [coverage](coverage.json) and [evidence archive](evidence.tar.gz) are self-contained for a FIDX checkout. Private SDK/corpus artifacts must be obtained separately. Host and process identities remain in private original receipts; public evidence copies retain their original hashes in the archive's evidence-manifest.json.

The seven-persona review and independent validation retained eleven actionable findings, all applied. The timeout proposal was rejected because CF already owns deadline/descendant cleanup; an unsupported concurrent-journal race was also rejected. All failed and interrupted trials remain evidence, excluded from successful samples. [cite:3](#cite-3)

## Sources

<a id="cite-1"></a> **[cite:1] High, primary measurements.** [Accepted results](results.json) and the original key-free campaign journal/passed run receipt in [evidence.tar.gz](evidence.tar.gz). Three authentic files, paired repeats, and independent row oracles qualify the observed comparison; they do not establish a universal performance ranking.

<a id="cite-2"></a> **[cite:2] High, runtime and source identity, 2026-12-08.** [Source provenance and capture seals](source-provenance.json), the key-free runtime summary with original tm_ops receipt hashes, and pinned [native BFI writer](https://code.byted.org/tide/fringedb/blob/40547f42b157158fbe78597a7c032623e292e0e5/src/fringedb/v2/storage/bfi5_writer.cc). Version, finalization and boundary-policy statements use these sources.

<a id="cite-3"></a> **[cite:3] High, primary verification controls.** [Coverage](coverage.json), [frozen tests and fixtures](code/README.md), and test/review/failure receipts in [evidence.tar.gz](evidence.tar.gz). Synthetic data serves explicit correctness controls; performance tables use only authentic Parquet files.
