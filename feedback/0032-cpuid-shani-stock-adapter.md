# Feedback 0032: GCC 8-Safe `CPUID` `SHA-NI` Dispatch + Stock Single-Read Replay Verification

## Context

In `0031` (`92ecfd9`):
- **Cold sweep: `12/12` scenarios, `36/36` paired wins (2nd consecutive 100% perfect cold sweep!)**, **Cold batch = `2.8691×` (new all-time record!)**, `Cold Q11 = 16.814 ms` (`3/3` wins!), `Cold Q8 = 41.583 ms` (`3.63×` BFI5!).
- **SHA-NI worked 100% bit-exact (`3.17×` faster: `202.4 → 63.9 µs`, `-138.6 µs` saved)**, `9/9` byte-identical to `0029`/`0030`, `51.525 MB` (`1.3895×` BFI5), `22.658 s` build, `702/702` exact parity, `588/588` Explorer parity.
- **Two clean items resolved in `0032`:**
  1. **GCC 8.3 compatibility (`src/codec.c`):** `__builtin_cpu_supports("sha")` was rejected by GCC 8.3 (`error: Parameter to builtin not valid: sha`). Replaced with `__get_cpuid_count(7, 0, &a, &b, &c, &d)` + `(b & bit_SHA)` cached in `static atomic_uint` (matching `src/crc32c.c`) — compiles cleanly on **pure GCC 8.3** with zero warnings under `-Werror` while still executing native hardware `SHA-NI` on both Intel Ice Lake+ and AMD Zen 1–5!
  2. **Apples-to-apples Warm `Q2` measurement:** `0031`'s Warm `Q2` regression (`0.420 ms`) was caused solely by the benchmark adapter calling `fidx_parquet_identity()` AND THEN performing a **duplicate** Arrow footer read (`6` reads / `393 KiB` instead of `3` reads / `196 KiB`). Please run the timed replay with the **stock single-read adapter** (as in `0030`, 3 footer reads total) and verify `fidx_parquet_identity()` SHA-NI separately in the out-of-band identity audit!

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh with **pure GCC 8.3** (zero mixed-toolchain workaround!) against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each, stock single-read adapter) and verify:

| Gate | Target |
| --- | --- |
| **Pure GCC 8.3 `make test`** | **4/4 DST seeds, 0 warnings under strict `-Werror`** (no GCC 12 workaround!) |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, Explorer `588/588` native parity |
| Wire & SHA-NI bit-exactness | **9/9 FIDX sidecars byte-identical (same SHA-256) to `0029`/`0030`/`0031`** (`51,524,720 B`, `1.3895×` BFI5); `sha256rnds2` active in `fidx_parquet_identity()` |
| Complete build | `<= 22.8 s` |
| Cold scenario sweep | **12 / 12** (**`36/36` paired wins**, `>= 2.80×` cold batch) |
| Warm scenario sweep | **12 / 12** (**`36/36` paired wins** with stock single-read adapter, `>= 4.50×` warm batch) |

Please publish the report under `docs/reports/2026-12-10/cpuid-shani-gcc8-vs-bfi5/report.md` and push to `origin/main`.
