# Feedback 0019: Zero-`mmap` `pread()`-Only Reader & `1.044×` `seed=1` Convergence

Supersedes `0018` at the new `HEAD` commit on `main`. Wire format (`FIDX_VERSION = 1`), C API (`fidx_emit_ranges`), `bench/parquet_replay.cc`, and Format Explorer are **100% unchanged** from `0018`.

## Root Causes Fixed from `0018` Diagnostics

1. **Warm `Q2` (`domain / miss`: `Index close = 43.09 µs` vs BFI5 `0.80 µs`, `0/3` wins):**
   - `0018`'s phase breakdown proved `fidx_open()`'s `mmap(17.5 MB)` + `fidx_close()`'s `munmap(17.5 MB)` burned **`43.1 µs`** on kernel VMA/page-table teardown — completely erasing FIDX's open & lookup advantage on `domain` (`33 KB/file`).
   - **Fix (`src/lookup.c`) — Zero-`mmap` `pread()`-only reader:**
     - `fidx_open()` does **1 single `pread(fd, mbuf, min(fsize, 8192), 0)`** to read header + section directory + `ROWS` + `COLUMNS` (`~3.8 KiB` total). **Zero `mmap()`, zero `munmap()`, zero `posix_madvise()`!** `fidx_close()` is just `close(fd) + free()` (`~1 µs`!).
     - `fidx_column()` for small columns (`<= 256 KiB`, e.g., `domain`): **1 single `pread()`** into an inline buffer alongside `fidx_reader` (zero per-probe syscalls, zero page faults!).
     - `fidx_probe_groups()` for large striped columns (`> 256 KiB`, e.g., `url_uri`, `log_id`, `device_id`): **1 single synchronous `pread()`** for the contiguous proportional stripe window `[min_k..max_k]` (`~25–50 KiB`), eliminating both `mmap`/`munmap` AND async `WILLNEED` major-fault stalls (directly targeting Cold `Q5`!).
     - `fidx_page_map_copy()`, `RIBBON2`, and `BUCKETS` all use direct targeted `pread()` on demand.
2. **8/196 RGs still used `seed = 2` at `ov = 1.038` (`188/196` vs `>= 190/196`):**
   - **Fix (`src/codec.c`):** Tuned `ov = (n <= 65536) ? 1.035 : (n <= 200000 ? 1.040 : 1.044)` (~`+130 KB` total → `~52.4 MB`), pushing `seed = 1` to `>= 194/196` and cutting the last 8 build retries.

## Verification & Targets on Low-Load Physical Machine (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **`seed = 1` & Storage & Build:** `>= 192 / 196` `seed = 1`, total storage **`<= 52.6 MB`** (`<= 1.42×` BFI5), complete build **`< 23.0 s`**.
- **12/12 Sweep:** Beat fresh BFI5 on **12/12 cold** (fixing Cold `Q5` with zero major faults!) and **12/12 warm** (fixing Warm `Q2` with `Index close` dropping from `43 µs → ~1–2 µs`!).
- **Diagnostics:** Report Warm `Q2` `open / lookup / close` breakdown and Cold `Q5`/`Q9` `major-faults` (expect **0** major faults on FIDX!).
