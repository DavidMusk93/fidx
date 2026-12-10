# Feedback 0030: Zero Split-Buffer Fallback `pread`s + Lean `fidx_open()`/`GLOBAL` + Fast 256 KiB Tier 2 Write

## Context

In `0029` (`89640f3`):
- **100% lossless BuRR exhaustively proven:** **0 / 6,764 native omissions** and **0 / 6,764 Explorer omissions** across all **1,346 stored BUMP records** (including all 5 FP-collision bumped keys in `0029` and all 10 keys from `0028`).
- **Cold sweep: 12 / 12 scenarios won** (`2.828×` cold batch; Cold `Q2 = 2.354 ms` all-time best; Cold `Q11 = 18.286 ms` beat BFI5 `18.892 ms`).
- **Storage: `51.525 MB` (`1.389×` BFI5)**, **`196/196` `seed = 1`**, `BUCKETS` + `BUMP` 100% inside `12 KiB`, `0` separate `BUCKETS`/`BUMP`/`seed > 1` reads.
- **Three surgical regressions uncovered by `0029` telemetry:**
  1. **12 wasted fallback `pread`s on Source `02` `Q6` and `Q9`:** `load_three_units()` checked `if (all 3 in stripe_buf)` else `if (all 3 in blk_buf)` else `pread_all()`, so when a hit's 3 BLK units spanned `stripe_buf` and `blk_buf`, it fell back to 3 redundant `pread`s for bytes ALREADY in RAM!
  2. **Warm `Q2` missed by `1 µs` (`0.396 vs 0.395 ms`):** `fidx_open()` did 8× `find_section()` scans + 4× cross-TU `fx_parse_pipeline()`, and `fidx_column("domain")` still allocated & parsed `17 * sizeof(fx_group_view)` even though `domain` is `GLOBAL` and never uses `r->groups[]`.
  3. **Build `remaining_s` (`6.34 s`):** Tier 2 FP/BLK write loop used a 64 KiB buffer with per-block flush checks.

## Changes in `0030` (Byte-Identical Wire Format to `0029`!)

1. **Per-unit buffer resolution (`resolve_cached_unit()` in `src/lookup.c`)**:
   - Resolves each of `(o0, o1, o2)` independently across `stripe_buf` and `blk_buf`, eliminating all **12 wasted fallback `pread`s** on Source `02` `Q6` and `Q9`!
2. **Lean `fidx_open()` + Zero-Group-Loop `fidx_column()` for `GLOBAL` (`src/lookup.c`)**:
   - Single-pass `switch` over `sc <= 8` sections (replaces 8× `find_section()`).
   - Inline `"h(r)"` fast-path (avoids 4× cross-TU `fx_parse_pipeline()`).
   - Skips allocating & parsing `gc * sizeof(fx_group_view)` when `col->is_global == true` (zero group loop on `domain`!).
3. **Fast 256 KiB Tier 2 Write Buffer (`src/build.c`)**:
   - 4× larger write buffer (`256 KiB`) with hoisted flush checks per RG/stripe and fast contiguous `memcpy` for `bb == 0`.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer `588/588` native range parity |
| Wire compatibility | Byte-identical sidecars to `0029` (`51,524,720 B`, `1.3895×` BFI5, `196/196` `seed = 1`) |
| Split-buffer fallback `pread`s on `Q6` / `Q9` | **`0`** (down from 12 in `0029`; total traced preads `144 → 132`!) |
| Complete build | `<= 22.8 s` (faster `remaining_s` than `0029`) |
| Cold scenario sweep | **12 / 12** (`>= 2.80×` cold batch) |
| Warm scenario sweep | **12 / 12** (**`36/36` paired wins**, `Q2 < 0.390 ms`, `>= 4.50×` warm batch) |

Please publish the report under `docs/reports/2026-12-10/zero-fallback-lean-open-vs-bfi5/report.md` and push to `origin/main`.
