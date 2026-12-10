# Feedback 0026: 512 Proportional Stripes (`FX_STRIPES = 512`) + Tight `1.032 / 1.036×` Overhead + Instant Retry Bump

## Context

In `0025` (`8f1bb5d`) + AVX-512 back-sub (`d9bdfc8`):
- **Warm sweep: 12/12 (`36/36` paired wins — 100% perfect!), `4.511×` warm batch, `Q2 = 0.387 ms` (`3/3` wins)!**
- **Cold sweep: 11/12 (`34/36` paired wins), `2.839×` cold batch** (`Q6 = 47.7 ms`, `Q8 = 44.9 ms`, `Q9 = 52.3 ms`; only `Q11` missed median by `0.060 ms`: `18.917 vs 18.857 ms`).
- **Build: `22.434 s`** (`-0.50 s` from AVX-512 8-plane back-sub).
- **Storage: `52.495 MB` (`1.4157×` BFI5)** — just `95 KB` above the `52.40 MB` / `1.415×` target.
- **Two clear first-principles wins exposed by `0025` telemetry:**
  1. **Stripe granularity (`256 → 512`)**: At `256` stripes, `Q11` Source `03` read `39.5 KiB` (3 stripes), `Q8` read `28–58 KiB`, and `Q5` read `25–48 KiB`. Doubling to **512 proportional stripes** cuts every Tier 2 `pread` by **~40–50%** with **0 extra bytes on disk** and **0 extra syscalls** (local TPC-H `lineitem` 92-RG warm index latency dropped **3.1×**: `779 → 251 µs`, **`1,019.9×` e2e**!).
  2. **Wasted retries under seed-invariant starts**: `0025`'s `seed_histograms` showed all 4 retry groups jumped directly `seed = 1 → 5`, wasting 3 full Gaussian eliminations at identical `nblocks` before `attempt % 4 == 0` bumped `nblocks += nblocks/64`. Bumping `nblocks += nblocks/128` (`+0.78%`) immediately on `attempt > 0` eliminates wasted retries, halves retry bloat, and lets base `ov` tighten to **`1.032 / 1.036×`** (`~-300 KB` total storage → **`~52.15 MB`**, **`~1.406×` BFI5**!).

## Changes in `0026`

1. **`src/internal.h` + `tools/explorer/js/core.js`**:
   - Raised `FX_STRIPES` from `256u` → **`512u`** (`fx_stripe_start` `>> 9`, `fx_block_stripe` `<< 9`).
   - All full RGs on the real corpus have `nblocks >> 512` (`device_id ~2,120`, `url_uri ~3,220`, `log_id ~4,600`), so Tier 1a (`3` tiny tail RGs on Source `02`) is unchanged, 0 extra bytes on disk, 0 extra syscalls, and every Tier 2 `pread` shrinks ~40–50%.
2. **`src/codec.c`**:
   - Tightened `ribbon_min_blocks()` base overhead from `1.035 / 1.042×` → **`1.032 / 1.036×`** (`<= 52.3 MB`, `<= 1.41×` BFI5).
   - Replaced `attempt % 4 == 0` (`+nblocks/64`) with immediate `attempt > 0` (`+nblocks/128`, `+0.78%`) in both `fx_ribbon_build16()` and `fx_ribbon_build64()`.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer `test_parser.mjs` |
| Initial read | `12,288 B` (`12 KiB`) |
| Separate `BUCKETS` & `seed > 1` `288 B` reads | `0` |
| Tier 2 stripe `pread` bytes (`Q5`, `Q6`, `Q8`, `Q9`, `Q11`) | ~40–50% smaller than `0025` (e.g. `Q11` Source 03 `39.5 KiB → ~19 KiB`) |
| Total storage | **`<= 52.30 MB`** (`<= 1.410×` BFI5) |
| Complete build | **`<= 22.5 s`** (preserving `d9bdfc8` AVX-512 back-sub) |
| Cold scenario sweep | **12 / 12** (target `>= 2.85×` cold batch) |
| Warm scenario sweep | **12 / 12** (`36/36` paired wins, `Q2 < 0.389 ms`, `>= 4.52×` warm batch) |

Please publish the report under `docs/reports/2026-12-10/512-stripes-1036-ov-vs-bfi5/report.md` and push to `origin/main`.
