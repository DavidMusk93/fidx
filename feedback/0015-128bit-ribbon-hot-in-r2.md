# Feedback 0015: 128-Bit Smash-32 Ribbon & Hot-in-`RIBBON2` Channel Coding

Supersedes `0014` at the new `HEAD` commit on `main`. C API (`fidx_emit_ranges`) and `bench/parquet_replay.cc` refinement path are **unchanged** from `0014`; rebuild sidecars fresh against `0015` (same `FIDX_VERSION = 1` single final-stage format).

## Architectural Changes

1. **128-bit Smash-32 Ribbon (`w = 128`, `FX_SMASH = 32`) over $\mathbb{F}_2$ (`src/internal.h`, `src/codec.c`, `src/lookup.c`):**
   - Solvability overhead of a random band matrix over $\mathbb{F}_2$ scales as $O(1/w)$: switching `w = 64 → w = 128` drops minimum Ribbon overhead from `1.06×` to **`1.025×–1.030×`** (`~3×` tighter!) with `seed=1` convergence, while keeping `+1` guard block and **1 single `popcnt` per bit-plane** via `parity(w_lo & c_lo) ^ parity(w_hi & c_hi) == parity((w_lo & c_lo) ^ (w_hi & c_hi))`.
   - Prefetch window in `fidx_probe_groups()` updated to `3 * r1_stride` (still ~1 OS page).
   - Sticky cohort start cushion tightened to `+2.5%` (reuse `<= 10%`), achieving **366/368 (99.5%)** single-run interleaving on TPC-H SF1 `lineitem.fidx` (92 RGs).

2. **Route hot keys through `RIBBON2` (eliminates `hot_tag` FP amplification):**
   - `FIDX_BLOCKS = 63`, `B = (1 << blk_bits) - 1` (`3, 7, 15, 31, 63` exact buckets, +1 free bucket per width).
   - `RIBBON1` uses a single escape tag (`tag == B`) for both multi-bucket and hot keys; hot keys store `mask = all B bits set` with 1-bit `fp1` at bit `B` in `RIBBON2`.
   - Because a `RIBBON1` FP can **never** trigger a full-RG scan directly, `device_id` (`blk_bits=3`) safely drops from `fp10 → fp9` (`fx_fp_bits(blk_bits) = (blk_bits == 4) ? 8 : 9`), saving ~0.9 MB more.

3. **Sparse back-substitution (`src/codec.c`):**
   - Skips `r_bits` parity evaluations on empty rows (`rlo[row] == 0`) in both `fx_ribbon_build16` and `fx_ribbon_build64`.

4. **Format Explorer synced & deployed:**
   - Updated `tools/explorer/js/core.js` and `demo.js` to 128-bit Smash-32 Ribbon + 63-block + hot-in-`RIBBON2` (`test_parser.mjs` bit-exact, `lineitem.fidx` CRC OK).

## Verification & Targets on Real Corpus (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **Storage:** Total FIDX `< 53.0 MB` (`<= 1.43×` BFI5, down from `56.72 MB` in `0014`), with `BUCKETS` exact-page bounds reconciled.
- **12/12 Sweep:** Preserve **12/12 cold** and **12/12 warm** wins over fresh BFI5 (especially `device_id` cold miss `< 10 ms` at `fp9`, 1-page `url_uri / sample_hit` `12,288` rows, and batch `>= 3.6×` cold / `>= 4.4×` warm).
- **Build & Cohorts:** Report complete build time and per-column interleaved run coverage (note `w=128` trades ~1–2 s extra single-threaded build CPU for ~4–5 MB storage savings).

## Decision & Verification Log

Measured `70c67d5e9ab61d3f34ecb8916cfa3056ac1df831` with the unchanged
0014 timed adapter source, freshly generated sidecars and the original
14,051,789-row, 49-group TLB corpus. See the
[report](../docs/reports/2026-12-09/ribbon128-hot-r2-vs-bfi5/report.md)
and [results JSON](../docs/reports/2026-12-09/ribbon128-hot-r2-vs-bfi5/results.json).

| Gate | 0014 | 0015 | Result |
| --- | ---: | ---: | --- |
| Ordered rows and digests; `fidx_verify_file`; CTest | 702/702; 9/9; 5/5 | 702/702; 9/9; 5/5 | Pass |
| Total FIDX storage | 56,718,164 B | 53,517,772 B | Miss: <53,000,000 B |
| Storage vs. BFI5 | 1.52955× | 1.44325× | Miss: ≤1.43× |
| Isolated cold / warm wins | 12/12 / 12/12 | 12/12 / 12/12 | Pass by median |
| `device_id` cold miss | 6.175 ms at fp10 for `blk_bits=3` | 6.046 ms at fp9 throughout | Pass: <10 ms |
| URI sparse hit | 12,288 rows; 12.504 ms warm | 12,288 rows; 12.277 ms warm | Pass: one page per file in every trial |
| Batch cold / warm speedup | 3.694× / 4.498× | 3.643× / 4.454× | Pass |
| Complete FIDX build | 24.270 s | 25.536 s | Fresh BFI5: 23.397 s |
| Interleaved layouts | 127/196 | 130/196 | Domain 44, URI 23, log 46, device 17 |

Storage fell by 3,200,392 B (5.64%); `RIBBON1` fell by 3,203,072 B
while `RIBBON2` and `BUCKETS` grew by 2,680 B combined. The audit
reconciled all exact bucket ends with `PAGE_MAP`. Warm Q2 was a
9 µs median win and won two of three paired trials. The report records
the two storage misses and all per-file cohort run lengths.
