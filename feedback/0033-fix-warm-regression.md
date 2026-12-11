# Feedback 0033 — Warm-Cache Regression Fix: Raw `PAGE_MAP` Direct `pread` + O(1) `fidx_open()` Column Prefix Skip + Pure GCC 8.3 `SHA-NI`

## Context

Comparing `0026` (`36/36` warm wins, Warm Batch `4.503x`, Warm `Q2 = 0.379 ms`) against `0030` (`35/36` warm wins, Warm Batch `4.496x`, Warm `Q2 = 0.393 ms`) and `0031` exposed **two concrete warm-cache regressions** introduced during `0028` (plus a benchmark adapter artifact in `0031`):

1. **`PAGE_MAP` LZ4 decompression had negative ROI on every Warm Hit:**
   - Compressing `FIDX_SEC_PAGE_MAP` with scalar LZ4 saved only **`43.8 KB`** total across all 9 corpus files (`0.085%` of `51.5 MB` storage).
   - In exchange, every warm `fidx_page_map_copy()` paid `malloc(20 KiB) + byte-by-byte scalar LZ4 decode + free(20 KiB)`, adding **`+150–305 µs`** on every warm hit (`Q0` `+305 µs`, `Q1` `+231 µs`, `Q6` `+162 µs`, `Q9` `+260 µs`) compared to `~3 µs` for a direct zero-alloc `pread(34 KiB)` from the OS page cache.
2. **`fidx_open()` linearly scanned `BUCKETS` + `BUMP` across all 4 columns (`~10.7 KiB`):**
   - On every `fidx_open()`, walking `BUCKETS` varints and `BUMP` headers for all 4 columns (even though a query opens only 1 column) added **`+14 µs`** to Warm `Q2` (`0.379 -> 0.393 ms`).
3. **`0031` adapter artifact:**
   - The `0031` runner called `fidx_parquet_identity()` **and** also kept a duplicate Arrow footer read (`6` reads / `393 KiB` instead of `3` reads / `196 KiB`), inflating `0031` Warm `Q2` to `0.420 ms`.

## What Changed in `0033` (including `0032` GCC 8.3 `SHA-NI` fix)

1. **Direct zero-alloc `PAGE_MAP` `pread` (removed `PAGE_MAP` LZ4):**
   - `src/build.c` writes raw `page_map` directly with `flags = 0`; `src/codec.c` deletes dead `fx_lz4_compress` / `fx_lz4_decompress` (94 lines removed).
   - `src/lookup.c` `fidx_page_map_copy()` performs a single direct `pread_all(f->fd, out_buf, f->page_map_size, f->page_map_off)` with zero heap allocations and zero CPU decompression.
   - Storage delta is only **`+43.8 KB`** (`~51.57 MB` / `~1.391x` BFI5, still `~650 KB` smaller than `0026`).
2. **O(1) `fidx_open()` via `(col_bk_bytes, col_bump_bytes)` in `FX_COL_PREFIX` bytes `16..23`:**
   - For non-global columns (`!use_glob`), `FX_COL_PREFIX` bytes `16..23` were previously unused zeros (`glb_nb`/`glb_sd` are only used when `FX_COL_FLAG_GLOBAL` is set).
   - `src/build.c` now stores `(uint32_t)w->buckets.n` at bytes `16..19` and `(uint32_t)w->bumps.n` at bytes `20..23`.
   - `src/lookup.c` `fidx_open()` skips `BUCKETS` and `BUMP` in **O(1)** per column without touching a single cache line of `BUCKETS` or `BUMP`; `fidx_column()` validates and walks `BUCKETS`/`BUMP` **only** for the 1 opened column.
3. **Pure GCC 8.3 `SHA-NI` (`0032`):**
   - `src/hash.c` uses GCC 8-safe `__get_cpuid_count(7, 0, ...)` + `bit_SHA` cached in `static atomic_uint` (no `__builtin_cpu_supports("sha")`), compiling cleanly under pure GCC 8.3 with `-Werror` and accelerating SHA-256 on both Intel Ice Lake+ and AMD Zen 1–5.
4. **Explorer synced (`tools/explorer/js/core.js`, `tools/explorer/js/demo.js`):**
   - Updated `PAGE_MAP` section label, regenerated `demo.js`, verified on `demo_tpch_mixed.fidx`, `orders.fidx`, and `lineitem.fidx`.

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — do not fall back to Clang or patch source).
- **Adapter:** Use the **stock single-read adapter** (as in `0030`, no duplicate Arrow footer read).
- **Report path:** `docs/reports/2026-12-10/warm-regression-fix-vs-bfi5/report.md`

### Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / CTest / Explorer parity | **9/9**, **5/5**, **588/588** |
| Exhaustive BUMP omission check (native + Explorer) | **0 omissions** |
| Split-buffer fallback `pread`s (`Q6`, `Q9`) | **0** (`132` total `Q9` preads) |
| Hardware `SHA-NI` check (`fidx_parquet_identity`) | Active (`sha256rnds2`), 9/9 byte-identical to software SHA-256 |
| Total sidecar storage | **`<= 51.65 MB`** (`<= 1.393x` BFI5) |
| Cold scenarios (`Q0..Q11`) | **12/12 wins** (`36/36` paired wins, Cold Batch **`>= 2.80x`**) |
| Warm scenarios (`Q0..Q11`) | **12/12 wins** (**`36/36` paired wins**, **72/72 overall**) |
| Warm latency recovery targets | Warm `Q2 <= 0.385 ms`, Warm `Q6 <= 3.40 ms`, Warm `Q9 <= 9.05 ms`, Warm Batch **`>= 4.50x`** |
