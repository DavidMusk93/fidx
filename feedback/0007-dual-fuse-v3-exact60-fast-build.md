---
id: "0007"
title: "Real-Corpus Re-Run: Exact 60-Block u64 FUSE2 + Fast Single-Pass Build vs. Tide BFI5 v2"
status: done
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-08
updated: 2026-12-09
target_gain: "Keep storage <65 MB (~63.8 MB, ~1.72x BFI5), cut url_uri frequent Parquet decode from 539 MB -> <=420 MB (warm batch >=2.2x BFI5), and cut generation time toward BFI5's 23.65 s"
compat: "Final-stage FIDX v1 Dual 4-Wise Binary Fuse 60-Block Map (14-bit FUSE1 + u64 FUSE2)"
---

# 0007: Real-Corpus Re-Run — Exact 60-Block `u64` `FUSE2` + Fast Build vs. Tide BFI5 v2

## Summary

The `0006` study ([dual-fuse-v2-vs-bfi5/report.md](../docs/reports/2026-12-09/dual-fuse-v2-vs-bfi5/report.md)) hit the storage goal (**`60.90 MB`**, **1.64× BFI5**) with **702/702 exact oracle parity**, and showed why `url_uri` frequent still read `539.22 MB` (warm batch `4.26 s`, `1.97×` BFI5) and why build took `26.17 s` (vs. BFI5 `23.65 s`):
1. `FIDX_BLOCKS = 30` made each block `10,000` rows on 300k-row RGs — 2.4× wider than `url_uri`'s 4,096-row Parquet pages. Meanwhile, `FUSE2` was only `2.90 MB` (`url_uri` `FUSE2` was only `814 KB`).
2. The V2 builder tracked peel counts and XOR indices in different arrays,
   assigned blocks with a per-entry division, used `qsort` for small radix
   buckets, and allocated the secondary staging array up front.

`main` now ships both targeted fixes:
- **Exact 60-block `u64` `FUSE2`** (`(fp4 << 60) | exact_mask60`, 5,000
  rows per block in a 300,000-row group). The packed **14-bit `FUSE1`**
  keeps tags `0..29` for two-block pairs, `30` for hot fallback above 30
  fine blocks, and `31` for the exact secondary mask.
- **Faster single-pass row ingestion**: track the block boundary as rows
  advance, inline insertion sort for small radix buckets, grow `kv2`
  on demand, and co-locate the peel count and XOR index. The earlier
  pure-C TPC-H `lineitem` build took 2.61 s, down from 3.10 s; that
  timing excludes Parquet generation and does not measure cache misses.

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
- **2026-12-09**: Executed at `0b632d23994a45d1513804918a562eedf46c2630`.
  See the [report and evidence](../docs/reports/2026-12-09/dual-fuse-v3-vs-bfi5/report.md).
  The pinned SDK build passed all five CTest checks. All 702 replay records
  matched exact ordered rows and digests; all nine FIDX sidecars passed
  `fidx_verify_file`.

| Metric, pooled across three TLB files | 0006 V2 | 0007 V3 | Fresh BFI5 v2 | 0007 target |
| --- | ---: | ---: | ---: | --- |
| Complete four-column files | 60,896,850 B | **63,849,714 B** | 37,081,536 B | Met: 63.85 MB, 1.72× BFI5 |
| Generation | 26.17257 s | **25.37187 s** | 23.07745 s | Missed: >24.5 s |
| Frequent `url_uri` decoded rows | 3,152,672 | **2,136,992** | 7,145,798 | Reference |
| Frequent `url_uri` logical Parquet bytes | 539,222,523 B | **343,150,980 B** | 1,362,078,255 B | Met: ≤420 MB |
| 12-case batch, cold | 5.41011 s (1.75×) | **4.38823 s (2.15×)** | 9.42577 s | Met: ≤4.8 s, ≥1.9× |
| 12-case batch, warm | 4.26218 s (1.97×) | **3.23494 s (2.59×)** | 8.36462 s | Met: ≤3.8 s, ≥2.2× |

Times are medians of three source-summed trials. Each speedup uses the
BFI5 control from the same campaign. `FUSE1` kept its 57,892,254 B size;
`FUSE2` grew from 2,896,032 B to 5,848,896 B and accounts for all of the
file-size increase. Frequent URI full-group fallbacks dropped from five
to zero, and logical Parquet reads fell 36.36%. Complete generation
improved 3.06% but did not close the gap to BFI5.
