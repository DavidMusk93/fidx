---
id: "0008"
title: "Real-Corpus Re-Run: 1-OS-Page Branchless 64-Bit Ribbon (Exact-62) vs. Tide BFI5 v2"
status: done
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
1. **`url_uri / sample_hit` decoded 36,864 rows** versus old FIDX's
   12,288. V3's primary tags select 10,000-row pairs in 300,000-row
   groups. These pairs can overlap multiple 4,096-row Parquet pages.
2. **Cold misses** were slower than BFI5 for `url_uri` (41.7 ms vs.
   25.3 ms) and `device_id` (37.4 ms vs. 17.9 ms). The four scattered
   Fuse lookup locations motivated the Ribbon layout; the run did not
   count OS page faults.

`main` replaces 4-wise Binary Fuse completely with a **1-OS-Page Branchless 64-Bit Ribbon Map** (single `FIDX_VERSION = 1`, zero legacy paths):
- **`RIBBON1` (15-bit bit-sliced 64-bit Ribbon):** a contiguous
  240-byte window and parity checks, with a six-bit tag that can select
  a single block of about 4,839 rows in a 300,000-row group.
- **`RIBBON2` (64-bit bit-sliced 64-bit Ribbon):** a contiguous
  1,024-byte window holding the encoded secondary value
  `(fp2 << 62) | exact_mask62`. Either window can cross an OS page boundary.
- Verified on TPC-H SF1: **-24% to -28% faster cold index misses**, **-3.5% to -6.0% smaller sidecars** (`orders` `8.71 MB`, `lineitem` `32.62 MB`), 100% `EXACT_MATCH` parity.

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0007` 4-Wise Fuse | Tide BFI5 v2 | Target for `0008` 64-Bit Ribbon |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `63.85 MB` (`1.72×`) | `37.08 MB` | **`<= 67 MB` (`<= 1.8×` BFI5)** |
| `url_uri / sample_hit` (warm) | `29.0 ms` (`36,864` rows) | `856.0 ms` | **`<= 20 ms` (`<= 20,000` rows, >40× BFI5)** |
| `url_uri / miss` (cold) | `41.7 ms` | `25.3 ms` | **`<= 30 ms`** |
| `device_id / miss` (cold) | `37.4 ms` | `17.9 ms` | **`<= 26 ms`** |
| 12-case batch (cold / warm) | `4.39 s / 3.23 s` | `9.43 s / 8.36 s` | **`<= 4.2 s / <= 3.2 s` (`>= 2.2× / >= 2.6×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns (`log_id`, `device_id`, `domain`, `url_uri`), 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0007`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on all 9 `.fidx` artifacts.
4. Publish under `docs/reports/<date>/ribbon64-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after landing 1-OS-page branchless 64-bit Ribbon (`RIBBON1` 15-bit + `RIBBON2` 64-bit, exact 62-block) and verifying TPC-H SF1 cold miss `-24%..-28%` and `EXACT_MATCH` parity.
- **2026-12-09**: Executed at `977ab20a69163f32acce238095a1506284438765`.
  The pinned SDK build passed all five CTest checks; all 702 replay
  records matched exact ordered rows and digests, and all nine FIDX
  sidecars passed `fidx_verify_file`. See the
  [report and evidence](../docs/reports/2026-12-09/ribbon64-vs-bfi5/report.md).

| Metric, pooled over the three files | 0007 Fuse | Ribbon64 | Fresh BFI5 v2 | 0008 target |
| --- | ---: | ---: | ---: | --- |
| Complete four-column files | 63,849,714 B | **65,705,316 B** | 37,081,536 B | Met: 65.71 MB, 1.77× BFI5 |
| Generation | 25.37187 s | **26.03287 s** | 23.30458 s | Reference |
| Warm `url_uri / sample_hit` | 29.02 ms / 36,864 rows | **24.05 ms / 28,672 rows** | 883.14 ms / 900,000 rows | Missed: >20 ms, >20,000 rows, 36.73× vs. >40× |
| Cold `url_uri / miss` | 41.66 ms | **43.63 ms** | 25.72 ms | Missed: >30 ms |
| Cold `device_id / miss` | 37.41 ms | **38.87 ms** | 17.89 ms | Missed: >26 ms |
| Cold `log_id / miss` | 39.73 ms | **40.92 ms** | 82.55 ms | Reference |
| 12-case batch, cold | 4.38823 s (2.15×) | **4.41567 s (2.15×)** | 9.47667 s | Missed: ≤4.2 s and ≥2.2× |
| 12-case batch, warm | 3.23494 s (2.59×) | **3.31806 s (2.52×)** | 8.36869 s | Missed: ≤3.2 s and ≥2.6× |

Times are medians of three trial sums, and each speedup uses that
campaign's BFI5 control. Ribbon halved URI candidates on these observed
hits, yet every file still read two data pages. Cold latency is measured
after eviction advice; the run did not count OS page faults.
