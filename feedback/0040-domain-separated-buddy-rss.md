# Feedback 0040 — Persistent vs Transient Memory Domain Separation (Close Final `<= 515 MiB` Peak RSS Gate)

## First-Principles Diagnosis of `0039` (`22 / 23` Gates Passed, Only Source 01 Peak RSS `522.93 MiB`)

`0039` passed **22 / 23 acceptance gates** — including Warm 12/12 (`36/36` paired wins), Warm `Q2 = 0.371 ms`, Warm Batch `4.496x`, Cold Batch `2.850x`, Fresh Build `22.535 s`, Trusted `fidx_open(NULL)` `10.58 µs`, Raw `fidx_open_parquet()` `57.6 µs`, `fidx_column_stats()` 12/12, and `fidx_eval_and()`/`fidx_eval_in()` **980/980** group parity (`0` omissions).

The sole remaining miss was **Source 01 Peak RSS `522.93 MiB`** (`+7.93 MiB` over the `<= 515.0 MiB` gate, while Source 02 `449.46 MiB` and Source 03 `428.62 MiB` already beat `0034` by `-48 MiB` & `-39 MiB`).

**Root Cause (Mixing Persistent Output with Transient RG Scratch inside the Power-of-2 Buddy Slab):**
- Persistent column outputs (`w->fuse1`, `w->fuse2`, `w->buckets`, `w->bumps` — `~17 MB` retained until `fidx_publish()`) were allocated via `fx_buf_grow()` using `2x` power-of-2 Buddy blocks inside `g_slabs[0]` alongside transient RG scratch (`entries`, `sort_tmp`, `kv1`, `ribbon_scratch`).
- That caused two avoidable RSS penalties on Source 01:
  1. `2x` power-of-2 rounding waste on `w->fuse1` across 3 striped columns (`~6–10 MiB`).
  2. Persistent-vs-transient slab fragmentation inside `g_slabs[0]` (`~8–14 MiB` extra dirty pages).

## What Changed in `0040` (`src/internal.h`, `src/codec.c` — zero wire-format change)

- **Separated Persistent Output Domain (`fx_buf`) from Transient Buddy Scratch Domain:**
  - `fx_buf_grow()` / `fx_buf_free()` now use **`1.25x` 4 KiB-page-rounded `realloc`/`free`** (eliminating `2x` power-of-2 waste on `w->fuse1` and returning exact capacity to glibc).
  - The O(1) Buddy Allocator (`src/arena.c`) now serves **strictly transient RG scratch** (`entries`, `sort_tmp`, `kv1_buf`, `kv2_buf`, `l1_buf`, `ribbon_scratch`, `page_ends`, `wbuf`) and **Reader hot-path buffers** with **zero persistent fragmentation**.

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-11/final-domain-separated-buddy-vs-bfi5/report.md`

### Final Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Pure GCC 8.3 CMake + CTest (`5/5`) | **PASS** (`5/5`) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / Explorer parity / BUMP omissions | **9/9**, **588/588**, **0 omissions** |
| Total sidecar storage | **`51,568,530 B`** (9/9 byte-identical to `0033–0039`) |
| **Max Peak RSS (`ru_maxrss`)** | **`<= 515.0 MiB`** (beats `0034` `514.59 MiB` on all 3 sources!) |
| Fresh build wall time | **`<= 22.85 s`** |
| Cold Batch / Warm Batch | **`>= 2.80x`** / **`>= 4.48x`** |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Warm `Q2 <= 0.380 ms`) |
| `GLOBAL` probe / split-buffer fallback `pread`s | `<= 640 B` / **0** |
