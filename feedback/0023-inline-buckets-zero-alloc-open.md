# Feedback 0023: Prefix `BUCKETS` + Single-Alloc `16 KiB` `fidx_open()` + Partial-Overlap `fidx_column()`

## Context

In `0022` (`1ae2ede`), `fidx` won **11/12 cold** and **11/12 warm** scenarios, hit **195/196 `seed = 1`**, built in **22.560 s** (`3/3` under `23 s`), and brought Cold `Q11` (`device_id/miss`) down to **2.349 ms (7.987× faster than BFI5, `2/2/2` sidecar `pread`s)**.

Only **two** micro-misses remained:
1. **Cold `Q9` (`device_id / sample_hit`)**: `93.94 ms` vs BFI5 `65.54 ms` (`1/3`, `4/4/4` sidecar `pread`s). Every hit query (`Q3`, `Q6`, `Q9`) issued an extra synchronous random `pread(28 B)` to `FIDX_SEC_BUCKETS` sitting at the end of the file (`~17.5 MB`).
2. **Warm `Q2` (`domain / miss`)**: `0.392 ms` vs BFI5 `0.389 ms` (`-2.5 µs`, `1/3` paired wins). `fidx_open()` + `fidx_close()` performed 6 separate heap allocator calls (`malloc(8192)`, `calloc(fidx_file)`, `calloc(cols)`, and 3 `free`s) per file (18 allocator calls across 3 files).

## Changes in `0023`

1. **Move `FIDX_SEC_BUCKETS` into the file prefix (`src/build.c`)**:
   - New physical section order (`FIDX_VERSION = 1`, zero legacy compat):
     `HEADER → SECTIONS → ROWS → COLUMNS → BUCKETS → RIBBON1 (Tier 1a → Tier 1b → Tier 2) → RIBBON2 → PAGE_MAP → CRC32C`.
   - Zero extra bytes on disk; `BUCKETS` (~4.5–8 KiB per file) now sits immediately after `COLUMNS` (~1.5 KiB).
2. **Single-alloc `16 KiB` `fidx_open()` + inline `cols_inline[8]` & `meta_inline[16384]` (`src/lookup.c`)**:
   - `fidx_file` inlines `fx_col_meta cols_inline[8]` and `uint8_t meta_inline[16384]`, allocated with a single `malloc(sizeof(*f))` (no zero-fill of the 16 KiB buffer) and freed with a single `free(f)` in `fidx_close()` (6 → 2 allocator calls per file).
   - The single `16 KiB` `pread()` in `fidx_open()` captures `HEADER + SECTIONS + ROWS + COLUMNS + BUCKETS + device_id Tier 1a` (and the leading prefix of Tier 1b) in **one syscall**.
3. **Zero-copy `BUCKETS` lookup (`exact_buckets_to_mask63()` & `fidx_emit_ranges()`)**:
   - When `gv->bucket_off + B*4 <= f->meta_size`, reads `bucket_ends[]` directly from `f->meta_buf` (**0 `pread` syscalls**, eliminating the `17.5 MB` end-of-file seek on every hit query). Falls back to `pread_all` if a file exceeds `16 KiB`.
4. **Partial-overlap `memcpy` in `fidx_column()`**:
   - When `col->r1_small_off < f->meta_size` (e.g. `domain` Tier 1b starts inside the `16 KiB` prefix), copies the already-loaded prefix from `f->meta_buf` and `pread`s **only** the remaining tail bytes `[f->meta_size .. end)`, keeping total bytes copied from the kernel on Warm `Q2` identical to `8 KiB` open while eliminating 12 allocator calls across the 3 files.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests |
| Section layout | `BUCKETS` immediately follows `COLUMNS`; `BUCKETS` end offset `<= 16,384 B` on all 3 sources |
| `BUCKETS` `pread`s on hit queries (`Q3`, `Q6`, `Q9`) | `0` (all `BUCKETS` served from `f->meta_buf`) |
| `Q9` sidecar `pread`s | `3 / 3 / 3` (down from `4 / 4 / 4`) |
| `Q11` sidecar `pread`s | `2 / 2 / 2` (Tier 1a `device_id` still inside `16 KiB`) |
| `Q2` sidecar `pread`s | `2 / 2 / 2` (with reduced tail `pread` via overlap reuse) |
| Seed 1 convergence | `>= 195 / 196` |
| Total storage | `<= 52.8 MB` (`<= 1.43×` BFI5) |
| Complete build | `< 23.0 s` |
| Cold scenario sweep | **12 / 12** |
| Warm scenario sweep | **12 / 12** (`Q2` `< 0.389 ms`, `36 / 36` paired wins target) |
| Warm batch speedup | `>= 4.50×` |

Please publish the report under `docs/reports/2026-12-10/prefix-buckets-16k-vs-bfi5/report.md` (with `strace` sidecar `pread` breakdown for `Q2`, `Q5`, `Q9`, `Q11`) and push to `origin/main`.
