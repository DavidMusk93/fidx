---
id: "0010"
title: "Real-Corpus Re-Run: Entropy-Optimal Per-Group blk_bits Ribbon + Low-Cardinality domain Fix"
status: done
priority: P0
area: [wire-format, lookup, build, io, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Cut real-corpus storage from 65.71 MB -> ~54-56 MB (~1.50x BFI5, 5.8x smaller than Old FIDX), fix domain double-dictionary read & cold miss (14.5 ms -> <=9 ms), and keep 2.2x+ cold / 2.5x+ warm batch win"
compat: "Final-stage FIDX v1 Entropy-Optimal 64-Bit Ribbon (9..15-bit RIBBON1 + 4..64-bit RIBBON2)"
---

# 0010: Real-Corpus Re-Run — Entropy-Optimal Per-Group `blk_bits` Ribbon + `domain` Fix

## Summary

`0009` ([report](../docs/reports/2026-12-09/ribbon64-madv-vs-bfi5/report.md))
beat Tide BFI5 v2 on the three high-cardinality cold misses and the
12-case batch. Two gaps motivated this rerun:
1. **Fixed block width:** 0009 used six block bits in every populated
   group even when a chunk had only a few Parquet data pages.
2. **Domain costs:** the dictionary-only refinement path could request
   the dictionary for rejection and then again to decode selected pages.
   The domain cold miss took 14.49 ms; the old batch advice path
   requested primary windows by group even for a small column.

`main` now fixes both cleanly (single `FIDX_VERSION = 1`, zero legacy, zero threads):
1. **Variable block width per group** (`fidx_col_writer_set_page_hint`):
   `RIBBON1` uses `9 + blk_bits` bit planes. A nonzero `blk_bits` allows
   `1 << blk_bits` planes in `RIBBON2`; zero bits use a 9-bit group filter
   without a secondary table. The actual widths depend on page counts.
2. **Single-span `WILLNEED` for small columns (`<= 256 KiB`)** in `fidx_probe_groups()`.
3. **Zero double-dictionary-read** in `bench/parquet_replay.cc` `refine()` (reuses `dict_buf` in memory).

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0009` Ribbon64 | Tide BFI5 v2 | Target for `0010` Entropy Ribbon |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `65.71 MB` (`1.77×`) | `37.08 MB` | **`<= 57 MB` (`<= 1.55×` BFI5)** |
| `domain` storage | `0.65 MB` | `2.40 MB` | **`<= 0.15 MB` (>16× smaller than BFI5)** |
| `domain / miss` (cold) | `14.5 ms` | `8.5 ms` | **`<= 9.5 ms`** (single-span prefetch) |
| `domain / sample_hit` & `hot` (warm) | `179.2 / 257.7 ms` | `154.8 / 243.7 ms` | **Parity with BFI5 (0 double dict reads)** |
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
- **2026-12-09**: Executed at `06e79f3ad4e898116faea20df540cae46b832e9e`.
  The pinned SDK build passed all five CTest cases. All 702 replay
  records matched exact ordered rows and digests, and all nine FIDX files passed
  `fidx_verify_file`. See the [report and evidence](../docs/reports/2026-12-09/entropy-ribbon-vs-bfi5/report.md).

| Metric | 0009 Ribbon64 | 0010 Entropy Ribbon | Fresh BFI5 | Target result |
| --- | ---: | ---: | ---: | --- |
| Complete sidecars | 65,705,316 B | **55,849,772 B** | 37,081,536 B | Met: 55.85 MB, 1.506× |
| Domain column | 647,846 B | **100,470 B** | 2,404,789 B payload | Met: 0.100 MB, 23.94× smaller |
| Warm domain `sample_hit` | 179.162 ms / 7,168,254 B | **178.767 ms / 6,816,004 B** | 159.632 ms / 6,816,004 B | Read bytes match; latency slower |
| Warm domain `sample_hot` | 257.722 ms / 10,523,113 B | **255.579 ms / 9,994,795 B** | 233.194 ms / 9,994,795 B | Read bytes match; latency slower |
| Cold domain miss | 14.486 ms | **13.710 ms** | 8.212 ms | Missed: >9.5 ms |
| Cold URI/log/device misses | 13.014 / 14.574 / 13.038 ms | **13.987 / 14.446 / 14.279 ms** | 27.336 / 83.325 / 18.195 ms | Met: ≤15 ms and faster |
| Cold batch | 4.166846 s | **4.208818 s (2.239×)** | 9.422950 s | Both targets missed |
| Warm batch | 3.300126 s | **3.339900 s (2.537×)** | 8.473460 s | Both targets missed |

All 49 `domain` groups use `blk_bits=0`. `device_id` and `log_id` use
mostly 3 and 4 bits respectively, and URI mostly 6. The build-time
dictionary-only shortcut does not fire in this revision's recording path;
actual widths here follow the data-page counts. Reuse of the dictionary
buffer during replay is active and reduced logical data bytes.
