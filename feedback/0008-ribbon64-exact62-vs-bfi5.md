---
id: "0008"
title: "Real-Corpus Re-Run: 1-OS-Page Branchless 64-Bit Ribbon (Exact-62) vs. Tide BFI5 v2"
status: proposed
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Restore 1-page url_uri sparse pushdown (36,864 -> ~12,288 rows, 29 ms -> ~16 ms), cut cold miss latency 25-40% (1 OS page vs 4 random pages), keep storage ~64-66 MB and warm batch >=2.6x BFI5"
compat: "Final-stage FIDX v1 1-OS-Page Branchless 64-Bit Ribbon (15-bit RIBBON1 + 64-bit RIBBON2, exact 62-block)"
---

# 0008: Real-Corpus Re-Run — 1-OS-Page Branchless 64-Bit Ribbon (Exact-62) vs. Tide BFI5 v2

## Summary

Unfolding all 12 scenarios from `0007` ([dual-fuse-v3-vs-bfi5/report.md](../docs/reports/2026-12-09/dual-fuse-v3-vs-bfi5/report.md)) revealed two remaining structural weaknesses in 4-wise Binary Fuse:
1. **`url_uri / sample_hit` decoded 3× too many rows (`36,864` vs. old `12,288`, `29.0 ms` vs. `16.7 ms`)** because 14-bit `FUSE1` only had 5 block bits (`0..29` = 10k-row pairs), straddling 3 4,096-row Parquet pages.
2. **Cold misses (`url_uri / miss` 41.7 ms vs. BFI5 25.3 ms; `device_id / miss` 37.4 ms vs. 17.9 ms)** suffered from 4 random 4 KB OS page faults per RG across 18–26 MB.

`main` replaces 4-wise Binary Fuse completely with a **1-OS-Page Branchless 64-Bit Ribbon Map** (single `FIDX_VERSION = 1`, zero legacy paths):
- **`RIBBON1` (15-bit bit-sliced 64-bit Ribbon, `~1.07×` slots, zero power-of-2 rounding):** 1 contiguous 240-byte read (1 OS page) + branchless `POPCNT` + branchless bitmask decode for 97% of lookups (`fp9 | blk6`, **exact 1/62 RG = 4,839 rows/block**).
- **`RIBBON2` (64-bit bit-sliced 64-bit Ribbon):** 1 contiguous OS page storing `(fp2 << 62) | exact_mask62`.
- Verified on TPC-H SF1: **-24% to -28% faster cold index misses**, **-3.5% to -6.0% smaller sidecars** (`orders` `8.71 MB`, `lineitem` `32.62 MB`), 100% `EXACT_MATCH` parity.

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0007` 4-Wise Fuse | Tide BFI5 v2 | Target for `0008` 64-Bit Ribbon |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `63.85 MB` (`1.72×`) | `37.08 MB` | **`<= 67 MB` (`<= 1.8×` BFI5)** |
| `url_uri / sample_hit` (warm) | `29.0 ms` (`36,864` rows) | `856.0 ms` | **`<= 20 ms` (`<= 20,000` rows, >40× BFI5)** |
| `url_uri / miss` (cold) | `41.7 ms` | `25.3 ms` | **`<= 30 ms`** (1 OS page vs. 4 random) |
| `device_id / miss` (cold) | `37.4 ms` | `17.9 ms` | **`<= 26 ms`** (1 OS page vs. 4 random) |
| 12-case batch (cold / warm) | `4.39 s / 3.23 s` | `9.43 s / 8.36 s` | **`<= 4.2 s / <= 3.2 s` (`>= 2.2× / >= 2.6×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns (`log_id`, `device_id`, `domain`, `url_uri`), 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0007`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on all 9 `.fidx` artifacts.
4. Publish under `docs/reports/<date>/ribbon64-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after landing 1-OS-page branchless 64-bit Ribbon (`RIBBON1` 15-bit + `RIBBON2` 64-bit, exact 62-block) and verifying TPC-H SF1 cold miss `-24%..-28%` and `EXACT_MATCH` parity.
