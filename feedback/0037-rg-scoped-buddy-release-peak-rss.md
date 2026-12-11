# Feedback 0037 — RG-Scoped Buddy Scratch Release (Fix 4x Concurrent Scratch Peak RSS) + Direct `fx_xxh3` Ingest Fast-Path

## First-Principles Diagnosis of `0036` Results

`0036` hit **all-time read records**:
- **Warm `Q2 = 0.372958 ms`** (vs BFI5 `0.397660 ms`, `-24.7 µs` ahead! `GLOBAL` read `576/624/624 B`, `fidx_open = 13.04 µs`, `fidx_column = 1.26 µs`, `lookup = 2.77 µs`).
- **Warm 12/12 median wins, `36/36` paired wins, Warm Batch `4.502x`**.
- **Cold Batch `2.914x`** (all-time record!).
- **FIDX `Encode` = `2.569 s` vs BFI5 `5.241 s`** (**`2.04x` faster** than BFI5!).

However, `0036` exposed **one concrete resource regression** (`+55.78 MiB` Peak RSS: `570.37 MiB` vs `514.59 MiB` in `0034` and `489.53 MiB` in BFI5):
- **Root cause (exact match to `cmake-foundation` memory `memory_fcfd5037`):** The corpus build harness iterates **RG-outer, Column-inner** (`for g: for col: begin..add..end`), keeping all 4 `fidx_col_writer` objects alive until `fidx_publish()`. Because each writer retained its own `entries`, `sort_tmp`, `kv1_buf`, `kv2_buf`, `l1_buf`, `scratch`, and `page_ends` across columns, **4x copies of all RG scratch buffers stayed resident simultaneously** in the Buddy pool!

## What Changed in `0037` (`src/build.c` only — zero wire-format change)

1. **RG-scoped Buddy scratch release in `fidx_col_writer_end()`:**
   - Immediately releases `entries`, `sort_tmp`, `kv1_buf`, `kv2_buf`, `l1_buf`, `scratch`, and `page_ends` back to the O(1) Buddy Allocator (`~70 ns`) at the end of every RG.
   - Because `fidx` is strictly single-threaded, the very next column's `fidx_col_writer_begin()` pops the **exact same hot L2/L3-cached physical buddy pages** in `~10 ns` (0 OS syscalls, 0 page faults, **1x scratch footprint instead of 4x**!).
   - Expected Peak RSS reduction: **`-60 to -120 MiB`** (below both `0034` `514.6 MiB` and BFI5 `489.5 MiB`).
2. **Direct `fx_xxh3` fast-path in `fidx_col_writer_add()`:**
   - When `!w->pipeline.sliced` (`h(r)`), calls `fx_xxh3()` directly instead of going through the cross-TU `fx_hash()` wrapper on all 56.2M row ingests.

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-11/rg-scoped-buddy-rss-vs-bfi5/report.md`

### Structural Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Pure GCC 8.3 CMake + CTest (`5/5`) | **PASS** (`5/5`) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / Explorer parity / BUMP omissions | **9/9**, **588/588**, **0 omissions** |
| Total sidecar storage | **`51,568,530 B`** (9/9 byte-identical to `0033`/`0034`/`0036`) |
| `GLOBAL` probe bytes per `Q2` lookup | `<= 640 B` (`576/624/624 B`) |
| Split-buffer fallback `pread`s | **0** |
| **Max Peak RSS (`ru_maxrss`)** | **`<= 515.0 MiB`** (recovers entire `+55.78 MiB` vs `0034`; stretch: `<= 490 MiB` beating BFI5!) |
| Fresh build wall time | No regression vs `0034` (`<= 22.85 s`; report full `decode`, `encode`, and `publish` split if available) |
| Cold Batch speedup | **`>= 2.80x`** |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Warm `Q2 <= 0.380 ms`, Warm Batch **`>= 4.48x`**) |
