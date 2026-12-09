---
id: "0012"
title: "Real-Corpus Re-Run: Exact Parquet Page Buckets + Band-Interleaved RIBBON1 + L1 Low-Cardinality Dedup"
status: proposed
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
   - Replaces approximate uniform 62-block intervals (`4,839` rows/block, which straddled 4,096-row `url_uri` pages) with **1:1 exact Parquet page boundaries** (~15 KB total across 14M rows = 0.03% of file).
   - Verified locally: single-row hits emit **1 exact Parquet page** (`[page_start, page_end)`, 0 straddling).
2. **Band-Interleaved Cross-RG `RIBBON1` (`FX_FLAG_INTERLEAVED`):**
   - Contiguous RGs sharing `(blk_bits, nblocks, seed)` interleave their 64-row Ribbon blocks block-by-block so all `K` RGs of a file sit in **~3.6 KB (1 single 4 KB OS page)** instead of `K` scattered 4 KB pages.
   - `fidx_probe_groups()` issues **1 single `POSIX_MADV_WILLNEED`** per interleaved cohort (**zero threads!**).
   - Verified locally on cold evicted 92-RG `lineitem.fidx`: **`1.04–1.11 ms`** (8.7× faster than serial faults).
3. **L1-Resident Low-Cardinality Dedup Fast-Path (`src/build.c`):**
   - Collapses low-cardinality RGs (`<= 2,048` distinct keys, e.g. `domain`) in a 4K-slot L1 hash table and **skips radix sort completely** (verified `-24%` pure-C build time on `tpch.orders`).

*(Includes all `0011` improvements: Smash-16 `1.05×/1.06×`, cost-weighted `fp8`/`fp9`, early-abort `fp` planes, lazy `PageMap`, and zero-redundant-`visitDictionary` on `domain`.)*

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0010` Entropy Ribbon | Tide BFI5 v2 | Target for `0012` |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `55.85 MB` (`1.51×`) | `37.08 MB` | **`<= 53.5 MB` (`<= 1.44×` BFI5)** |
| `url_uri / sample_hit` (warm) | `24.0 ms` (`28,672` rows) | `883.1 ms` | **`<= 18 ms` (`~12,288–16,384` rows, >48× BFI5)** |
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
