---
id: "0006"
title: "Real-Corpus Re-Run: 4-Wise 14-Bit FUSE1 + Exact 30-Block u32 FUSE2 vs. Tide BFI5 v2"
status: proposed
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-08
updated: 2026-12-08
target_gain: "Cut real-corpus storage from 73.94 MB -> ~58-61 MB (~1.6x BFI5, beating <65 MB / <1.8x) and eliminate the +408 MB url_uri frequent Parquet decode regression to restore >2.3x warm batch win over BFI5"
compat: "Final-stage FIDX v1 Dual 4-Wise Binary Fuse 30-Block Map (14-bit FUSE1 + u32 FUSE2)"
---

# 0006: Real-Corpus Re-Run — 4-Wise 14-Bit `FUSE1` + Exact 30-Block `u32` `FUSE2` vs. Tide BFI5 v2

## Summary

The `0005` real-corpus study ([dual-fuse-vs-bfi5/report.md](../docs/reports/2026-12-08/dual-fuse-vs-bfi5/report.md)) cut FIDX storage **4.39×** (`324.34 MB` → `73.94 MB`, `1.99×` BFI5) with **702/702 exact oracle parity**, and pinpointed two exact bottlenecks:
1. **`FUSE1` was 97.49% of total bytes (`72.09 MB`)** because each slot used 16 bits (`fp10|blk6`) with 3-wise `1.13×` overhead plus double-counted `+ 2 * seg_len` padding (`~1.167×` actual).
2. **`url_uri` frequent read +408 MB more Parquet data** (`686 MB` vs. old `279 MB`), accounting for 100% of the batch slowdown (`5.07 s` vs. old `2.99 s`), because `FUSE2` (`1.75 MB`, 2.36% of file) used a 16-bit 4×-inflated coarse super-block mask.

`main` now upgrades FIDX to **Dual 4-Wise Binary Fuse (14-bit `FUSE1` + exact 30-block `u32` `FUSE2`)**:
- **4-wise Binary Fuse (`1.075×` overhead, no double-counted padding)** + **14-bit packed `FUSE1`** (`(fp9 << 5) | blk5`, `~1.88 B/key`, `0.195%` FPR — 5× tighter than BFI5).
- **Exact 30-block `u32` `FUSE2`** (`(fp2 << 30) | mask30`) with **zero coarse-block inflation** and 2-bit secondary fingerprint check.
- Verified on TPC-H SF1: `orders` `7.77 MB` → `6.96 MB` (`1-hit` `25.5×`), `lineitem` `25.17 MB` → `24.46 MB` (`multi-hit` `90.3×`, `AND` `112.6×`), DST `78,705 B` → `59,525 B` (`-24.4%`).

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0005` 3-Wise Dual Fuse | Tide BFI5 v2 | Target for `0006` 4-Wise Exact-30 |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `73.94 MB` (`1.99×` BFI5) | `37.08 MB` | **`~58–62 MB` (`<=1.7×` BFI5)** |
| `url_uri` frequent Parquet bytes | `686.6 MB` | — | **`<= 420 MB`** (eliminate coarse inflation) |
| 12-case batch, cold | `6.10 s` (`1.53×` BFI5) | `9.34 s` | **`<= 4.8 s` (`>= 1.9×` BFI5)** |
| 12-case batch, warm | `5.07 s` (`1.70×` BFI5) | `8.63 s` | **`<= 3.8 s` (`>= 2.2×` BFI5)** |
| `url_uri` sparse warm hit | `23.5 ms` (`36.3×` BFI5) | `851.6 ms` | **`<= 30 ms` (`>= 25×` BFI5)** |
| `log_id` sparse warm hit | `7.5 ms` (`9.5×` BFI5) | `70.9 ms` | **`<= 12 ms` (`>= 6×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns (`log_id`, `device_id`, `domain`, `url_uri`), 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0005`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on every `.fidx` artifact.
4. Report per-section (`ROWS`, `COLUMNS`, `FUSE1`, `FUSE2`, `PAGE_MAP`) and per-column byte breakdowns, plus `url_uri` frequent decoded rows/bytes vs. `0005` and old FIDX.
5. Publish under `docs/reports/<date>/dual-fuse-v2-vs-bfi5/`, update this file's Verification Log, and push to `main`.

## Decision & Verification Log

- **2026-12-08**: Proposed after implementing 4-wise 14-bit `FUSE1` + exact 30-block `u32` `FUSE2` and verifying DST (`59,525 B`) + TPC-H SF1 (`EXACT_MATCH`).
