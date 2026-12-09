---
id: "0012"
title: "Real-Corpus Re-Run: Exact Parquet Page Buckets + Band-Interleaved RIBBON1 + L1 Low-Cardinality Dedup"
status: done
priority: P0
area: [wire-format, lookup, build, io, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Restore 1-page url_uri sparse hit (28,672 -> ~12,288 rows, 24 ms -> ~16 ms, >50x BFI5), cut cold misses via band-interleaved cross-RG RIBBON1 (1 OS page per cohort), cut build time via L1 dedup, and keep storage <=53 MB"
compat: "Final-stage FIDX v1 Band-Interleaved Exact-Page 64-Bit Ribbon (single version, zero threads)"
---

# 0012: Real-Corpus Re-Run — Exact Parquet Page Buckets + Band-Interleaved `RIBBON1` + L1 Dedup

## Summary

Inspired by three concrete proof-procedure principles (preserving exact factorized structure instead of early lossy approximation, localizing cross-RG refutations into 1 contiguous band, and regime stratification):

1. **Exact Parquet Page Buckets (`FIDX_SEC_BUCKETS = 5`, `fidx_col_writer_set_pages` + `fidx_emit_group_ranges`):**
   - Replaces uniform row intervals with boundaries at Parquet page
     ends. When there are more pages than buckets, a bucket covers
     multiple whole pages.
   - Verified locally: single-row hits emit **1 exact Parquet page** (`[page_start, page_end)`, 0 straddling).
2. **Band-Interleaved Cross-RG `RIBBON1` (`FX_FLAG_INTERLEAVED`):**
   - Contiguous RGs sharing `(blk_bits, nblocks, seed)` interleave
     their 64-row blocks. The resulting two-stripe probe window
     depends on cohort length and can cross an OS page boundary.
   - The batch probe requests a contiguous advised span for each
     eligible cohort, or uses the small-column span fast path.
   - Verified locally on cold evicted 92-RG `lineitem.fidx`: **`1.04–1.11 ms`** (8.7× faster than serial faults).
3. **L1-Resident Low-Cardinality Dedup Fast-Path (`src/build.c`):**
   - Collapses low-cardinality RGs (`<= 2,048` distinct keys, e.g. `domain`) in a 4K-slot L1 hash table and **skips radix sort completely** (verified `-24%` pure-C build time on `tpch.orders`).

*(Includes all `0011` improvements: Smash-16 `1.05×/1.06×`, cost-weighted `fp8`/`fp9`, early-abort `fp` planes, lazy `PageMap`, and zero-redundant-`visitDictionary` on `domain`.)*

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0010` Entropy Ribbon | Tide BFI5 v2 | Target for `0012` |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `55.85 MB` (`1.51×`) | `37.08 MB` | **`<= 53.5 MB` (`<= 1.44×` BFI5)** |
| `url_uri / sample_hit` (warm) | `21.7 ms` (`28,672` rows) | `875.2 ms` | **`<= 18 ms` (`~12,288–16,384` rows, >48× BFI5)** |
| `domain` warm `sample_hit` / `hot` | `178.8 / 255.6 ms` | `159.6 / 233.2 ms` | **Parity (`<= 165 / <= 240 ms`)** |
| Cold misses (`domain`/`uri`/`log`/`dev`) | `13.7 / 14.0 / 14.4 / 14.3 ms` | `8.2 / 27.3 / 83.3 / 18.2 ms` | **`<= 9 / 10 / 10 / 10 ms`** (1-page interleaved + lazy `PageMap`) |
| 12-case batch (cold / warm) | `4.21 s / 3.34 s` | `9.42 s / 8.47 s` | **`<= 4.0 s / <= 3.15 s` (`>= 2.35× / >= 2.65×` BFI5)** |
| Build (median sum) | `25.74 s` *(incl. `fsync`)* | `23.39 s` *(no sync)* | **`<= 24.5 s`** (L1 dedup fast-path) |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns, 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0010`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on all 9 `.fidx` artifacts.
4. Publish under `docs/reports/<date>/interleaved-exact-ribbon-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after landing exact Parquet page buckets (`FIDX_SEC_BUCKETS`), band-interleaved cross-RG `RIBBON1`, and L1 low-cardinality dedup fast-path (verified 100% exact 1-page ranges, 0 false negatives, DST, TPC-H SF1 `EXACT_MATCH`, `1.04 ms` cold 92-RG `lineitem.fidx`, Explorer parity).
- **2026-12-09**: Executed at `d71ab3bf6763f1eb18bd7c3f67d8ad6fcbd6f6b8`.
  All five CTest checks passed. All 702 replay records matched exact
  ordered rows and digests; all nine FIDX files passed `fidx_verify_file`.
  See the [report and evidence](../docs/reports/2026-12-09/interleaved-exact-ribbon-vs-bfi5/report.md).

| Metric | 0010 FIDX | 0012 FIDX | Fresh BFI5 | Target result |
| --- | ---: | ---: | ---: | --- |
| Complete files | 55.850 MB | **54.272 MB** | 37.082 MB | Missed: 1.464× BFI5 |
| Build | 25.737 s | **24.906 s** | 23.846 s | Missed: >24.5 s |
| Warm URI hit | 21.660 ms / 28,672 rows | **15.779 ms / 12,288 rows** | 843.100 ms / 900,000 rows | Met: 53.43× |
| Warm domain hit / hot | 178.767 / 255.579 ms | **168.629 / 245.773 ms** | 155.230 / 262.988 ms | Both caps missed |
| Cold domain miss | 13.710 ms | **6.464 ms** | 8.893 ms | Met |
| Cold URI miss | 13.987 ms | **12.339 ms** | 25.027 ms | Missed: >10 ms |
| Cold log miss | 14.446 ms | **5.518 ms** | 83.798 ms | Met |
| Cold device miss | 14.279 ms | **23.450 ms** | 17.703 ms | Missed: >10 ms |
| Cold batch | 4.208818 s | **3.416022 s (2.754×)** | 9.408910 s | Met |
| Warm batch | 3.339900 s | **2.618017 s (3.131×)** | 8.196590 s | Met |

The 15,472-byte `BUCKETS` section aligns retained ranges with Parquet
pages. There are 23 interleaved runs covering 67 column-group layouts.
Lazy `PAGE_MAP` skipped all files for domain and log misses, and two
out of three for the URI and device misses in every trial. The report
includes all four kernel read counters and the remaining recheck work.
