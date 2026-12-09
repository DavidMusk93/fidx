---
id: "0009"
title: "Real-Corpus Re-Run: Single-Threaded POSIX_MADV_RANDOM + POSIX_MADV_WILLNEED Prefetch on Ribbon64"
status: proposed
priority: P0
area: [io, lookup, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Cut cold miss kernel I/O from 7.2 MB -> <1 MB and cold miss latency from ~40 ms -> <=18 ms (beating BFI5 on cold misses too, zero threads!)"
compat: "Final-stage FIDX v1 64-Bit Ribbon (unchanged wire format, pure single-threaded I/O fix)"
---

# 0009: Real-Corpus Re-Run — Single-Threaded `POSIX_MADV_RANDOM` + `POSIX_MADV_WILLNEED` Prefetch

## Summary

`0008` ([ribbon64-vs-bfi5/report.md](../docs/reports/2026-12-09/ribbon64-vs-bfi5/report.md)) revealed that cold misses (`url_uri / miss` 43.6 ms, `device_id / miss` 38.9 ms, `log_id / miss` 40.9 ms) spent `~34 ms` in `lookup_s` and read **`7.0–7.2 MB` of kernel bytes** despite reading `0` Parquet bytes — because:
1. `fidx_open()` used `mmap` with default `MADV_NORMAL` (128 KB kernel readahead per fault × 49 RGs = 6.3 MB wasted I/O when Ribbon only needs 240 B / 4 KB per RG).
2. `bench/parquet_replay.cc` called `fidx_lookup_blocks()` one group at a time (49 serial synchronous NVMe faults) instead of `fidx_probe_groups()`.

`main` now applies two zero-thread, pure single-threaded fixes (unchanged wire format):
1. `posix_madvise(m, fsize, POSIX_MADV_RANDOM)` in `fidx_open()` (`src/lookup.c`) disables wasted 128 KB sequential readahead.
2. `fidx_probe_groups()` issues `posix_madvise(..., POSIX_MADV_WILLNEED)` across all RG 240-byte `RIBBON1` windows before probing (so the Linux kernel dispatches all 49 × 4 KB reads in parallel with **zero threads**), and `bench/parquet_replay.cc` now batch-probes single-term queries via `fidx_key_prepare` + `fidx_probe_groups`.

Measured locally on cold evicted 92-RG `lineitem.fidx` (`32.6 MB`): `9.05 ms` (serial) → **`1.33–1.60 ms`** (**5.7×–6.8× faster cold miss, zero threads!**).

## Targets to Verify on the 14,051,789-Row Real TLB Corpus

| Metric (3 TLB files, 4 columns) | `0008` Ribbon64 | Tide BFI5 v2 | Target for `0009` (`MADV_RANDOM + WILLNEED`) |
| --- | ---: | ---: | ---: |
| `url_uri / miss` (cold) | `43.6 ms` (`7.15 MB` kernel) | `25.7 ms` (`15.26 MB`) | **`<= 20 ms` (`<= 2.0 MB` kernel, faster than BFI5!)** |
| `device_id / miss` (cold) | `38.9 ms` (`6.95 MB` kernel) | `17.9 ms` (`7.53 MB`) | **`<= 18 ms` (`<= 2.0 MB` kernel)** |
| `log_id / miss` (cold) | `40.9 ms` (`7.17 MB` kernel) | `82.5 ms` (`23.83 MB`) | **`<= 20 ms` (>4× faster than BFI5!)** |
| 12-case batch (cold / warm) | `4.42 s / 3.32 s` | `9.48 s / 8.37 s` | **`<= 4.2 s / <= 3.3 s` (`>= 2.25× / >= 2.5×` BFI5)** |

## Execution Protocol & Gates

1. Pull latest `main`, rebuild `fidx-parquet-replay` against the pinned Arrow/Parquet SDK, and run `ctest --output-on-failure`.
2. Re-run the exact same 3 TLB files, 4 columns, 36 queries, and 3 paired cold/warm replay trials as `0008` (sidecar bytes are unchanged; verify 702/702 exact oracle parity).
3. Report cold miss `elapsed_s`, `lookup_s`, and `kernel_bytes` vs. `0008` and Tide BFI5 v2.
4. Publish under `docs/reports/<date>/ribbon64-madv-vs-bfi5/`, update this file's Verification Log and `feedback/README.md`, commit, and push to `main`.

## Decision & Verification Log

- **2026-12-09**: Proposed after adding `POSIX_MADV_RANDOM` in `fidx_open()`, single-threaded `POSIX_MADV_WILLNEED` prefetch in `fidx_probe_groups()`, and batch `fidx_probe_groups` in `bench/parquet_replay.cc` (`lineitem.fidx` cold 92-RG miss: `9.05 ms -> 1.33-1.60 ms`).
