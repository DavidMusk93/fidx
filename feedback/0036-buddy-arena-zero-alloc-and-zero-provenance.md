# Feedback 0036 — Zero-Hot-Path-Alloc Power-of-2 Buddy Arena + Zero-Provenance Ribbon Scratch + Lazy 3-Block `GLOBAL` Probe

## Architectural Motivation (Model-Driven, Not Local Tweaking)

End-to-end Write & Read cost modeling calibrated on Xeon Platinum 8336C (`0030–0034`) + `cmake-foundation`/`jparser`/`buddy-system` engineering discipline identified the true structural bottlenecks:

1. **Write Path (`22.75 s` vs BFI5 `20.63 s`):**
   - `src/build.c` + `src/codec.c` had **30+ dynamic `malloc/calloc/realloc/free` sites** on the RG hot loop.
   - `scratch_ensure()` zero-filled all 3 arrays (`rlo`, `rhi`, `rval`) on every RG (`~1.4 GB` total `memset`/`calloc` across 196 RGs), even though `rlo[s] == 0` is mathematically the sole occupancy sentinel (`fx_ribbon_row` always forces `clo |= 1`) and neither insertion nor back-substitution ever reads `rhi[s]` or `rval[s]` when `rlo[s] == 0`.
   - Every RG allocated temporary `r1`/`r2` buffers, copied them into `w->fuse1`/`w->fuse2`, and freed them.
2. **Read Path (Cold & Warm):**
   - `src/lookup.c` had **8 dynamic `malloc/realloc/free` sites** per query lifetime (`fidx_open`, `fidx_column`, `stripe_buf`, `blk_buf`).
   - `0035` already cut `Q2` `GLOBAL` probe from `13–22 KiB` to `~600–624 B` (29x smaller) while keeping `FX_OPEN_INLINE = 12 KiB` (`12.5 µs` open, lean cold `kernel_bytes`).

## What Changed in `0036` (Includes `0035`, Zero Wire-Format Change)

1. **O(1) Power-of-2 Buddy Allocator (`src/arena.c`, wired into `Makefile` & `CMakeLists.txt`):**
   - Pure C11 / POSIX.1-2008 (`posix_memalign` 64 MiB demand-paged slabs, 0 RSS for untouched pages), zero threads, orders `0..14` (`4 KiB .. 64 MiB`).
   - O(1) `tzcnt` free-list lookup, O(1) split, O(1) XOR-buddy coalesce, O(1) in-place `fx_buddy_realloc` no-op when `new_size` fits the current power-of-2 block.
   - Eliminates glibc `malloc`/`calloc`/`realloc`/`free` from BOTH Writer RG loops and Reader query hot paths, keeping freed blocks hot in L2/L3 cache.
2. **Writer Zero-Provenance & Direct-Write Refactor (`src/codec.c`, `src/build.c`, `src/internal.h`):**
   - `scratch_ensure()` allocates 1 contiguous buddy block for `rlo | rhi | rval` and clears **ONLY `rlo[0..slots)`** (`-66.7%` memset bandwidth, `~1 GB` saved across 196 RGs!).
   - `fx_ribbon_build16()` / `fx_ribbon_build64()` write solved blocks **directly into `w->fuse1` / `w->fuse2`** (zero temp `malloc`, zero `memcpy`, zero `free` per RG!).
   - Reuses `w->l1_buf` from the buddy pool across RGs instead of per-RG `calloc(4096)` + `free`.
3. **Reader Zero-Alloc Buddy Workspace (`src/lookup.c`) + `0035` Lazy 3-Block `GLOBAL` Probe:**
   - All `fidx_file`, `fidx_reader`, `stripe_buf`, `blk_buf` allocations use `fx_buddy_alloc`/`fx_buddy_realloc(copy=0)`/`fx_buddy_free`.
   - Preserves `0035` (`12 KiB` `FX_OPEN_INLINE` + `624 B` lazy 3-block stack `GLOBAL` probe) and `0033` (raw `PAGE_MAP` direct `pread` + O(1) `fidx_open` prefix skip).

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-11/buddy-arena-zero-alloc-vs-bfi5/report.md`
- **Also measure:** Fresh build wall time & peak RSS (to verify zero-alloc + zero-provenance write speedup without RSS regression).

### Structural Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| CMake + CTest (`5/5` tests including `src/arena.c`) | **PASS** (`5/5`) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / Explorer parity / BUMP omissions | **9/9**, **588/588**, **0 omissions** |
| Total sidecar storage | **`51,568,530 B`** (9/9 byte-identical to `0033`/`0034`) |
| `GLOBAL` probe bytes per `Q2` lookup | `<= 640 B` (0 B when within `12 KiB` prefix) |
| Split-buffer fallback `pread`s | **0** |
| Fresh build time (Write Model validation) | Measurable improvement vs `0033/0034` (`22.75 s`), target **`<= 22.0 s`** |
| Cold scenarios (`Q0..Q11`) | **12/12 median wins** (Cold Batch **`>= 2.80x`**) |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Warm `Q2 <= 0.382 ms`, Warm Batch **`>= 4.48x`**) |
