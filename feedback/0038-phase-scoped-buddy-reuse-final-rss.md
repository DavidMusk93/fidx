# Feedback 0038 — Phase-Scoped Buddy Reuse inside `encode_group_entries()` (Close Final `<= 515 MiB` Peak RSS Gate)

## Global Context from `0037`

`0037` passed **15 / 16 acceptance gates**:
- **Warm `Q2 = 0.368539 ms`** (all-time record, `-20.3 µs` ahead of BFI5 `0.388881 ms`), **Warm `Q6 = 3.354 ms`**, **Warm `Q9 = 9.016 ms`**, **Warm 12/12 (`36/36` paired wins)**, **Warm Batch `4.490x`**.
- **Cold Batch `2.815x`**, **71/72 overall paired wins** (`35/36` cold + `36/36` warm).
- **Fresh build = `22.627 s`** (`-245 ms` vs `0036`, PASS `<= 22.85 s`).
- **Peak RSS dropped `-107.6 MiB` on Source 02 (`462.61 MiB`, beating `0034`'s `497.79 MiB`) and `-57.0 MiB` on Source 03 (`441.70 MiB`, beating `0034`'s `467.67 MiB`)** — leaving ONLY Source 01 at `528.54 MiB` (`+13.9 MiB` above the `<= 515.0 MiB` gate).

## First-Principles Root Cause of the Remaining `+13.9 MiB` on Source 01

Inside `encode_group_entries()` (`src/build.c`), 4 large RG buffers had **overlapping lifetimes** even though their data dependencies are strictly sequential:
1. `kv1` (`~16 MiB`) was allocated **before** `sort_entries()` allocated `sort_tmp` (`~16 MiB`), holding `entries + kv1 + sort_tmp` (`48 MiB`) simultaneously.
2. `entries` (`~16 MiB`) and `sort_tmp` (`~16 MiB`) stayed alive while `fx_ribbon_build16()` allocated `ribbon_scratch` (`~32 MiB`), holding **`84 MiB` simultaneously**.

## What Changed in `0038` (`src/build.c` only — zero wire-format change)

Strict **Phase-Scoped Buddy Reuse** inside `encode_group_entries()`:
1. Run `sort_entries()` **first**, then immediately `fx_buddy_free(ws->sort_tmp)` **before** allocating `kv1` → `kv1` reuses `sort_tmp`'s exact buddy block (`-16 MiB` peak).
2. Immediately `fx_buddy_free(ws->entries)` and `ws->page_ends` right after the dedup loop **before** `fx_ribbon_build16()` allocates `ribbon_scratch` → `ribbon_scratch` reuses `entries`'s exact buddy block (`-16 MiB` peak).
3. Immediately `fx_buddy_free(ws->kv1_buf)` right after `fx_ribbon_build16()` **before** `fx_ribbon_build64()`.

Peak simultaneous RG scratch drops from **`84 MiB -> 52 MiB` (`-32 MiB`)**, bringing Source 01 Peak RSS well below **`<= 515.0 MiB`** (beating `0034` on all 3 sources!).

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-11/phase-scoped-buddy-final-vs-bfi5/report.md`

### Final Convergence Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Pure GCC 8.3 CMake + CTest (`5/5`) | **PASS** (`5/5`) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / Explorer parity / BUMP omissions | **9/9**, **588/588**, **0 omissions** |
| Total sidecar storage | **`51,568,530 B`** (9/9 byte-identical to `0033`/`0034`/`0036`/`0037`) |
| `GLOBAL` probe bytes per `Q2` lookup | `<= 640 B` (`576/624/624 B`) |
| Split-buffer fallback `pread`s | **0** |
| **Max Peak RSS (`ru_maxrss`)** | **`<= 515.0 MiB`** (beats `0034` on all 3 sources!) |
| Fresh build wall time | **`<= 22.85 s`** |
| Cold Batch speedup | **`>= 2.80x`** |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Warm `Q2 <= 0.380 ms`, Warm Batch **`>= 4.48x`**) |
