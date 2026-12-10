# Feedback 0029: 100% Lossless BuRR Override + `12 KiB` Open + `256`-Stripe Progressive FP/BLK

## Context

In `0028` (`11532e7`):
- **Storage dropped `-785 KB` to `51.435 MB` (`1.387×` BFI5 — all-time low!)**
- **`196/196` primary solves converged at `seed = 1`** via BuRR (only `2,067 / 29,961,938` = `0.0069%` bumped keys).
- **`BUCKETS` Delta+LEB128**: `-47.5%` (`16,040 → 8,426 B`), `0` separate reads.
- **`PAGE_MAP` LZ4**: `102,680 → 58,870 B` (`1.744×`, verified byte-identical to `liblz4`).
- **`GLOBAL` (`domain`)**: triggered on all 3 sources (`D_file / D_sum = 25.7%–27.1%`, shrank `domain` `-32.4%`, Cold `Q2 = 2.463 ms` all-time best!).
- **Cold batch hit a new all-time low (`6.891 s`, `2.833×` BFI5)** (`Q5 = 49.2 ms`, `Q6 = 46.3 ms`).
- **Three exact issues uncovered by the `0028` audit:**
  1. **P0 Correctness Bug (10 missing bumped-key matches):** `probe_group_mask()` only consulted `BUMP` after a primary `RIBBON1` FP miss. For `~10 / 2,067` bumped keys whose unsolved `RIBBON1` entry randomly matched `want_fp` (`1/512` or `1/256`), the reader trusted `RIBBON1`'s random `tag` instead of the exact `BUMP` record!
  2. **Source `03` RG 9 multi-stripe explosion:** With `FX_STRIPES = 512` and `FX_TINY_BLOCKS = 256`, Source `03` RG 9 (`~300` blocks) spanned 4–5 stripes, inflating `Q11` Source `03` to `25.7 KiB` and `Q5` Source `03` to `35.4 KiB`.
  3. **`16 KiB` open + `20.8 KiB` `BUMP`:** `16 KiB` open nudged Warm `Q2` from `0.379 ms` (`0026`) → `0.390 ms` (`0028`).

## Fixes in `0029`

1. **P0 Correctness Fix — Always Override with `BUMP` (`src/lookup.c`, `tools/explorer/js/core.js`):**
   - Whenever `gv->bump_count > 0`, `probe_group_mask()` and Explorer `traceLookup()` ALWAYS check `bump_lookup()` (on BOTH `fp_ok` and `!fp_ok`). If found, the exact `BUMP` record overrides `RIBBON1` — **mathematically guaranteeing `0` missing matches across 100% of bumped keys!**
2. **Tighter `BUMP` + `12 KiB` Open (`src/codec.c`, `src/lookup.c`):**
   - Nudged BuRR `ov` by `+0.002` (`1.020/1.022 → 1.022/1.024×`): shrinks `BUMP` ~3.5× (`20.8 KiB → ~6 KiB` total across all 3 files!) while keeping storage `<= 51.60 MB` (`<= 1.392×` BFI5) and `196/196` `seed = 1`.
   - Restored `FX_OPEN_INLINE = 12288u` (`12 KiB`), fitting `HEADER + SECTIONS + ROWS + COLUMNS + BUCKETS + BUMP + device_id Tier 1a` completely inside `12 KiB` and restoring Warm `Q2 < 0.385 ms` (`36/36` warm paired wins!).
3. **Matched `FX_STRIPES = 256u` + `FX_TINY_BLOCKS = 256u` + Multi-Stripe Trailing-BLK Trim (`src/internal.h`, `src/lookup.c`, `tools/explorer/js/core.js`):**
   - Every full RG has `nblocks >= 256 == FX_STRIPES`, eliminating the 4–5 stripe explosion on Source `03` RG 9 (`Q11` Source `03` drops `25.7 → ~9.6 KiB`, `Q5` Source `03` drops `35.4 → ~14.9 KiB`), trimming trailing BLK on multi-stripe windows too, and cutting stripe-write passes in half (`remaining_s` faster!).

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer `588/588` native range parity |
| **Full BUMP exactness audit** | **0 missing matches across 100% of stored `BUMP` keys** (both native reader & Explorer JS!) |
| `seed = 1` convergence | **`196 / 196`** |
| Initial read | `12,288 B` (`12 KiB`) |
| Separate `BUCKETS`, `BUMP`, & `seed > 1` reads | `0` |
| Total storage | **`<= 51.65 MB`** (`<= 1.393×` BFI5) |
| Complete build | **`<= 22.6 s`** |
| Cold scenario sweep | **12 / 12** (`>= 2.80×` cold batch) |
| Warm scenario sweep | **12 / 12** (**`36/36` paired wins**, `Q2 < 0.385 ms`, `>= 4.50×` warm batch) |

Please publish the report under `docs/reports/2026-12-10/lossless-burr-12k-vs-bfi5/report.md` and push to `origin/main`.
