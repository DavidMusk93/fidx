# Feedback 0027: Progressive Per-Stripe FP/BLK Bit-Plane Separation + `FX_TINY_BLOCKS = 256` + `1.032 / 1.038×`

## Context

In `0026` (`e46b320`):
- **12/12 cold + 12/12 warm clean sweep**, **`36/36` warm paired wins**, **Warm `Q2 = 0.3786 ms`** (all-time best!), **Warm `Q8 = 0.397 ms` (`128.5×` BFI5)**, **Storage = `52.219 MB` (`1.4082×` BFI5)**, **Tier 2 `pread` bytes dropped `49.3%` in aggregate** (`Q11` `-70.1%`, `Q5` `-62.0%`, `Q9` `-50.7%`), `702/702` exact parity, `588/588` Explorer native parity, strict GCC 8 0 warnings.
- Two clear items to fix + our first information-theoretic compression upgrade (Optimization #1 — Bit-Plane Separation):
  1. **Fix `0026` Tier 1a cutoff regression**: Using `FX_STRIPES = 512` as the Tier 1a cutoff moved Source `03` RG 9 (`~300` blocks) into Tier 1a (`69.5 KiB`), adding 8 extra prefix-tail `pread`s on `Q3/Q5/Q9/Q11`.
  2. **Optimization #1 — Progressive Per-Stripe Bit-Plane Separation (JPEG2000-style)**:
     - Inside each of the 512 Tier 2 stripes, `0026` interleaved `fp_bits` and `blk_bits` together, so Miss queries (`Q5`, `Q8`, `Q11`) had to `pread` 25%–40% useless `blk_bits` payload (`url_uri` 6/15 = 40%, `log_id` 4/12 = 33%, `device_id` 3/12 = 25%).
     - `0027` splits each Tier 2 stripe `k` into **`[FP planes of all full RGs | BLK planes of all full RGs]`** (**0 extra bytes on disk!**):
       - When `min_k == max_k` (8/9 miss queries!), `fidx_probe_groups()` `pread`s **ONLY the FP half** (`-25%` to `-40%` fewer bytes than `0026`, **-75% to -80% vs `0025`!**), and lazily `pread`s the immediately adjacent BLK half **ONLY if an RG hits** (**0 BLK `pread`s on misses**, **0 disk seek on hits**!).
       - When `min_k < max_k` (multi-stripe), 1 contiguous `pread` covers `[min_k..max_k]` with 0 extra syscalls.
  3. **Tighten retry overhead**: Raised `n > 65k` base `ov` from `1.036 → 1.038` (keeping `<= 52.30 MB` & `<= 1.410×` BFI5 while cutting build retries from 12 → ~4 so build returns `<= 22.5 s`).

## Changes in `0027`

1. **`src/internal.h`**: Decoupled `FX_TINY_BLOCKS = 256u` from `FX_STRIPES = 512u`.
2. **`src/build.c` + `src/lookup.c` + `tools/explorer/js/core.js`**:
   - Per-stripe progressive bit-plane layout (`[FP planes | BLK planes]`) for Tier 2 (`nblocks >= FX_TINY_BLOCKS`), zero extra bytes on disk.
   - `fidx_probe_groups()` reads ONLY FP planes on single-stripe windows (`min_k == max_k`), lazily loading adjacent BLK half once on the first hit RG.
   - Recomputes `stripe_slot(r, k0)` in Stage 3 so 3-stripe spans (`256 <= nblocks < 512`) never read stale cache slots.
3. **`src/codec.c`**: `ov = (n <= 65536u) ? 1.032 : 1.038;` with instant `+nblocks/128` retry bump.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer parser & native range parity (`588/588`) |
| Initial read | `12,288 B` (`12 KiB`) |
| Separate `BUCKETS` & `seed > 1` `288 B` reads | `0` |
| `Q2` / `Q5` / `Q8` / `Q11` sidecar `pread`s | `2/2/2`, `2/3/2`, `2/3/2`, `2/2/2` (Source `03` RG 9 back in Tier 2, 8 extra `0026` preads eliminated!) |
| Single-stripe Miss Tier 2 `pread` bytes (`Q5`, `Q8`, `Q11`) | Further `-25%` to `-40%` vs `0026` (`Q5 ~7.6 KiB`, `Q8 ~9.0 KiB`, `Q11 ~4.8 KiB`!) |
| Total storage | `<= 52.35 MB` (`<= 1.412×` BFI5) |
| Complete build | `<= 22.5 s` |
| Cold scenario sweep | **12 / 12** (`>= 2.80×` cold batch) |
| Warm scenario sweep | **12 / 12** (`36/36` paired wins, `Q2 < 0.389 ms`, `>= 4.50×` warm batch) |

### Diagnostic Request (Outside Timed Runs — For Optimization #3 Cardinality Design)
Please include a small diagnostic table (outside timed runs) reporting per-column **cross-RG key reuse / cardinality** on the 3-source corpus:
- For each of `domain`, `url_uri`, `log_id`, `device_id`: `sum_rg_distinct`, `file_distinct` (per file), `reuse_ratio = sum_rg_distinct / file_distinct`, and `% of distinct keys appearing in >= 3 RGs`.
This will tell us precisely which columns (if any) benefit from cardinality-gated Global Dictionary + Residual Coding (Optimization #3) and where the exact entropy break-even threshold sits.

Please publish the report under `docs/reports/2026-12-10/bitplane-fp-blk-vs-bfi5/report.md` and push to `origin/main`.
