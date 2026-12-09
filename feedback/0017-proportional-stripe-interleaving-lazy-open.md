# Feedback 0017: 256-Stripe Proportional Interleaving, Lazy Column Open & Physical-Host `perf` Audit

Supersedes `0016` at the new `HEAD` commit on `main`. C API (`fidx_emit_ranges`) and `bench/parquet_replay.cc` are **unchanged** from `0016`; rebuild `libfidx` and sidecars fresh (`FIDX_VERSION = 1` single final-stage layout).

## Root Causes Fixed from `0016` Physical-Host Run

1. **Cold `Q5` (`url_uri / miss`: `126.9 ms` vs BFI5 `104.1 ms`) & Cold `Q9` (`device_id / sample_hit`: `122.2 ms` vs BFI5 `87.8 ms`):**
   - In `0016`, `url_uri` only interleaved 20/49 RGs and `device_id` only interleaved 14/49 RGs, causing ~38–42 separate random 4 KiB disk seeks (`76–84 ms` cold lookup on the physical host!).
   - **Fix — 256-Stripe Proportional Interleaving (`FX_STRIPES = 256`):** Because `fx_ribbon_row()` maps a key's hash to the **same fractional position** $u = x / 2^{64} \in [0, 1)$ across every `seed == 1` RG regardless of `nblocks`, `RIBBON1` now partitions every RG's `(nblocks + 1)` blocks into 256 proportional stripes (`fx_stripe_start(N, k) = (k * N) >> 8`, exact $O(1)$ inverse `fx_block_stripe(N, b) = (((b + 1) << 8) - 1) / N`) and writes all RGs of stripe `k` contiguously.
   - **Result:** **100% of RGs** in every column co-locate into **1 single contiguous `POSIX_MADV_WILLNEED` read per file** (`~25–50 KB`, 1 disk seek instead of ~40!), AND we completely removed the sticky cohort cushion/padding (`ov = 1.025 / 1.026` exact minimum → `196/196` `seed = 1`, saving another **~0.8–1.0 MB**!).
2. **Warm `Q2` (`domain / miss`: `0.417 ms` vs BFI5 `0.392 ms`, `0/3` paired wins):**
   - `fidx_open()` previously `malloc`d and parsed `name` + `groups` for all 4 columns (even the 3 unused ones) and called `posix_madvise` unconditionally.
   - **Fix — Lazy per-column open + inline sections + 2-stripe offset cache:** `fidx_open()` now points `col->name` directly into `mmap`, uses inline `sections[8]`, skips `MADV_RANDOM` for `<= 256 KiB`, and defers group parsing to `fidx_column()` (1 single inline `malloc` + 2-entry $O(G)$ stripe offset cache — zero `256`-stripe precompute loop!).

## Requested `perf` & OS Telemetry (on Low-Load Physical Machine)

Please collect and include in the report/JSON:
1. **Cold `Q5` (`url_uri / miss`) & Cold `Q9` (`device_id / sample_hit`)** (FIDX vs BFI5):
   - `getrusage` / `perf stat` **`major-faults`, `minor-faults`**, `lookup_s`, and `kernel_bytes` (`read_bytes`) to verify the drop from ~40 random seeks to 1 contiguous read per file.
2. **Warm `Q2` (`domain / miss`)** (FIDX vs BFI5):
   - Breakdown of **`open_s` vs `lookup_s` vs `close_s`** (and `perf stat` `cycles`, `instructions`, `syscalls` if available) to confirm FIDX beats BFI5 `3/3`.
3. **Complete Build (1 trial of FIDX):**
   - `perf stat -e cycles,instructions,LLC-load-misses,minor-faults` and **top-10 `perf report` symbols** inside `libfidx.a` / adapter so any remaining build gap vs BFI5's unsynced `20.8 s` is backed by exact hardware counters.

## Verification & Targets on Real Corpus (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **Storage:** Total FIDX **`< 52.0 MB`** (`<= 1.40×` BFI5, down from `52.57 MB` in `0016`).
- **Build:** Complete build **`< 23.0 s`** on the low-load physical host.
- **12/12 Sweep on Low-Load Physical Host:** Beat fresh BFI5 on **12/12 cold** (fixing `Q5` & `Q9`!) and **12/12 warm** (fixing `Q2`!), with **cold batch `>= 3.6×`** and **warm batch `>= 4.45×`**.
