---
id: "0007"
title: "Real-Corpus Re-Run: Exact 60-Block u64 FUSE2 + Fast Single-Pass Build vs. Tide BFI5 v2"
status: proposed
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-08
updated: 2026-12-08
target_gain: "Keep storage <65 MB (~63.8 MB, ~1.72x BFI5), cut url_uri frequent Parquet decode from 539 MB -> <=420 MB (warm batch >=2.2x BFI5), and cut generation time toward BFI5's 23.65 s"
compat: "Final-stage FIDX v1 Dual 4-Wise Binary Fuse 60-Block Map (14-bit FUSE1 + u64 FUSE2)"
---

# 0007: Real-Corpus Re-Run — Exact 60-Block `u64` `FUSE2` + Fast Build vs. Tide BFI5 v2

## Summary

The `0006` study ([dual-fuse-v2-vs-bfi5/report.md](../docs/reports/2026-12-09/dual-fuse-v2-vs-bfi5/report.md)) hit the storage goal (**`60.90 MB`**, **1.64× BFI5**) with **702/702 exact oracle parity**, and showed why `url_uri` frequent still read `539.22 MB` (warm batch `4.26 s`, `1.97×` BFI5) and why build took `26.17 s` (vs. BFI5 `23.65 s`):
1. `FIDX_BLOCKS = 30` made each block `10,000` rows on 300k-row RGs — 2.4× wider than `url_uri`'s 4,096-row Parquet pages. Meanwhile, `FUSE2` was only `2.90 MB` (`url_uri` `FUSE2` was only `814 KB`).
2. `build.c` / `codec.c` split `t2count`/`t2xor` across two arrays (2× L3 cache misses per peel), ran 56M 64-bit divisions for `row * B / group_rows`, called `qsort` via function pointer on tiny radix sub-buckets, and eagerly allocated `count * sizeof(kv2)`.

`main` now ships both targeted fixes:
- **Exact 60-block `u64` `FUSE2`** (`(fp4 << 60) | exact_mask60`, ~5k rows/block matching `url_uri`'s 4,096-row Parquet pages) while keeping **14-bit `FUSE1`** (`57.89 MB` unchanged; `0..29` = 2-block pair, `30` = hot `>30/60`, `31` = `FUSE2`).
- **Fast single-pass build**: merged `fx_t2 { xor_idx, count }` struct (2× fewer peel cache misses), monotonic division-free `cur_blk` tracking, inline insertion sort on small radix buckets, and lazy `kv2` growth — verified **-15.8% pure-C build time** on TPC-H `lineitem` (`3.10 s` → `2.61 s`).

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0006` V2 (`14b/u32`) | Tide BFI5 v2 | Target for `0007` V3 (`14b/u64` + fast build) |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `60.90 MB` (`1.64×`) | `37.08 MB` | **`~63–65 MB` (`<= 1.75×` BFI5)** |
| Generation (median paired sum) | `26.17 s` | `23.65 s` | **`<= 24.5 s`** (close gap to BFI5) |
| `url_uri` frequent Parquet bytes | `539.22 MB` | `1,362.08 MB` | **`<= 420 MB`** |
| 12-case batch, cold | `5.41 s` (`1.75×`) | `9.46 s` | **`<= 4.8 s` (`>= 1.9×` BFI5)** |
| 12-case batch, warm | `4.26 s` (`1.97×`) | `8.38 s` | **`<= 3.8 s` (`>= 2.2×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns (`log_id`, `device_id`, `domain`, `url_uri`), 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0006`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on every `.fidx` artifact.
4. Publish under `docs/reports/<date>/dual-fuse-v3-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-08**: Proposed after landing exact 60-block `u64` `FUSE2` + fast single-pass build (`lineitem` pure-C build `-15.8%`, `EXACT_MATCH` on TPC-H SF1 + DST).
