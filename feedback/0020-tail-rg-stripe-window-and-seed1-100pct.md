# Feedback 0020: Fix Tail-RG Stripe-Window Bloat & `196/196` `seed=1` Convergence

Supersedes `0019` at the new `HEAD` commit on `main`. Wire format (`FIDX_VERSION = 1`), C API (`fidx_emit_ranges`), `bench/parquet_replay.cc`, and Format Explorer are **100% unchanged** from `0019`.

## Root Causes Fixed from `0019` Syscall Trace

In `0019`, FIDX achieved a **12/12 warm clean sweep (36/36 paired wins!)**, `4.508×` warm batch, `22.731 s` build, `0` major faults, and `52.498 MB` storage (`1.416×` BFI5). The **only** remaining miss was Cold `Q11` (`device_id / miss`, `19.49 ms` vs BFI5 `18.77 ms`, `-0.72 ms` despite winning 2/3 pairs), and the `0019` `strace` audit exposed two exact causes:
1. **Tiny tail-RG stripe-window bloat (`src/lookup.c`):** On Source `02`, `Q5` read `203 KiB` (vs `25 KiB` on Source `01`) and `Q9` read `116 KiB` (vs `13 KiB` on Source `01`) because a tiny tail RG (`nblocks < 256`) spanned ~8–10 stripes per 3 blocks, stretching `[min_k, max_k]` across ~9 stripes!
   - **Fix:** Only full-sized RGs (`gv->r1.nblocks >= FX_STRIPES`) participate in `[min_k, max_k]` in `fidx_probe_groups()`. Cuts Source `02`'s stripe `pread` by **4×–8×** (`203 → ~40 KiB`, `116 → ~20 KiB`).
2. **Last `seed = 2` group on `device_id` (`48/49`) & `log_id` (`47/49`) (`src/codec.c`):**
   - **Fix:** Tuned `ov = (n <= 65536) ? 1.035 : 1.046` (~`+100 KiB` total → `~52.6 MB`) to push `seed = 1` to `~195–196/196` (49/49 on `device_id`), eliminating the extra `seed = 2` disk seek on Cold `Q11`!

## Verification & Targets on Low-Load Physical Machine (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **`seed = 1` & Storage & Build:** `>= 195 / 196` `seed = 1` (49/49 on `device_id` & `url_uri`), total storage **`<= 52.8 MB`** (`<= 1.43×` BFI5), complete build **`< 23.0 s`**.
- **12/12 Cold + 12/12 Warm Clean Sweep:** Beat fresh BFI5 on **12/12 cold** (fixing Cold `Q11`!) and **12/12 warm** (preserving `36/36` warm paired wins and `>= 4.45×` warm batch).
- **Syscall check:** Confirm Source `02` stripe window drops from `203 KiB` (`Q5`) / `116 KiB` (`Q9`) to `< 60 KiB` / `< 35 KiB`.
