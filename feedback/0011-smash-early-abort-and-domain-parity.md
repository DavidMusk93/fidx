---
id: "0011"
title: "Real-Corpus Re-Run: Smash-16 Cost-Weighted Ribbon + Early-Abort Reader + Domain Replay Parity"
status: proposed
priority: P0
area: [wire-format, lookup, build, io, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Cut total storage from 55.85 MB -> ~51-52 MB (~1.39x BFI5, 6.3x smaller than Old FIDX), bring domain warm & cold miss to parity with BFI5, and cut warm miss CPU work 2x-3x via early-abort fp planes"
compat: "Final-stage FIDX v1 Smash-16 Cost-Weighted 64-Bit Ribbon (8..15-bit RIBBON1 + 4..64-bit RIBBON2)"
---

# 0011: Real-Corpus Re-Run — Smash-16 Cost-Weighted Ribbon + Early-Abort Reader + `domain` Replay Parity

## Summary

`0010` ([entropy-ribbon-vs-bfi5/report.md](../docs/reports/2026-12-09/entropy-ribbon-vs-bfi5/report.md)) cut storage to **55.85 MB (`1.506×` BFI5)** and **100.5 KB** on `domain` (`23.94×` smaller than BFI5) with **702/702 exact oracle parity**, and isolated the two remaining replay overheads on `domain`:
1. **Warm `domain` (+10–12% at identical Parquet bytes):** `refine()` still called `visitDictionary()` to decompress & decode the dictionary page before `visitValues()` decoded the same dictionary page a second time, even though FIDX already pruned non-matching RGs.
2. **Cold `domain` miss (`13.7 ms` vs. BFI5 `8.2 ms`, despite FIDX `lookup_s = 1.61 ms` vs. BFI5 `4.04 ms`):** `main()` eagerly copied the 102 KB `PAGE_MAP` from the tail of `.fidx` before probing, even on 0-hit misses.

`main` now ships both replay fixes plus two number-theory / information-theory upgrades (single `FIDX_VERSION = 1`, zero legacy, zero threads):
1. **Lazy `PageMap` loading + skip redundant `visitDictionary()`** on `FIDX_EQ` probes in `bench/parquet_replay.cc`.
2. **Smash-16 Ribbon** (`ov = 1.05×` for `n <= 65k`, `1.06×` for `n > 65k`): smooths boundary variance in `fx_ribbon_row()` for tighter storage with `seed=1` convergence.
3. **Cost-weighted `fp_bits`**: `fp8` (`0.39%` FPR — 2.5× tighter than BFI5) on cheap `<=14`-page columns (`domain`, `device_id`, `log_id`) and `fp9` (`0.195%` FPR) on expensive `>14`-page `url_uri`.
4. **Factorized early-abort `RIBBON1` probe**: checks top 4 `fp` bit-planes first (rejects 93.75% of misses in 4 `POPCNT`s) and remaining `fp` planes next, never evaluating `blk_bits` planes on misses.

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0010` Entropy Ribbon | Tide BFI5 v2 | Target for `0011` Smash + Early-Abort |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `55.85 MB` (`1.51×`) | `37.08 MB` | **`<= 53 MB` (`<= 1.43×` BFI5)** |
| `domain` warm `sample_hit` / `sample_hot` | `178.8 / 255.6 ms` | `159.6 / 233.2 ms` | **Parity (`<= 165 / <= 240 ms`)** |
| `domain` cold `miss` | `13.71 ms` | `8.21 ms` | **`<= 9.5 ms`** (lazy `PAGE_MAP`) |
| `url_uri`, `log_id`, `device_id` cold miss | `14.0 / 14.4 / 14.3 ms` | `27.3 / 83.3 / 18.2 ms` | **`<= 12 ms`** (lazy `PAGE_MAP`, beat BFI5 on all 3) |
| 12-case batch (cold / warm) | `4.21 s / 3.34 s` | `9.42 s / 8.47 s` | **`<= 4.1 s / <= 3.25 s` (`>= 2.3× / >= 2.6×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns, 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0010`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on all 9 `.fidx` artifacts.
4. Publish under `docs/reports/<date>/smash-ribbon-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after landing Smash-16 `1.05×/1.06×`, cost-weighted `fp8`/`fp9`, factorized early-abort `fp` planes, lazy `PageMap`, and zero-redundant-`visitDictionary`.
