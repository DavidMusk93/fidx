# Feedback 0034 — `48 KiB` Inline `fidx_open()` Prefix: Zero `GLOBAL` Follow-up `pread`s & Zero `TIER1_TAIL` `pread`s

## First-Principles Root-Cause Analysis (from `0033` Syscall Traces)

Inspecting the `0033` syscall traces (`132` total `pread`s across 42 cold/warm lifetimes) and phase medians revealed **two unnecessary follow-up `pread`s** caused solely by `FX_OPEN_INLINE = 12288` (`12 KiB`) truncating the hot prefix:

1. **Every `Q2` (`domain` `GLOBAL` Ribbon) paid a 2nd `pread` + `malloc` + `memcpy`:**
   - `HEADER + DIR + ROWS + COLUMNS + BUCKETS + BUMP + GLOBAL` ends at `25,455 B` (src `01`), `31,844 B` (src `02`), and `34,235 B` (src `03`) — contiguous right at offset `0`.
   - Because `FX_OPEN_INLINE` stopped at `12,288 B`, `fidx_column()` had to allocate `~22 KiB`, `memcpy` the leading overlap, and issue a **2nd `pread`** (`13–22 KiB`) on all 3 sources, inflating Warm `Q2` `fidx_column()` to **`10.4 µs`** (vs `3.0 µs` for non-global columns) and doubling Cold `Q2` `pread`s (`6` instead of `3`).
2. **Every `src 02` striped query (`Q3, Q5, Q6, Q8, Q9, Q11`) paid an extra `TIER1_TAIL` `pread`:**
   - On `src 02`, `Tier 1a` (tiny RGs `< 256` blocks) spans offsets `31,844..48,620 B` (`47.5 KiB`).
   - Because `FX_OPEN_INLINE` stopped at `12,288 B`, all 6 queries on `src 02` paid **12 extra `TIER1_TAIL` `pread`s** (`4.7–7.1 KiB` each), adding an extra cold disk seek on **Cold `Q11` src `02`** (`3` preads vs `2` on src `01`/`03` — the sole missed paired trial in `0033`).

## What Changed in `0034`

- **`src/lookup.c`:** Increased `FX_OPEN_INLINE` from `12288u` (`12 KiB`) to **`49152u` (`48 KiB` = 12 OS pages, well below glibc's `128 KiB` mmap threshold)**.
  - **Zero wire-format change:** Exact same `.fidx` bytes (`51,568,530 B`, `1.3907x` BFI5) and Explorer compatibility.
  - **Cold & Warm `Q2`:** `GLOBAL` is 100% resident in `f->meta_buf` after `fidx_open()` — **0 follow-up `GLOBAL` `pread`s** (`6 -> 0`), **0 `malloc`/`memcpy`** in `fidx_column()`, dropping Warm `Q2` `fidx_column()` from `10.4 µs` to `~1–2 µs` and Warm `Q2` total to `<= 0.382 ms`.
  - **Cold & Warm `Q3, Q5, Q6, Q8, Q9, Q11` (`src 02`):** `Tier 1a` (`<= 48,620 B`) is 100% resident in `f->meta_buf` — **0 `TIER1_TAIL` `pread`s** (`12 -> 0`), eliminating the extra cold seek on `src 02` (`Cold Q11`: `2` preads/file across all 3 sources).
  - **Total traced `pread`s across all 42 lifetimes:** drops from **`132 -> 114`** (`-18 preads / -13.6%`).

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (as in `0030`/`0033`, 3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-10/prefix-48k-vs-bfi5/report.md`

### Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / CTest / Explorer parity | **9/9**, **5/5**, **588/588** |
| Exhaustive BUMP omissions (native + Explorer) | **0** |
| Traced `pread`s across 42 lifetimes | **`114`** (`0 GLOBAL`, `0 TIER1_TAIL`, `0 split-buffer fallback`) |
| Total sidecar storage | **`51,568,530 B`** (`<= 1.393x` BFI5, unchanged from `0033`) |
| Cold scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Cold Batch **`>= 2.80x`**) |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, **72/72 overall**) |
| Warm `Q2` / `Q6` / `Q9` | Warm `Q2 <= 0.382 ms` (`fidx_column <= 3 µs`), Warm `Q6 <= 3.40 ms`, Warm `Q9 <= 9.10 ms` |
