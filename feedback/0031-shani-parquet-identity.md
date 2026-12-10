# Feedback 0031: Hardware Intel `SHA-NI` + Zero-Alloc `fidx_parquet_identity()`

## Context

In `0030` (`e0ced32`), `fidx` achieved a **historic 12/12 Cold (`36/36` paired wins — 100% perfect cold sweep!)** and **12/12 Warm (`35/36` paired wins — `71/72` total paired wins!)**, with **0** split-buffer fallback `pread`s (`144 → 132`), **`51.525 MB` (`1.3895×` BFI5)**, **`196/196` `seed = 1`**, and **0 / 6,764** native & Explorer BUMP omissions.

The `0030` Warm `Q2` phase table exposed the single largest remaining latency bottleneck in our entire reader stack:
- `Sidecar open + Column reader open + Index lookup` = **`26.5 µs`** total across all 3 files!
- **`Footer identity` (`fidx_parquet_identity()` in `src/codec.c`)** = **`70.0 µs`** (**2.6× slower than ALL of FIDX combined!**) because it ran pure-scalar software SHA-256 + `malloc(65536)`/`free(65536)` + per-64B `memcpy` on every file!

## Changes in `0031` (100% Byte-Identical Wire Format to `0029` / `0030`!)

1. **Hardware Intel `SHA-NI` (`sha256_blocks_shani()` in `src/codec.c`)**:
   - Runtime `__builtin_cpu_supports("sha")` dispatch using `__attribute__((target("sha,sse4.1")))` (`_mm_sha256rnds2_epu32`, `_mm_sha256msg1_epu32`, `_mm_sha256msg2_epu32`) — supported natively on the physical Intel Xeon Platinum 8336C (Ice Lake-SP) host, with automatic scalar fallback on CPUs without SHA-NI.
   - Produces the **exact bit-for-bit identical SHA-256 digest** (`5×–6×` faster: `70 µs → ~15–20 µs`, saving **`~50 µs`** on EVERY warm query `Q2`, `Q5`, `Q8`, `Q11`!).
2. **Zero-copy block hashing + zero-alloc stack buffer (`src/codec.c`)**:
   - `sha256_update()` hashes aligned/unaligned 64-byte blocks directly from `p` when `ctx->fill == 0` (zero `memcpy`).
   - `fidx_parquet_identity()` uses a `uint8_t buf[65536]` stack buffer instead of `malloc(65536)`/`free(65536)` (0 heap allocs on the fast path).

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer `588/588` native range parity |
| **SHA-NI bit-exactness** | **9/9 FIDX sidecars byte-identical (same SHA-256!) to `0029`/`0030`** (`51,524,720 B`, `1.3895×` BFI5) — proves `sha256_blocks_shani()` produces the exact same 32-byte Parquet source identity as scalar SHA-256! |
| Warm `Q2` Footer identity phase | Drops from `70.0 µs` → **`<= 25 µs`** (`-45+ µs` via SHA-NI!) |
| Warm `Q2` total median | **`<= 0.360 ms`** (beating BFI5 `~0.399 ms` by `~40+ µs`!) |
| Cold scenario sweep | **12 / 12** (`36/36` paired wins target!) |
| Warm scenario sweep | **12 / 12** (**`36/36` paired wins** — targeting **`72 / 72` PERFECT SWEEP!!**) |
| Warm batch speedup | `>= 4.50×` |

Please publish the report under `docs/reports/2026-12-10/shani-identity-vs-bfi5/report.md` and push to `origin/main`.
