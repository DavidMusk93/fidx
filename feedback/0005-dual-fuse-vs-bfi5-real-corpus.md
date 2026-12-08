---
id: "0005"
title: "Matched 4-Column Real-Corpus Re-Run: Dual Binary Fuse FIDX vs. Tide BFI5 v2"
status: done
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-08
updated: 2026-12-08
target_gain: "6x-8x FIDX storage reduction (~324 MB -> ~40-60 MB, closing the 8.75x gap to BFI5's 37 MB) while preserving 10x-53x sparse-hit speedup and 0.097% FPR"
compat: "Final-stage FIDX v1 Dual 3-Wise Binary Fuse 62-Block Map (FUSE1 + FUSE2)"
---

# 0005: Matched 4-Column Real-Corpus Re-Run — Dual Binary Fuse FIDX vs. Tide BFI5 v2

## Summary

The 2026-12-08 matched four-column study ([bfi5-four-column/report.md](../docs/reports/2026-12-08/bfi5-four-column/report.md)) showed old FIDX `h(r)` beating Tide BFI5 v2 by **2.28×–2.81×** on 12-case batch filtering (and **53.35×** on sparse `uri`, **10.81×** on sparse `log_id`, **44.93×** on `log_id` miss), but costing **324.338 MB** vs. BFI5's **37.082 MB** (**8.75× larger**, 11.73% vs. 1.34% of the 2,765.415 MB indexed chunks).

FIDX `main` has now replaced buckets + postings + 16 B overflow with a **Dual 3-Wise Binary Fuse 62-Block Map (`FUSE1` + `FUSE2`)** at **~2.26 B/distinct key** (verified **5.95× smaller** on TPC-H `orders` and **8.06× smaller** on TPC-H `lineitem`, with `13–19 ns/RG` pure-C warm probe latency and 100% `EXACT_MATCH` parity). `bench/parquet_replay.cc` has been updated to the new `fidx_lookup_blocks` / `fidx_and_blocks` / `fidx_emit_ranges` range-selection API.

This feedback item requests an exact apples-to-apples re-run on the same **3 authentic TLB Parquet files (14,051,789 rows / 49 row groups)** and **4 columns (`log_id`, `device_id`, `domain`, `url_uri`)** to measure the real-corpus storage, build time, and cold/warm filtering delta against the pinned Tide BFI5 v2 baseline.

## First-Principles Delta vs. Prior FIDX Baseline

Old FIDX `h(r)` used per-row-group buckets, postings and 16-byte overflow
entries. The proposal expected Dual Fuse to reduce the complete file to
roughly 40–60 MB by replacing those structures with two `u16` tables:

| Component | Proposed mechanism |
| --- | --- |
| `FUSE1` | Stores a 10-bit fingerprint and a six-bit tag. Tags `0`–`61` select one fine block, `62` delegates hot keys to full-group fallback, and `63` probes `FUSE2`. |
| `FUSE2` | Stores a 16-bit coarse mask for multi-block, non-hot keys, with four fine blocks per coarse bit. |
| Probe | Three `u16` loads and two XORs for a primary lookup. The nominal uniform fingerprint-match probability is `2^-10` (0.0977%). |

The pure-C probe numbers and nominal fingerprint probability were inputs to
the proposal, not measurements from this Parquet panel.

## Baseline to Beat (`docs/reports/2026-12-08/bfi5-four-column/report.md`)

| Metric (3 real TLB files, 14,051,789 rows, 49 RGs) | Old FIDX `h(r)` | Tide BFI5 v2 | Target for Dual-Fuse FIDX |
| --- | ---: | ---: | ---: |
| Complete 4-column files | `324,337,836 B` (11.73%) | `37,081,536 B` (1.34%) | `~40–65 MB` (`1.5%–2.4%`, <=1.8× BFI5) |
| Generation, median paired sum | `24.540 s` | `23.902 s` | `<= 25 s` (no regression) |
| 12-case batch per file, cold | `4.1323 s` | `9.4352 s` | `<= 4.5 s` (maintain >2× win over BFI5) |
| 12-case batch per file, warm | `2.9860 s` | `8.3938 s` | `<= 3.2 s` (maintain >2.5× win over BFI5) |
| Sparse `uri` warm hit | `0.01666 s` (`12,288` rows) | `0.88866 s` (`900,000` rows) | `<= 0.03 s` (>25× faster than BFI5) |
| Sparse `log_id` warm hit | `0.00608 s` (`86,016` rows) | `0.06577 s` (`1,200,000` rows) | `<= 0.015 s` (>4× faster than BFI5) |
| `log_id` warm miss | `0.00111 s` | `0.04992 s` | `<= 0.0015 s` (>30× faster than BFI5) |

