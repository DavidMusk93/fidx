---
id: "0010"
title: "Real-Corpus Re-Run: Entropy-Optimal Per-Group blk_bits Ribbon + Low-Cardinality domain Fix"
status: proposed
priority: P0
area: [wire-format, lookup, build, io, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Cut real-corpus storage from 65.71 MB -> ~54-56 MB (~1.50x BFI5, 5.8x smaller than Old FIDX), fix domain double-dictionary read & cold miss (14.5 ms -> <=9 ms), and keep 2.2x+ cold / 2.5x+ warm batch win"
compat: "Final-stage FIDX v1 Entropy-Optimal 64-Bit Ribbon (9..15-bit RIBBON1 + 4..64-bit RIBBON2)"
---

# 0010: Real-Corpus Re-Run — Entropy-Optimal Per-Group `blk_bits` Ribbon + `domain` Fix

## Summary

`0009` ([ribbon64-madv-vs-bfi5/report.md](../docs/reports/2026-12-09/ribbon64-madv-vs-bfi5/report.md)) beat Tide BFI5 v2 on every high-cardinality cold & warm miss (`13.0–14.6 ms`, `0.38 MB` I/O), sparse hit, and 12-case batch (`2.24×` cold / `2.53×` warm), but exposed two remaining gaps:
1. **Zero-entropy bit padding in storage (`65.71 MB`):** Every column stored 6 block bits (`15`-bit `RIBBON1`) and 64-bit `RIBBON2` even when `domain` only has ~2 pages/RG, `device_id` ~3 pages/RG, and `log_id` ~10 pages/RG.
2. **Low-cardinality `domain` regression:** `refine()` in `bench/parquet_replay.cc` read `chunk.dictionary` **twice** on dictionary-only columns (`visitDictionary` + `gather`), causing `+0.35–0.53 MB` extra reads and 10–15% slower `domain` hit/hot latency vs. BFI5; and `domain` cold miss (`14.5 ms`) issued 49 per-RG `WILLNEED` syscalls on a tiny 161 KB region.

`main` now fixes both cleanly (single `FIDX_VERSION = 1`, zero legacy, zero threads):
1. **Entropy-optimal `blk_bits ∈ {0, 2..6}` per RG** (`fidx_col_writer_set_page_hint`): `RIBBON1` uses `9 + blk_bits` bit-planes (`9..15`), `RIBBON2` uses `1 << blk_bits` bit-planes (`0, 4, 8, 16, 32, 64`). `domain` (`blk_bits=0`) drops to a 9-bit RG filter (`~0.10 MB`, 0 B `RIBBON2`), `device_id` (`blk_bits=3`) uses `12b / 8b`, `log_id` (`blk_bits=4`) uses `13b / 16b`, and `url_uri` (`blk_bits=6`) retains full 62-block precision (`15b / 64b`).
2. **Single-span `WILLNEED` for small columns (`<= 256 KiB`)** in `fidx_probe_groups()`.
3. **Zero double-dictionary-read** in `bench/parquet_replay.cc` `refine()` (reuses `dict_buf` in memory).

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0009` Ribbon64 | Tide BFI5 v2 | Target for `0010` Entropy Ribbon |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `65.71 MB` (`1.77×`) | `37.08 MB` | **`<= 57 MB` (`<= 1.55×` BFI5)** |
| `domain` storage | `0.65 MB` | `2.40 MB` | **`<= 0.15 MB` (>16× smaller than BFI5)** |
| `domain / miss` (cold) | `14.5 ms` | `8.5 ms` | **`<= 9.5 ms`** (single-span prefetch) |
| `domain / sample_hit` & `hot` (warm) | `173.6 / 277.1 ms` | `152.8 / 235.9 ms` | **Parity with BFI5 (0 double dict reads)** |
| `url_uri`, `log_id`, `device_id` cold miss | `13.0 / 14.6 / 13.0 ms` | `25.1 / 83.0 / 18.3 ms` | **Maintain `<= 15 ms` (beat BFI5 on all 3)** |
| 12-case batch (cold / warm) | `4.17 s / 3.30 s` | `9.32 s / 8.33 s` | **`<= 4.1 s / <= 3.25 s` (`>= 2.25× / >= 2.55×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns, 36 queries, 3 paired builds, and 3 paired cold/warm replay trials as `0009`.
3. Enforce **702/702 exact oracle parity** and `fidx_verify_file` on all 9 `.fidx` artifacts.
4. Report per-column `blk_bits` distribution, per-section bytes, `domain` hit/hot/miss latency & Parquet bytes, and cold/warm batch vs. `0009` and Tide BFI5 v2.
5. Publish under `docs/reports/<date>/entropy-ribbon-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after landing entropy-optimal per-group `blk_bits` Ribbon (`0, 2..6`), small-span prefetch, and zero-double-dictionary-read in `parquet_replay.cc` (verified 0 false negatives across all 5 `blk_bits` levels + cross-column `AND`, DST, TPC-H SF1 `EXACT_MATCH`, Explorer parity).
