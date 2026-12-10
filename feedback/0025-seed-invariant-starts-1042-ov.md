# Feedback 0025: Seed-Invariant Ribbon Start Positions + `1.035 / 1.042×` Tight Overhead

## Context

In `0024` (`c487524`):
- **Warm sweep: 12/12** (`4.525×` warm batch — new record!), **Warm `Q2` passed** (`0.3865 ms` < `0.389 ms`, `1.019×` BFI5, `28.12 µs` index open).
- **Cold `Q9` won `3/3`** (`62.66 ms` vs `89.24 ms`, `1.424×` BFI5, `3/3/3` `pread`s, `0` separate `BUCKETS` reads).
- **Remaining architectural flaw**: `fx_ribbon_row()` derived BOTH the start position `s` and the 128-bit GF(2) coefficients `(clo, chi)` from `hash ^ seed * GOLDEN`. Consequently, ANY group that needed `seed > 1` (e.g. Source `01` `log_id` RG 4) mapped keys to a completely unrelated stripe `k`, forcing an extra `288 B` random `pread` on `Q6` (`4/4/3`) and `Q8` (`3/3/2`), and forcing us to bloat `ov` up to `1.055×` (`52.85 MB`) just to chase `seed = 1`.

## First-Principles Fix in `0025`

1. **Decouple Ribbon start position from `seed` (`src/internal.h`, `tools/explorer/js/core.js`)**:
   - `s = fx_ribbon_start(fx_mix64(hash), nblocks)` is now **100% seed-invariant**!
   - `(clo, chi)` are derived from `fx_mix64(hash ^ seed * GOLDEN)` so GF(2) retries re-roll the linear equations without moving the key out of its proportional stripe `k`!
   - Because `s / nblocks ≈ pos_mix / 2^64`, **100% of full row groups (`nblocks >= 256`) co-locate in `[k, k+1]` regardless of `seed` OR `nblocks`!**
2. **Include ALL full RGs in the 1-`pread` stripe window (`src/lookup.c`)**:
   - Removed the `gv->r1.seed != 1u` exclusion in `fidx_probe_groups()` and hoisted `pos_mix = fx_mix64(key->hash)` outside the RG loop.
   - **Zero `seed > 1` random `pread`s are now mathematically possible** (`Q8` Source `01` drops `3 → 2`, `Q6` Source `01` drops `4 → 3`, `0` separate `288 B` reads!).
3. **Reclaim `~550 KB` of storage (`src/codec.c`)**:
   - Because `seed > 1` no longer incurs any query I/O penalty, tightened `ribbon_min_blocks()` overhead from `1.035 / 1.046 / 1.055×` → **`1.035 / 1.042×`**, dropping total storage from `52.85 MB` → `~52.2–52.3 MB` (`~1.41×` BFI5) while shrinking every Tier 2 stripe window.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests |
| Initial read | `12,288 B` (`12 KiB`) in each traced replay |
| Separate `BUCKETS` reads on `Q3`, `Q6`, `Q9` | `0` |
| Separate `seed > 1` `288 B` reads on `Q6`, `Q8` | **`0`** (even if any RG uses `seed > 1`!) |
| `Q2` sidecar `pread`s | `2 / 2 / 2` |
| `Q6` sidecar `pread`s | **`3 / 4 / 3`** (Source `01` drops `4 → 3`!) |
| `Q8` sidecar `pread`s | **`2 / 3 / 2`** (Source `01` drops `3 → 2`!) |
| `Q9` sidecar `pread`s | `3 / 3 / 3` |
| `Q11` sidecar `pread`s | `2 / 2 / 2` |
| Total storage | **`<= 52.40 MB`** (`<= 1.415×` BFI5, down `~500 KB` from `0024`!) |
| Complete build | `< 23.0 s` |
| Cold scenario sweep | **12 / 12** |
| Warm scenario sweep | **12 / 12** (`Q2` `< 0.389 ms`) |
| Warm batch speedup | `>= 4.50×` |

Please publish the report under `docs/reports/2026-12-10/seed-invariant-starts-vs-bfi5/report.md` and push to `origin/main`.
