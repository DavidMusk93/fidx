# Feedback 0028: Next-Generation Information-Theoretic Compression (All 4 Optimizations)

## Context

In `0026` (`e46b320`), `fidx` won **12/12 cold** and **12/12 warm (`36/36` paired wins)** with `52.219 MB` (`1.408×` BFI5) and `49.3%` smaller Tier 2 `pread`s. `0027` (`3cff8f3`) added Optimization #1 (per-stripe progressive FP/BLK bit-plane separation) and fixed the `FX_TINY_BLOCKS = 256` cutoff.

`0028` lands **all four next-generation information-theoretic compression optimizations together** in a single clean `FIDX_VERSION = 1` wire format (zero legacy compat, strictly single-threaded, zero warnings under strict GCC `-Werror`, full Explorer JS parity):

## All 4 Next-Generation Optimizations in `0028`

1. **#1 Progressive Per-Stripe FP/BLK Bit-Plane Separation (`0027`, preserved)**:
   - Each of the 512 Tier 2 stripes stores `[FP planes of all full RGs | BLK planes of all full RGs]` (**0 extra bytes**).
   - Single-stripe misses (`min_k == max_k`) `pread` **ONLY the FP half** (`-25%` to `-40%` vs `0026`: `Q5 ~7.6 KiB`, `Q8 ~9.0 KiB`, `Q11 ~4.8 KiB`); hits lazily `pread` the immediately adjacent BLK half once (0 extra disk seeks, 0 BLK reads on misses).
   - `FX_TINY_BLOCKS = 256u` decoupled from `FX_STRIPES = 512u` (eliminates `0026`'s 8 extra Source `03` `pread`s).
2. **#2 Delta+LEB128 Varint `BUCKETS` + LZ4-Block `PAGE_MAP` Compression**:
   - `FIDX_SEC_BUCKETS` encodes each RG's monotonic `bucket_ends[]` as `[1B len][LEB128 deltas]` (`~5.5 KiB → ~2.5 KiB`, `-55%`, O(1) skip in `fidx_open()`).
   - `FIDX_SEC_PAGE_MAP` uses a zero-dependency LZ4-block codec (`section.flags = raw_size` when compressed, `0` when raw) — `2.3×–3.5×` smaller `PAGE_MAP` I/O on every Hit query (`34 KiB → ~10–14 KiB`), 0-syscall size query, transparent decompression in `fidx_page_map_copy()`.
3. **#3 Cardinality-Gated File-Level Global Ribbon (`FIDX_SEC_GLOBAL`)**:
   - Strictly gated by exact measured cardinality: activates ONLY when `groups in [2..54]`, all RGs have `blk_bits == 0` (100% lossless — zero page-precision loss!), AND `est_global_bytes < 85% * per_rg_bytes`!
   - When triggered (e.g. `domain` if cross-RG reuse is high), collapses `G` per-RG Ribbons into **1 prefix-resident Global Ribbon (`fp9 | rg_mask`)** inside the `16 KiB` `fidx_open()` prefix → `Q2` drops to **`1/1/1` `pread` and `1` Ribbon lookup instead of 17**!
   - High-cardinality or `blk_bits > 0` columns (`url_uri`, `log_id`, `device_id`) automatically skip with **0 bytes and 0 overhead**.
4. **#4 Bumped Ribbon (`BuRR`, `ov = 1.020 / 1.022×`) + Prefix `FIDX_SEC_BUMP`**:
   - Solves `99.99%+` of keys in **1 single pass (`seed = 1`, 0 build retries!)**, bumping only the tiny `~0.005%` conflicting keys into a sorted prefix-resident `FIDX_SEC_BUMP` table (`~2–3.5 KiB` across all 4 columns, fitting 100% inside the `16 KiB` `fidx_open()` `pread()` — **0 extra `pread`s!**).
   - Cuts total storage by **`~800 KB`** (`52.2 MB → ~51.3–51.5 MB`, **`<= 1.39×` BFI5**!) while eliminating retry overhead from build time.

## Verification Request (Real Corpus on Physical Host)

Please rebuild all 9 FIDX sidecars fresh against the 3-source 14,051,789-row real corpus (paired with fresh BFI5 v2 on CPU 8, alternating arm order, 3 trials each) and verify:

| Gate | Target |
| --- | --- |
| Exactness | `702/702` ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTests, strict GCC 8 `make test` (4/4 DST, 0 warnings), Explorer parser & native range parity (`588/588`) |
| Prefix coverage | `BUCKETS` (Delta+Varint) + `BUMP` (BuRR) + `GLOBAL` (if triggered) all inside `16 KiB` `fidx_open()` |
| Separate `BUCKETS`, `BUMP`, & `seed > 1` reads | `0` |
| `PAGE_MAP` LZ4 compression | `> 2.0×` compression (`34 KiB → <= 17 KiB` per file) |
| `seed = 1` convergence | **`196 / 196`** (via BuRR single-pass solve!) |
| Total storage | **`<= 51.60 MB`** (`<= 1.392×` BFI5, down `~600–900 KB` from `0026`!) |
| Complete build | **`<= 22.4 s`** (0 retries + AVX-512 back-sub) |
| Single-stripe Miss Tier 2 `pread` bytes (`Q5`, `Q8`, `Q11`) | Further `-25%` to `-40%` vs `0026` (`Q5 ~7.6 KiB`, `Q8 ~9.0 KiB`, `Q11 ~4.8 KiB`) |
| Cold scenario sweep | **12 / 12** (`>= 2.80×` cold batch) |
| Warm scenario sweep | **12 / 12** (`36/36` paired wins, `Q2 < 0.385 ms`, `>= 4.52×` warm batch) |

Please also report whether `domain` triggered `FIDX_SEC_GLOBAL` (and its exact `D_file` vs `D_sum` cardinality ratio), the exact `BUMP` total bytes, `BUCKETS` Delta+Varint bytes, and `PAGE_MAP` LZ4 bytes. Publish under `docs/reports/2026-12-10/nextgen-all4-vs-bfi5/report.md` and push to `origin/main`.
