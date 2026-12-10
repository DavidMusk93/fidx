# Feedback 0022: Tier 1a Tiny RGs Before Tier 1b Small Columns + 8 KiB Open

Supersedes `0021` at the new `HEAD` commit on `main`. C API (`fidx_emit_ranges`) and `bench/parquet_replay.cc` are **unchanged** from `0021`; rebuild `libfidx` and sidecars fresh (`FIDX_VERSION = 1`).

## First-Principles Root Cause Exposed by `0021`

In `0021`, placing tiny RGs in Tier 1 collapsed Source `02` Cold `Q11` by **27×** (`27.85 → 1.03 ms`, `6×` faster than BFI5!) and eliminated all three `72 B` random seeks (`35/36` cold paired wins, `4.515×` warm batch). However, raising `fidx_open()`'s `init_read` from `8 KiB → 64 KiB` caused `fidx_open()` to copy unused `domain` (`33 KiB`) and Tier 2 bytes (`28–35 KiB`) on every open — adding `+28.8 µs` to `fidx_open()` on Warm `Q2` (`0.404 vs 0.385 ms`) and extra disk blocks on Cold `Q11` (`19.044 vs 18.822 ms`, `-0.222 ms`).

## First-Principles Fix (`0022`)

1. **Order Tier 1a (tiny RGs `< 256` blocks, ~0–1 KiB) BEFORE Tier 1b (small columns `<= 256 KiB`, e.g., `domain`) and restore `8 KiB` `fidx_open()` (`src/build.c`, `src/lookup.c`, `tools/explorer/js/core.js`):**
   - `[0 .. 3.8 KiB]`: Header + Sections + `ROWS` + `COLUMNS`
   - **Tier 1a** (`[3.8 .. ~4.7 KiB]`): ALL tiny RGs (`< 256` blocks) from striped columns — **100% captured inside the `8 KiB` `fidx_open()` `pread()`** (zero extra syscalls, zero random `72 B` seeks on `Q5`/`Q8`/`Q9`/`Q11`, and **8× less cold `fidx_open()` read** on `Q11`!).
   - **Tier 1b** (`[~4.7 .. 38 KiB]`): Small columns (`domain` `28–35 KiB`) — read on demand ONLY when `fidx_column("domain")` is called (restores `0020`'s `12.1 µs` `fidx_open()` + `14.4 µs` `fidx_column()` = `26.5 µs` → **3/3 Warm `Q2` wins**!).
   - **Tier 2:** 256 proportional stripes of full RGs (`>= 256` blocks).
2. **Last 2 `seed = 2` groups on `log_id` (`src/codec.c`):**
   - `ov = (n <= 65536) ? 1.035 : (n <= 250000 ? 1.046 : 1.050)` (~`+43 KiB` total) targeting `196 / 196` `seed = 1`.

## Verification & Targets on Low-Load Physical Machine (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **Syscall proof:** `Q5` & `Q11` = **`2 / 2 / 2`** sidecar `pread` calls (with `8 KiB` initial read and **0** targeted `72 B` reads on Source `02`); `Q2` = `2 / 2 / 2` (`8 KiB` open + exact `domain` read).
- **`seed = 1`, Storage, Build:** `>= 195 / 196` `seed = 1`, storage `<= 52.8 MB` (`<= 1.43×` BFI5), build `< 23.0 s`.
- **12/12 Cold + 12/12 Warm Clean Sweep:** Beat fresh BFI5 on **12/12 cold** (fixing Cold `Q11`!) and **12/12 warm** (recovering Warm `Q2` `3/3`, `36/36` warm paired wins, `>= 4.45×` warm batch).
