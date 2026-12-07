---
id: "0002"
title: "Compact v3 Page-CRC Layout, Single-Pass Multi-Column Build & 25GB+ Native Benchmark"
status: in_progress
priority: P0
area: [wire-format, lookup, build, bench, parquet]
created: 2026-12-07
updated: 2026-12-07
target_gain: "4-5x smaller v3 sidecars, 100x+ v2-vs-v3 cold lookup on 25GB+ real data, 5-15x build throughput"
compat: "Refines v3 wire format (or bumps to v4) while keeping v1/v2 readers intact"
---

# 0002: Compact v3 Page-CRC Layout, Single-Pass Build & 25GB+ Native Benchmark

## Summary

`feedback/0001` landed all four v3 stages with 0-alloc / 0-`pread` warm `mmap`
lookups and byte-identical x86-64/AArch64 determinism, but three concrete gaps
prevented the 100x lookup and 10–25x build multipliers from materializing:

1. **5.8x v3 wire bloat (`3.5 MiB -> 20.36 MiB`)** caused by per-64B/128B unit
   CRCs with 28-byte dead zero padding in every filter block and directory bucket.
2. **Amdahl's Law in the Python benchmark harness**: on the tiny 8-group
   fixture (42,840 true hits), ~98% of replay wall time (310+ ms) is Python
   Thrift parsing + decoding 5,712 Parquet pages in `bench/parquet_pages.py`,
   masking `fidx`'s sub-microsecond C lookup.
3. **4x redundant Parquet reads during build**: `bench/parquet_bench.py build`
   reads the Parquet file 4 separate times in Python/PyArrow (once per column),
   capping build throughput even as C build speed rises.

With **25 GB+ of real Parquet data already on disk**, this proposal eliminates
the v3 space bloat, finishes the remaining SIMD/galloping `fidx_and` kernels,
switches build to single-pass multi-column ingest, and adds a pure-C + native
Parquet benchmark harness to measure true production speedups on the 25 GB+
corpus.

## First-Principles Root Cause

1. **Per-Block Padding & Oversized Filter (`docs/format-v3.md:41-52`)**:
   - Filter: `ceil(D / 16)` blocks × 64 bytes = **32 bits/distinct key**, of
     which **28 bytes (44%) are dead zero padding** + 4-byte CRC per block.
     A standard 256-bit Split-Block Bloom filter needs **32 bytes per ~25 keys
     (~10–12 bits/key)** — 3x smaller with `<1%` FPR.
   - Directory: 128-byte buckets with **28 bytes (22%) dead zero padding** +
     4-byte CRC per bucket (~9.4 B/distinct key).
   - Writing, zero-filling, and CRCing 5.8x more bytes directly throttles C
     build throughput (`0.097 GB/s`) and inflates cold I/O.
2. **Missing Pure-C Multi-Group Benchmark & Native Parquet Reader**:
   - On 8 groups / 42,840 hits, `fidx` is <1% of replay time. True cold/warm
     100x gains only appear when measuring **index-only latency** (v2 vs v3)
     and **native Parquet late-materialization** across hundreds of row groups
     (e.g., the 25 GB+ real Parquet corpus on disk) on selective queries
     (misses, 1-hit, 10-hit, multi-column AND).
3. **Unfinished `fidx_and` Fast Paths & Redundant Build Scans**:
   - `0001` deferred galloping/SIMD intersections and native Roaring postings.
   - Building 4 columns by scanning a 25 GB Parquet file 4 times wastes 75% of
     storage/decompression bandwidth before C even sees the bytes.

## Architecture / Flow

