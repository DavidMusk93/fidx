# Feedback 0021: Two-Tier `RIBBON1` (Prefix Small/Tiny RGs) — Zero Random Tail Seeks

Supersedes `0020` at the new `HEAD` commit on `main`. C API (`fidx_emit_ranges`) and `bench/parquet_replay.cc` are **unchanged** from `0020`; rebuild `libfidx` and sidecars fresh (`FIDX_VERSION = 1`).

## First-Principles Root Cause Exposed by `0020` Syscall Trace

In `0020`, `strace` showed that on Source `02`, tiny group `2` (`288 B` total!) was striped across 256 stripes megabytes apart — causing **3 separate synchronous random `pread(72 B)` disk seeks** on Cold `Q5`, `Q9`, and `Q11` (`2 / 5 / 2` sidecar reads on `Q11` across files `01 / 02 / 03` → `+25 ms` on Source `02`!).

## First-Principles Fix (`0021`)

1. **Two-Tier `RIBBON1` layout (`src/build.c`, `src/lookup.c`, `tools/explorer/js/core.js`) — ZERO extra bytes, ZERO new sections:**
   - **Tier 1 (contiguous prefix right after `COLUMNS`):** All small columns (`col_r1_size <= 256 KiB`, e.g., `domain`) **PLUS** all tiny RGs (`0 < nblocks < 256`, e.g., Source `02` group `2`'s `288 B`!) from striped columns.
   - **Tier 2 (striped body):** 256 proportional stripes across **ONLY** full RGs (`nblocks >= 256`) per striped column.
   - `fidx_open()` reads up to `64 KiB` (`min(fsize, 65536)`) in **1 single `pread()`**, capturing header + sections + `ROWS` + `COLUMNS` + **all of Tier 1 (`domain` + every tiny RG!)** at **zero extra syscalls and zero copy** (`r->r1_small` points directly into `f->meta_buf`!).
   - **Exact sidecar `pread` count per file:**
     - `Q2` (`domain / miss`): **1 / 1 / 1** (down from `2 / 2 / 2`!)
     - `Q5` (`url_uri / miss`), `Q8` (`log_id / miss`), `Q11` (`device_id / miss`): **2 / 2 / 2** (down from `2 / 5 / 2` on `Q11` — **zero** targeted `72 B` random seeks on Source `02`!)
2. **Last 2 `seed = 2` groups on `log_id` (`src/codec.c`):**
   - `ov = (n <= 65536) ? 1.035 : (n <= 250000 ? 1.046 : 1.048)` (~`+40 KiB` total) targeting `196 / 196` `seed = 1`.

## Verification & Targets on Low-Load Physical Machine (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **Syscall proof:** `Q2` = `1 / 1 / 1` sidecar `pread` calls; `Q5` & `Q11` = **`2 / 2 / 2`** sidecar `pread` calls with **0** targeted `RIBBON1` reads on Source `02`!
- **`seed = 1`, Storage, Build:** `>= 195 / 196` `seed = 1`, storage `<= 52.8 MB` (`<= 1.43×` BFI5), build `< 23.0 s`.
- **12/12 Cold + 12/12 Warm Clean Sweep:** Beat fresh BFI5 on **12/12 cold** (recovering `Q9` & `Q11`!) and **12/12 warm** (`36/36` warm paired wins, `>= 4.45×` warm batch).
