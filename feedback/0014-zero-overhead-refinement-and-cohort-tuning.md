# Feedback 0014: Zero-Overhead Equality Refinement & Wider Sticky Cohort Interleaving

Supersedes `0013` at the new `HEAD` commit on `main`. Wire format (`FIDX_VERSION = 1`) and C ABI (`fidx_emit_ranges`) are **100% unchanged** from `0013`.

## Root Cause Found in `0013`

In `0013`, FIDX already beat BFI5 on 8/12 warm and 8/12 cold scenarios (including 5.8–6.3 ms cold misses across all 4 columns and 58.0× warm sparse URI hit). The ONLY 4 scenarios where FIDX trailed BFI5 (`Q0: domain/hit`, `Q1: domain/hot`, `Q7: log_id/hot`, `Q10: device_id/hot`) all read the **exact same Parquet bytes** while FIDX's lookup was **61×–166× faster** than BFI5 — yet FIDX lost **8–81 ms** in the Parquet refinement & output assembly layer:
1. `refine()` hashed every single one of the 7.4M–14.05M rows through `std::unordered_map<std::string_view, ...>` even for single-equality queries.
2. `Q10` (`device_id / sample_hot`, 6,945,034 matches) burned **~81 ms** (`elap=579 ms` vs `pq=498 ms`) copying 6.95M rows from `probe.kept` → `candidates[q].rows` → unreserved `hits[q].emplace_back(g, row)`.
3. `visitColumn()` used a 1,024-row batch and checked `if (!kValid || defs[i] == kValid)` on every row even when `read_values == n`.

## Changes Made

1. **`bench/parquet_replay.cc` (mirror into timed adapter):**
   - **Single-equality zero-map fast path** in `refine()`: skips `std::unordered_map` and string hashing completely; uses direct `value.size() == t_len && memcmp(...) == 0` plus a safe **`chunk.dictionary_only` pointer-identity cache (`hit_ptr`)** (1 pointer compare for repeated dictionary hits like `Q10` and `Q1`!).
   - **Zero-copy `direct_hits` emission** for single-term queries (`query.count == 1`): emits `(g, row)` directly into `hits[q]` inside `refine()`, eliminating the `probe.kept` → `candidates[q].rows` → `hits[q]` 6.95M-element double-copy + realloc chain (plus `hits[q].reserve()` for multi-term queries).
   - **All-pages fast path (`selected_rows == chunk.rows`)**: eliminates the per-row `while (local >= end)` page-tracking loop when the full RG is decoded.
   - **Batch length-bitmask pre-filter (`exact_len_mask`)** for multi-query batches (`probes.size() > 1`): skips `exact.find(value)` in 1 cycle when `value.size()` matches no query length.
   - **`visitColumn()` 4,096-row batch** + fast non-null loop when `!kValid || read_values == n`.
2. **`src/codec.c`:**
   - Widened sticky cohort reuse (`+4%` start cushion, `<= 12.5%` reuse) to pack more `device_id` and `url_uri` RGs into interleaved runs without bloating storage.
3. **`src/lookup.c`:**
   - Removed the last stale comment mentioning `fidx_emit_group_ranges`.

## Verification & Targets on Real Corpus (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`.
- **12/12 Sweep Goal (FIDX beats BFI5 on EVERY scenario, cold AND warm):**
  - `Q0` (`domain / sample_hit`): beat BFI5 cold & warm (`< 150 ms` warm, `< 198 ms` cold).
  - `Q1` (`domain / sample_hot`): beat BFI5 cold & warm (`< 235 ms` warm, `< 300 ms` cold).
  - `Q7` (`log_id / sample_hot`): beat BFI5 cold & warm (`< 640 ms` warm, `< 790 ms` cold).
  - `Q10` (`device_id / sample_hot`): beat BFI5 cold & warm (`< 520 ms` warm, `< 680 ms` cold).
  - Preserve all 8 already-winning scenarios (5.8–6.3 ms cold misses, 1-page `url_uri / sample_hit`, `>= 2.85×` cold batch, `>= 3.25×` warm batch).
- **Interleaved cohorts:** Report per-column run lengths (expect `> 114 / 196` groups covered).

## Decision & Verification Log

Benchmarked `200ee424b1e1579c2290c1f39fd142ef49d85488` on the original
14,051,789-row, 49-group corpus against newly built native BFI5 v2.
See the [report](../docs/reports/2026-12-09/zero-overhead-refinement-vs-bfi5/report.md)
and [results JSON](../docs/reports/2026-12-09/zero-overhead-refinement-vs-bfi5/results.json)
for all 24 isolated timings, batch trials and per-file cohort lengths.
The recorded 0013 baseline won 8/12 cold and 9/12 warm; Q1 was already a
warm win. The 0014 sweep compares the median of source-summed trials.

| Gate | 0013 | 0014 | Result |
| --- | ---: | ---: | --- |
| Exact rows and digests; `fidx_verify_file` | 702/702; 9/9 | 702/702; 9/9 | Pass |
| Isolated cold / warm wins | 8/12 / 9/12 | 12/12 / 12/12 | Pass by median |
| Q0 cold / warm | 215.604 / 163.462 ms | 93.683 / 52.467 ms | Pass |
| Q1 cold / warm | 314.682 / 247.702 ms | 136.625 / 75.480 ms | Pass |
| Q7 cold / warm | 808.731 / 666.873 ms | 518.463 / 405.712 ms | Pass |
| Q10 cold / warm | 738.387 / 579.570 ms | 538.844 / 392.887 ms | Pass |
| URI sparse hit | 12,288 rows; 15.735 ms warm | 12,288 rows; 12.504 ms warm | Pass: one page per file in every trial |
| Batch cold / warm speedup | 2.747× / 3.159× | 3.694× / 4.498× | Pass |
| Interleaved layouts | 114/196 | 127/196 | Pass |

Warm Q2 led by about 7 µs on the medians but won only one of three
paired trials. Cohort coverage reached 23/49 for device (up from 11),
21/49 for URI (up from 19), 43/49 for log (up from 40), and 40/49 for
domain (down from 44). Storage rose 1.55% to 56,718,164 B. The SDK
build passed all five CTest checks. The clean rebuild matched both
replays and the static library byte for byte.