```text
BEFORE (v3 from 0001):
  Filter:    [32B bloom | 28B ZEROS | 4B CRC] x ceil(D/16)   -> 32 bits/key (44% padding)
  Directory: [32B fp | 64B ref | 28B ZEROS | 4B CRC]         -> 128 B/bucket (22% padding)
  Build:     4 separate Python Parquet scans + 5.8x bloated writes
  Bench:     8-group synthetic fixture + 310ms Python ParquetPages loop

AFTER (Compact Page-CRC v3/v4 + Native 25GB+ Harness):
  Filter Pages (4 KiB):    [127 x 32B Split-Block Blooms (0 padding) | 28B pad | 4B CRC32C]
                           -> ~10-12 bits/key (3x smaller, 1 CRC per 4 KiB)
  Directory Pages (4 KiB): [42 x 96B tight buckets (32B fp + 64B ref) | 60B pad | 4B CRC32C]
                           -> ~6.8 B/key (25% smaller, 1 CRC per 4 KiB, 100% cache-dense)
  Build:                   1 single pass over 25GB+ Parquet -> parallel multi-column C ingest
  Bench:                   1) Pure-C index bench (v2 vs v3, cold/warm, 25GB+ sidecars)
                           2) Native Parquet late-materialization replay (dict-first + RowSelection)
```

## Proposed Final-Stage Implementation

### P0 — Compact 4 KiB Page-CRC Layout (Cut Index Size 3–5x)
1. **Pack Filter Blocks at 32 Bytes (Zero Per-Block Padding)**
   - Size filter blocks to `ceil(D / 24)` × 32 bytes (~10.7 bits/key, `<0.5%`
     FPR) and pack **127 blocks per 4 KiB page** with a single trailing
     hardware **CRC32C** at byte 4,092.
   - Keep all groups' filter pages contiguous in Tier 0 so a single range read
     or `mmap` window covers the entire file.
2. **Pack Directory Buckets at 96 Bytes Inside 4 KiB CRC32C Pages**
   - Drop per-bucket 28-byte zero padding and per-bucket CRC; pack **42 × 96B
     buckets** (`16 × u16 fp` + `16 × u32 ref`) per 4 KiB page with a single
     trailing **CRC32C** at byte 4,092.
   - Lazy validation still verifies **only the single touched 4 KiB page**
     (filter page, directory page, posting page) via HW CRC32C (~100 ns at
     30+ GB/s).
   - For small/low-cardinality groups, allow a **compact tail page** (exact
     64-byte-aligned length + trailing CRC32C) so tiny groups don't waste 4 KiB
     of zero padding.

### P0 — Pure-C Index Benchmark + Single-Pass 25GB+ Build
3. **Pure-C Multi-Group Benchmark (`bench/fidx_bench.c`)**
   - Directly benchmark **v2 vs compact-v3** on sidecars built from the **25 GB+
     real Parquet corpus on disk**:
     - Cold (`POSIX_FADV_DONTNEED` per run) and warm (`mmap` + `fidx_scratch`).
     - Workloads: 100% misses, 1-hit point queries, 10-hit selective queries,
       and 2-to-4-column `fidx_and` conjunctions.
     - Report: p50/p95/p99 latency (µs), `pread` count, logical & kernel bytes
       read, heap allocations, and **pure-C build throughput (GB/s)** separated
       from Parquet decode time.
4. **Single-Pass Multi-Column Build**
   - Read each Parquet row group **once** (reading all indexed columns in a
     single batch stream) and dispatch per-column group builds in parallel so
     the 25 GB+ corpus is only scanned once.

### P1 — Finish Remaining Hot-Path Kernels & Native Parquet Replay
5. **Galloping + Frame-Skipping + SIMD `fidx_and`**
   - Use the v3 frame header's `(last_row_id, next_frame_ref)` to skip entire
     128-row BP128 frames during intersection when `last_row_id < target`.
   - Use galloping search when `K_large / K_small >= 16` and SIMD `VPCMPEQD`
     (AVX2/NEON with scalar fallback) for balanced intersections.
6. **Native Parquet Late-Materialization Replay (Optional C++/Rust Bench Binary)**
   - Drive `fidx` on the 25 GB+ real dataset using native Arrow/Parquet
     (`arrow-rs` or C++ `parquet::arrow`) with **staged late materialization**
     (evaluate dictionary-encoded column first, prune candidates, coalesce
     surviving page ranges) to measure true end-to-end query speedup without
     Python Thrift overhead.

## Exact Code Targets

- `docs/format-v3.md` — update Tier-0/Tier-1 page-CRC packing and compact tail
  page rule.
