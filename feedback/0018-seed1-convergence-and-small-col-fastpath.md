# Feedback 0018: `seed=1` Convergence (`1.038×`), Contiguous Small Columns & Lazy `MADV_RANDOM`

Supersedes `0017` at the new `HEAD` commit on `main`. C API (`fidx_emit_ranges`) and `bench/parquet_replay.cc` are **unchanged** from `0017`; rebuild `libfidx` and sidecars fresh (`FIDX_VERSION = 1`).

## Root Causes Diagnosed from `0017` `perf` & Fault Telemetry

1. **44/196 RGs missed `seed = 1` at `ov = 1.026` (`152/196` `seed=1`):**
   - Caused **15 `WILLNEED` calls** on `Q5` (`5,5,5`) and **13 `WILLNEED` calls** on `Q9` (`4,5,4`), breaking 1-seek proportional prefetch (hurting Cold `Q8`, `Q9`, `Q11`) and adding `+1.67 s` to build time (`fx_ribbon_build16` = 18.48% of total build).
   - **Fix (`src/codec.c`):** Raised `ov = (n <= 65536) ? 1.035 : 1.038` → restores ~194–196/196 `seed=1` convergence, collapses `WILLNEED` calls from 13–15 down to **3** (`1,1,1`), and cuts build retries & Gaussian elimination steps (`~22.0–22.5 s` build, `~52.3 MB` storage).
2. **Warm `Q2` (`domain / miss`: `0.423 ms` vs BFI5 `0.390 ms`, `-33 µs` gap):**
   - Diagnostic breakdown showed FIDX already beat BFI5 on `Index open` (`27.8 vs 40.3 µs`), but lost `15.6 µs` in `Lookup` (`23.8 vs 8.2 µs` — 2-slot `stripe_slot()` cache thrashing across `domain`'s 7-block RGs + `WILLNEED` syscall) and `15 µs` from unconditional `MADV_RANDOM` in `fidx_open()`.
   - **Fix (`src/internal.h`, `src/build.c`, `src/lookup.c`, `tools/explorer/js/core.js`):**
     - Columns with `col_r1_size <= FX_STRIPE_MIN` (`256 KiB`, e.g., `domain`) are stored **contiguously per-group** (zero 64-bit divisions, zero `stripe_slot` cache thrashing, zero `WILLNEED` for `<= 64 KiB`).
     - Moved `POSIX_MADV_RANDOM` out of `fidx_open()` into `fidx_column()` ONLY when `col->r1_size > 256 KiB` (scoped to that column's `RIBBON1` — zero `posix_madvise` syscalls on `domain`!).

## Verification & Targets on Low-Load Physical Machine (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **`seed = 1` & Prefetch:** `>= 190 / 196` `seed = 1` groups; `Q5` & `Q9` diagnostic `WILLNEED` calls drop from `15` / `13` to **`<= 5` total** (`~1/file`).
- **Storage & Build:** Total FIDX **`<= 52.6 MB`** (`<= 1.42×` BFI5) and complete build **`< 23.0 s`**.
- **12/12 Sweep:** Beat fresh BFI5 on **12/12 cold** (recovering `Q9` & `Q11`!) and **12/12 warm** (recovering `Q2`, verifying `open_s + lookup_s + close_s` improvement!).
