# Feedback 0013: Unified Range API, Cost-Weighted `fp_bits`, and Sticky Cohort Interleaving

Supersedes `0012` at the new `HEAD` commit on `main`.

## Changes Made

1. **Single final-stage `fidx_emit_ranges()` API (removes compatibility footgun):**
   - Removed the duplicate `fidx_emit_group_ranges()` and replaced `fidx_emit_ranges()` with:
     ```c
     uint32_t fidx_emit_ranges(const fidx_reader *reader, uint32_t group, uint32_t group_rows,
                               uint64_t block_mask, fidx_range_emit_fn emit, void *ctx);
     ```
   - Pass non-NULL `reader` for single-column masks (`fidx_lookup_blocks` / `fidx_probe_groups`, automatically exact-page `BUCKETS` aware), or `NULL` for multi-column `fidx_and_blocks` (uniform 62-bit canonical mask).
   - Updated `bench/parquet_replay.cc`, `tests/dst.c` (added uneven exact-page `BUCKETS` + cross-column AND test), and Format Explorer (`tools/explorer/js/core.js`, `app.js`, `demo.js`) so Explorer also decodes `BUCKETS` into exact row ranges.

2. **Cost-weighted `fx_fp_bits(blk_bits)` (eliminates `device_id` 300k-row miss FP tail):**
   - `blk_bits == 0` (`domain`): `fp9` (`0.195%` FPR, `+10 KB` total)
   - `blk_bits <= 3` (`device_id`, coarse 6-bucket RGs where 1 FP decodes 50k–300k rows): `fp10` (`0.098%` FPR, `4×` fewer FPs)
   - `blk_bits == 4` (`log_id`, 14 buckets): `fp8` (`0.391%` FPR, unchanged)
   - `blk_bits >= 5` (`url_uri`, 30–62 exact pages): `fp9` (`0.195%` FPR, unchanged)

3. **Sticky cohort `nblocks` reuse in `fidx_col_writer` + `ribbon_init_blocks()`:**
   - Replaced blind `nb >= 2048` 256-block rounding with sticky per-column `prev_r1_nblocks` reuse (reuses previous RG's `nblocks` whenever it fits with `<= 8.3%` overhead; new runs start with a `+2.5%` cushion).
   - Local TPC-H SF1 `lineitem.fidx` (92 RGs) jumped to **364 / 368 (98.9%)** group-columns packed into interleaved runs (`l_orderkey`: 91/92 in 1 run, `l_shipdate` & `l_suppkey`: 92/92 in 1 run).

## Verification & Targets on Real Corpus (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, and verify no `fidx_emit_group_ranges` symbol remains.
- **Cold misses:** `device_id` cold miss `< 12 ms` (eliminating the `23.45 ms` / 300k-row FP regression from `0012`); `domain` and `log_id` cold misses stay `< 8 ms`.
- **Interleaved cohort coverage:** Report run lengths per column; expect `>= 150 / 196` groups interleaved (up from `67 / 196` in `0012`), especially on `device_id` and `url_uri`.
- **URI sparse hit & Batch:** Preserve 1-page `url_uri / sample_hit` (`12,288` decoded rows, `<= 16 ms` warm, `> 50×` BFI5) and batch speedup (`>= 2.75×` cold, `>= 3.1×` warm).
