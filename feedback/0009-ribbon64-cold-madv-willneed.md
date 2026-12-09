---
id: "0009"
title: "Real-Corpus Re-Run: Single-Threaded POSIX_MADV_RANDOM + POSIX_MADV_WILLNEED Prefetch on Ribbon64"
status: done
priority: P0
area: [io, lookup, bench, parquet]
created: 2026-12-09
updated: 2026-12-09
target_gain: "Cut cold miss kernel I/O from 7.2 MB -> <1 MB and cold miss latency from ~40 ms -> <=18 ms (beating BFI5 on cold misses too, zero threads!)"
compat: "Final-stage FIDX v1 64-Bit Ribbon (unchanged wire format, pure single-threaded I/O fix)"
---

# 0009: Real-Corpus Re-Run — Single-Threaded `POSIX_MADV_RANDOM` + `POSIX_MADV_WILLNEED` Prefetch

## Summary

`0008` ([report](../docs/reports/2026-12-09/ribbon64-vs-bfi5/report.md))
measured 38.9–43.6 ms for the cold URI and ID misses, with 7.0–7.2 MB
of process-accounted reads and zero logical Parquet data bytes. The
default mapping advice and one-group-at-a-time probe motivated this
change; those counters did not count faults or establish a read size
for each fault.

`main` now applies two zero-thread, pure single-threaded fixes (unchanged wire format):
1. `fidx_open()` requests `POSIX_MADV_RANDOM` for the sidecar mapping.
2. `fidx_probe_groups()` requests `POSIX_MADV_WILLNEED` for spans
   containing the primary Ribbon windows before probing, and
   `bench/parquet_replay.cc` prepares keys once for single-term
   queries. No application worker threads are added. The spans are
   aligned to 4 KiB and can cover more than one page per group.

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
- **2026-12-09**: Executed at `f266bcdf1445aa509599a184cb11ba4bd9c7d35e`.
  All five pinned SDK CTest checks, all 702 ordered-row/digest comparisons,
  and all nine `fidx_verify_file` checks passed. The 18 rebuilt sidecars
  matched their 0008 counterparts byte for byte.
  See the [report and evidence](../docs/reports/2026-12-09/ribbon64-madv-vs-bfi5/report.md).

| Metric | 0008 Ribbon64 | 0009 Ribbon64 | Fresh BFI5 v2 | Target result |
| --- | ---: | ---: | ---: | --- |
| Cold `url_uri` miss | 43.627 ms / 7,151,616 B | **13.014 ms / 376,832 B** | 25.149 ms / 15,261,696 B | Met |
| Cold `device_id` miss | 38.874 ms / 6,950,912 B | **13.038 ms / 385,024 B** | 18.323 ms / 7,528,448 B | Met |
| Cold `log_id` miss | 40.917 ms / 7,172,096 B | **14.574 ms / 385,024 B** | 83.028 ms / 23,834,624 B | Met: 5.70× |
| Cold `domain` miss | 9.261 ms / 1,536,000 B | **14.486 ms / 335,872 B** | 8.507 ms / 1,179,648 B | Reference; elapsed regressed |
| Cold batch | 4.415673 s | **4.166846 s** | 9.320990 s | Time met; 2.237× missed 2.25× |
| Warm batch | 3.318057 s | **3.300126 s** | 8.332820 s | 2.525× met; time missed by 0.126 ms |

Miss cells show elapsed time and Linux process-accounted read bytes,
not device bytes or page faults. The report gives the recorded lookup
times and their differing boundaries. The counters describe the
combined advice and batch-probe change and do not isolate either.