- `src/v3.c`, `src/v3.h`, `src/build.c`, `src/lookup.c` — 4 KiB page-CRC
  filter/directory encode & lazy decode, frame-skipping + galloping/SIMD
  `fidx_and`.
- `bench/fidx_bench.c` & `CMakeLists.txt` — pure-C v2 vs v3 cold/warm lookup
  & pure-C build throughput benchmark.
- `bench/parquet_bench.py` — single-pass multi-column build mode and clean
  C-vs-Python timing split.
- `tests/dst.c` — bit-flip corruption tests for every 4 KiB filter/directory/
  posting page and compact tail page.

## Staged Execution Plan & Verification Gates

| Stage | Scope | Target Gain | Acceptance Gate |
| --- | --- | --- | --- |
| **1. Compact Page-CRC v3** | 32B packed filters + 96B packed buckets in 4 KiB CRC32C pages + compact tail pages | **3–5x smaller index** (`20.3 -> <=5 MiB` on fixture), **2–4x faster C build** | `ctest` (4 DST seeds, Zig/GCC/Fil-C) + byte-flip corruption + x86-64/AArch64 byte-identical |
| **2. Pure-C Bench + Single-Pass Build on 25GB+ Data** | `bench/fidx_bench.c` (v2 vs v3 cold/warm) + single-pass multi-column build on real 25GB+ Parquet | **>=100x cold lookup** (v2 vs v3 on 25GB+ selective queries), **>=0.5–1.5 GB/s** pure-C build | Reproducible benchmark report logged on 25GB+ corpus + exact full-scan `result_digest` parity |
| **3. Frame-Skip / Galloping / SIMD `fidx_and` + Native Replay** | Frame-skip + galloping/SIMD intersection + native late-materialization Parquet replay | **5–20x** skewed `fidx_and` speedup + true end-to-end speedup on 25GB+ Parquet | Exact `result_digest` parity against full Parquet scan on 25GB+ corpus |

## Decision & Verification Log

- **2026-12-07**: Proposed following `0001` completion audit (`ff42855`).
- **Baseline (`9a5d7de19efd9182ab85dc69d07d07454b1f280b`)**: Three local
  Parquet files totaled 25,655,787,875 bytes, 14,132,412 rows and 49 row
  groups. Four columns built separately with XXH64 on one core produced
  95,953,957 bytes of v2 and 251,242,432 bytes of v3 sidecars. End-to-end
  build took 21.30 s and 21.61 s, including 3.09 s and 3.61 s inside the C
  ingest/encode/write calls, respectively. A 24-query index-only smoke
  test, eight conjunctions per file, took 1,638.8 ms cold / 133.8 ms warm
  for v2 and 308.4 ms / 9.3 ms for v3, summed across files. Candidates can
  differ between versions; these timings are not a result-parity check.
  CTest passed all four seeds (1.74 s), and the CRoaring microbenchmark
  passed its comparison (3.313 ns division, 0.911 ns reciprocal).
- **Stage 1**: Shipped as v4 so existing v3 files stay readable. GCC, Zig
  and Fil-C passed all four DST seeds. The packed fixture exercised one
  bit flip per byte in all full and tail filter/directory pages; the dense
  posting fixture exercised every byte of its posting pages. The compact
  fixture produced identical x86-64 and QEMU AArch64 bytes (SHA-256
  `ac710d50f2dcf529e5bbef38d98714a9e9a13d0fad07f42f8946321696d60d75`).
  With the baseline build path and hash, the same real corpus produced
  200,389,632 bytes in v4, down 20.2% from 251,242,432 bytes in v3.
  Build was 22.45 s (3.87 s in C) versus 21.61 s (3.61 s in C).
  The 24-query smoke test was 321.7 ms cold / 8.6 ms warm versus
  308.4 ms / 9.3 ms in v3. On the synthetic fixture, sidecars fell from
  20,361,728 to 15,406,080 bytes. The original 5 MiB target is below the
  14,411,776-byte directory-plus-posting floor for that fixture under the
  specified layout. The build speed target was also not met.
