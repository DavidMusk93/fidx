# Feedback 0035 — Lazy 3-Block Stack `GLOBAL` Probe (`~600 B`) + Lean `12 KiB` `fidx_open()`

## First-Principles Analysis (from `0033` vs `0034` Phase Medians)

Comparing `0033` (`12 KiB` open) and `0034` (`48 KiB` open) established an exact linear cost model for `fidx_open()` on Xeon Platinum 8336C:
- `12 KiB` open = `12.5 µs` across 3 files; `48 KiB` open = `26.7 µs` (`+14.2 µs` for `+36 KiB/file`, i.e., `0.394 µs/KiB`).
- Raising `FX_OPEN_INLINE` to `48 KiB` cut `Q2` `fidx_column()` from `10.4 µs -> 1.34 µs`, but paid `+14.2 µs` in `fidx_open()` on **every** query (`Q5/Q8/Q11` regressed `+15–19 µs` warm) and added `+164 KiB` cold `kernel_bytes` (`Cold Q11`: `324 -> 484 KiB`, Cold Batch `2.825x -> 2.771x`).
- **The root cause:** `fidx_column()` for `GLOBAL` columns (`domain`, `Q0/Q1/Q2`) eagerly loaded the **entire** `16–25 KiB` `GLOBAL` Ribbon (`65,008 B` across 3 files), even though a 128-bit Ribbon lookup touches **only 3 contiguous blocks (`3 * (9 + gc) * 8 = 600–624 B`) — `29x` less data!**

## What Changed in `0035` (`src/lookup.c` only — zero wire-format change)

1. **Reverted `FX_OPEN_INLINE` to `12288u` (`12 KiB`):**
   - Restores `fidx_open()` to `~12.5 µs` (recovering `-14.2 µs` on every warm query and `-164 KiB` cold `kernel_bytes` on `Q11`).
2. **Zero-copy lazy 3-block stack probe for `GLOBAL` Ribbon (`global_query_rg_mask()`):**
   - `fidx_column()` does **zero `pread`s, zero `malloc`s for `GLOBAL`, and zero `memcpy`s** (`fidx_column()` stays at `~1.3 µs` across 3 sources, down `-9.1 µs` from `0033`!).
   - `global_query_rg_mask()` reads only the 3 contiguous blocks (`~600–624 B`, `29x` smaller than `0033`'s `13–22 KiB` `GLOBAL` read!) directly into a stack buffer — or **0 syscalls** if those 3 blocks happen to lie inside the `12 KiB` `OPEN_PREFIX`!
   - Added a 1-entry `(glob_hash, glob_mask)` cache on `fidx_reader` so even per-group `fidx_lookup_blocks()` / `fidx_and_blocks()` loops perform at most 1 `624 B` probe per key.
   - Expected Warm `Q2` (`open + col + lkp`): `~12.5 + 1.3 + 4.0 = ~17.8 µs` (vs `24.3 µs` in `0033` and `29.4 µs` in `0034`), driving Warm `Q2` to **`<= 0.382 ms`** while keeping Warm `Q5/Q8/Q11` fast and Cold Batch `>= 2.80x`!

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter (as in `0030`/`0033`/`0034`, 3 footer reads / `196,608 B` per corpus replay).
- **Report path:** `docs/reports/2026-12-10/lazy-global-3block-vs-bfi5/report.md`

### Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds, 0 warnings) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / CTest / Explorer parity | **9/9**, **5/5**, **588/588** |
| Exhaustive BUMP omissions (native + Explorer) | **0** |
| `GLOBAL` probe bytes per `Q2` lookup | `<= 640 B` (0 B when within `12 KiB` prefix; down `>20x` from `13–22 KiB`) |
| Split-buffer fallback `pread`s | **0** |
| Total sidecar storage | **`51,568,530 B`** (`<= 1.393x` BFI5, 9/9 byte-identical to `0033`/`0034`) |
| Cold scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Cold Batch **`>= 2.80x`**) |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, **72/72 overall**, Warm Batch **`>= 4.48x`**) |
| Warm latency targets | Warm `Q2 <= 0.382 ms` (`sidecar open <= 15 µs`, `column open <= 3 µs`), Warm `Q6 <= 3.40 ms`, Warm `Q9 <= 9.10 ms` |