## Exact Code & Harness Targets

- `include/fidx.h`, `src/build.c`, `src/lookup.c`, `src/codec.c` — Dual 3-Wise Binary Fuse implementation (already on `main`).
- `bench/parquet_replay.cc` — updated to `fidx_lookup_blocks`, `fidx_and_blocks`, and `fidx_emit_ranges` for range-based page pruning and row refinement.
- `docs/reports/YYYY-MM-DD/dual-fuse-vs-bfi5/` — new self-contained report directory matching the `bfi5-four-column` evidence schema (`report.md`, `results.json`, `source-provenance.json`, `reproduce.md`).

## Execution Protocol & Verification Gates

1. **Pull latest `main`** and build `fidx-parquet-replay` with `-DFIDX_PARQUET_REPLAY=ON` against the pinned Arrow/Parquet SDK and `ctest --output-on-failure` (all 4 DST seeds + `fidx.bench.workload` must pass).
2. **Reuse the exact same 3 TLB Parquet files, 4 columns (`log_id`, `device_id`, `domain`, `url_uri`), and 36 file-local representative queries** (`sample_hit`, `sample_hot`, `miss` per column per file) from `bfi5-four-column`.
3. **Run 3 paired build trials** (alternating arm order) and **3 paired cold + warm replay trials** per file.
4. **Hard correctness gates:**
   - Exact ordered row list and `result_digest` match against the independent full-scan exact oracle on **100% of queries** (0 false negatives, 0 digest mismatches).
   - `fidx_verify_file` passes on every built `.fidx` sidecar.
   - Report per-section byte breakdown (`ROWS`, `COLUMNS`, `FUSE1`, `FUSE2`, `PAGE_MAP`) so we can see how much of the remaining `.fidx` size is `FUSE1` vs. `FUSE2` vs. `PAGE_MAP`.
5. **Commit the report & evidence** to `docs/reports/<date>/dual-fuse-vs-bfi5/` and append measured before/after numbers to the Decision & Verification Log below (set `status: verified` or `done`).

## Decision & Verification Log

- **2026-12-08**: Proposed after landing Dual 3-Wise Binary Fuse 62-Block Map (`91492d0`) and updating `bench/parquet_replay.cc` to `fidx_lookup_blocks` / `fidx_and_blocks` / `fidx_emit_ranges`. Ready for real-corpus execution.
- **2026-12-08**: Executed at `5cd0aaa2b0c053d90ba6f84a46c217b7c51f2a58`. See the [report, section breakdown, and evidence](../docs/reports/2026-12-08/dual-fuse-vs-bfi5/report.md). The pinned SDK build and all five CTest checks passed. All 702 filtering records matched the exact ordered-row oracle and full-scan digests; all nine FIDX builds passed `fidx_verify_file`.

| Metric, trial sums across three files | Old FIDX | Historical BFI5 | Dual Fuse FIDX | Fresh BFI5 | 0005 goal |
| --- | ---: | ---: | ---: | ---: | --- |
| Complete four-column sidecars | 324,337,836 B | 37,081,536 B | **73,942,044 B** | 37,081,536 B | Missed: 73.94 MB and 1.99× BFI5 |
| Generation | 24.54043 s | 23.90231 s | 26.19720 s | 23.73835 s | Missed: >25 s |
| 12-case batch, cold | 4.13233 s | 9.43523 s | 6.09835 s | 9.33844 s | Missed: >4.5 s and 1.53× speedup |
| 12-case batch, warm | 2.98605 s | 8.39382 s | 5.06782 s | 8.62840 s | Missed: >3.2 s and 1.70× speedup |
| Sparse `url_uri` hit, warm | 0.01666 s | 0.88866 s | 0.02346 s | 0.85156 s | Met: ≤0.03 s and 36.30× speedup |
| Sparse `log_id` hit, warm | 0.00608 s | 0.06577 s | 0.00747 s | 0.07091 s | Met: ≤0.015 s and 9.50× speedup |
| `log_id` miss, warm | 0.00111 s | 0.04992 s | 0.00266 s | 0.04906 s | Missed: >0.0015 s and 18.45× speedup |

Timing values are medians of three paired trial sums. The historical times
are references from the original CF container; use the fresh BFI5 column for
the head-to-head speedups. The 4.39× storage reduction is measured from
complete files. `FUSE1` contains 97.49% of the remaining bytes, and the
coarser ranges nearly doubled logical Parquet data reads in the sampled
batch versus old FIDX. This run verified exactness but did not estimate FPR
from its 12 absent representatives. The execution is complete; the table
records which performance goals missed.
