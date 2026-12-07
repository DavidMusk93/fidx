---
id: "0002"
title: "Compact v3 Page-CRC Layout, Single-Pass Multi-Column Build & 25GB+ Native Benchmark"
status: done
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
- **Stage 1 (`c23f8b3b56432bd22d12b191d900e3ccdb4bc86d`)**: Shipped as v4
  so existing v3 files stay readable. GCC, Zig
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
- **Stage 2 (`6fa4f73b6237807daf7fd49ce91bd82be6c66929`)**: Legacy v4
  build, one-pass v4 on one core, and one-pass v4
  with two workers emitted identical 200,389,632-byte sidecars. Wall/CPU
  times were 22.45/22.26 s, 22.58/22.40 s, and 22.31/23.33 s,
  respectively. Time summed inside writer calls was 3.87, 3.86, and
  4.00 s (overlapping in the two-worker case). The single-pass path
  reads each projected column once per group through the same reader;
  the per-column control already used projection. The two-worker sample
  saved 0.26 s of wall time versus single-pass serial while using 0.94 s
  more CPU. Serial remains the default.

  The pure-C builder fed 11,450,156,696 decoded value, offset, and
  validity bytes to each layout. It reproduced the prior files byte for
  byte. Times in writer calls include durable publication, and exclude
  input reads and Parquet decoding.

  | Layout | C wall / CPU (s) | C throughput (GB/s) | Sidecar bytes |
  | --- | ---: | ---: | ---: |
  | v2 | 4.16 / 2.66 | 2.75 | 95,953,957 |
  | v3 | 6.53 / 3.32 | 1.75 | 251,242,432 |
  | v4 | 6.09 / 3.13 | 1.88 | 200,389,632 |

  The pure-C lookup comparison used one core, three passes per cache
  mode, and a fresh set of mapped readers after eviction for each cold
  query. Warm queries reused readers and scratch. Each sample covers
  all groups of one file. The 10-hit equality class had six distinct
  keys across the sources; each other class had eighteen. Latencies are
  p50 / p95 / p99 in µs; index-open time is excluded.

  | Cache | Case | Samples | v2 | v4 |
  | --- | --- | ---: | ---: | ---: |
  | Cold | Miss | 54 | 316827 / 616441 / 1175510 | 6488 / 10151 / 16357 |
  | Cold | 1-hit | 54 | 316988 / 358850 / 368898 | 13613 / 29313 / 37059 |
  | Cold | 10-hit | 18 | 317074 / 499007 / 499007 | 23141 / 29552 / 29552 |
  | Cold | AND 2 | 54 | 395109 / 563563 / 877302 | 18481 / 46222 / 53569 |
  | Cold | AND 3 | 54 | 499887 / 819566 / 977545 | 28853 / 72576 / 77400 |
  | Cold | AND 4 | 54 | 940912 / 2181404 / 2218247 | 32848 / 111013 / 140275 |
  | Warm | Miss | 54 | 0.50 / 4.72 / 6.70 | 5.78 / 10.96 / 23.55 |
  | Warm | 1-hit | 54 | 10.08 / 24.52 / 25.25 | 20.04 / 57.33 / 68.19 |
  | Warm | 10-hit | 18 | 15.48 / 128.48 / 128.48 | 31.36 / 186.58 / 186.58 |
  | Warm | AND 2 | 54 | 22.85 / 328.41 / 420.32 | 33.92 / 683.63 / 756.30 |
  | Warm | AND 3 | 54 | 27.65 / 577.89 / 732.75 | 55.46 / 1267.76 / 1388.52 |
  | Warm | AND 4 | 54 | 4407.85 / 55894.39 / 57090.84 | 44.64 / 150.97 / 196.92 |

  Mean bytes per cold query (decimal MB) and heap allocations:

  | Case | Logical MB v2 → v4 | Kernel MB v2 → v4 | Allocations v2 → v4 |
  | --- | ---: | ---: | ---: |
  | Miss | 5.135 → 0.042 | 5.132 → 0.108 | 49.0 → 0 |
  | 1-hit | 5.135 → 0.158 | 5.132 → 0.252 | 49.0 → 0 |
  | 10-hit | 5.041 → 0.211 | 5.038 → 0.312 | 47.5 → 0 |
  | AND 2 | 6.140 → 0.217 | 6.144 → 0.297 | 68.3 → 0 |
  | AND 3 | 7.972 → 0.318 | 7.981 → 0.443 | 86.3 → 0 |
  | AND 4 | 15.813 → 0.333 | 15.824 → 0.565 | 111.5 → 0 |

  Both layouts used zero `pread` calls on mmap. Warm samples registered
  zero kernel bytes. Warm v4 logical bytes equaled the cold counts and
  allocations stayed zero; warm v2 registered logical bytes and
  allocations only for AND 4 (3.245 MB and 11.48 per query).
  Cold median gains ranged from 13.7× to 48.8×. The 100× cold target was
  not met. The v2 cache makes most warm cases faster; v4 was 98.7× faster
  for warm AND 4 with the default per-column cache budget.

  All 24 production replay queries (equality and prefix) returned the
  same 12 exact rows and all three `result_digest` values matched their
  independent full scans, for both v2 and v4, cold and warm. The Python
  replay checks Parquet values after FIDX; those timings include Parquet
  decoding. These are single runs in each mode, summed over three files:

  | Layout / cache | Wall / CPU (s) | Parquet pages | Parquet data (GB) | Index logical (MB) | Kernel read (GB) |
  | --- | ---: | ---: | ---: | ---: | ---: |
  | v2 cold | 64.66 / 61.75 | 9,733 | 7.584 | 27.60 | 3.281 |
  | v2 warm | 61.84 / 60.70 | 9,733 | 7.584 | 27.60 | 0.494 |
  | v4 cold | 60.10 / 58.38 | 9,322 | 7.291 | 6.85 | 2.962 |
  | v4 warm | 55.35 / 55.18 | 9,322 | 7.291 | 6.85 | 0.185 |
- **Stage 3 (`3e51789019e970afb8640dd59adf9227b908d612`)**: The
  checked frame header still skips compressed bodies whose last row
  precedes the next candidate. The merge gallops when the posting
  counts differ by at least 16×, uses AVX2 or NEON for balanced
  postings, and falls back to scalar. The wire format did not change.
  All four DST seeds passed with GCC, Zig, Fil-C, and QEMU AArch64.
  The DST checks ordered matches, empty intersections, tails, and
  corruption in a later posting page traversed by a skewed merge.
  GCC exercised 65/65 changed executable library lines.

  `fidx-bench merge` timed 96 warm iterations per pair on one core.
  The same benchmark linked against the Stage 2 and Stage 3 libraries
  used the same real v4 sidecars. Candidate counts, checksums and
  fallback status matched. Times are p50 / p95 / p99 of per-pair
  means in µs. The final column is the median of paired speedups.

  | Pair class | Cases | Stage 2 | Stage 3 | Speedup |
  | --- | ---: | ---: | ---: | ---: |
  | Skewed (median size ratio 52.9×) | 230 | 5.602 / 10.631 / 15.461 | 4.074 / 6.709 / 9.936 | 1.34× |
  | Balanced (median ratio 1.30×) | 786 | 5.524 / 51.158 / 100.978 | 4.300 / 30.984 / 53.591 | 1.24× |

  Whole-file v4 lookup used the Stage 2 workload and measurement
  procedure. The stage preserved candidate counts, logical bytes,
  fallback counts, zero allocations and zero `pread` calls. Both
  stages measured 61,523,712 logical bytes per cache mode and
  95,514,624 / 0 kernel bytes cold / warm, over 288 samples per mode.
  Times are p50 / p95 / p99 in µs.
  The skewed merge did not meet the 5× target.

  | Cache | Case | Samples | Stage 2 | Stage 3 |
  | --- | --- | ---: | ---: | ---: |
  | Cold | Miss | 54 | 6488 / 10151 / 16357 | 6160 / 9568 / 10950 |
  | Cold | 1-hit | 54 | 13613 / 29313 / 37059 | 13644 / 26420 / 39710 |
  | Cold | 10-hit | 18 | 23141 / 29552 / 29552 | 24005 / 27417 / 27417 |
  | Cold | AND 2 | 54 | 18481 / 46222 / 53569 | 19004 / 46016 / 48168 |
  | Cold | AND 3 | 54 | 28853 / 72576 / 77400 | 28500 / 71168 / 73085 |
  | Cold | AND 4 | 54 | 32848 / 111013 / 140275 | 34363 / 111178 / 112445 |
  | Warm | Miss | 54 | 5.78 / 10.96 / 23.55 | 6.75 / 11.91 / 13.99 |
  | Warm | 1-hit | 54 | 20.04 / 57.33 / 68.19 | 18.90 / 53.93 / 60.60 |
  | Warm | 10-hit | 18 | 31.36 / 186.58 / 186.58 | 35.75 / 238.53 / 238.53 |
  | Warm | AND 2 | 54 | 33.92 / 683.63 / 756.30 | 32.05 / 604.36 / 666.88 |
  | Warm | AND 3 | 54 | 55.46 / 1267.76 / 1388.52 | 57.24 / 1052.28 / 1081.42 |
  | Warm | AND 4 | 54 | 44.64 / 150.97 / 196.92 | 44.40 / 130.31 / 180.03 |

  Native Arrow 20 replay and an independent batched native full scan
  returned all 369 oracle rows for 96 equality and conjunction queries
  over the 25.66 GB corpus. Both modes agreed cold and warm. The native
  scan reads all rows of the four referenced columns once per batch.
  Replay evaluates dictionary-only chunks first, rechecks each term
  against Parquet, and shares selected pages across queries in the same
  row group. In the first experiment, replaying queries separately took
  24.74 s cold / 20.98 s warm, requested 4.966 GB in 3,211 ranges, and
  decoded 6,928 data pages. Sharing the reads removed that regression.

  | Source | Queries / exact rows | Native full scan cold / warm (s) | Indexed cold / warm (s) | Page-map setup (s) |
  | --- | ---: | ---: | ---: | ---: |
  | 1 | 33 / 135 | 5.72 / 5.42 | 5.00 / 4.08 | 4.23 |
  | 2 | 32 / 123 | 5.93 / 5.21 | 3.19 / 2.31 | 4.22 |
  | 3 | 31 / 111 | 5.88 / 5.07 | 3.65 / 2.80 | 4.12 |
  | Total | 96 / 369 | 17.52 / 15.69 | 11.84 / 9.19 | 12.57 |

  | Scope | Compressed Parquet (GB) | Ranges | Data pages | Sidecar (MB) | Kernel cold / warm (GB) |
  | --- | ---: | ---: | ---: | ---: | ---: |
  | Full scan | 2.882 | 196 | 4,212 | 0 | 2.883 / 0 |
  | Indexed replay | 1.742 | 564 | 2,358 | 20.21 | 1.946 / 0 |

  Native replay was 1.48× faster cold and 1.71× faster warm after
  setup. It used FIDX candidates in 1,475 query/group pairs and fell
  back to Parquet in 90. It requested dictionaries 44 times per pass;
  the real queries had no dictionary-only rejection. A separate
  nullable V2-page fixture with prefix queries and mixed encodings
  matched its scan and exercised two dictionary rejections.

  The corpus had no Parquet offset indexes. Page-map setup read
  2.882 GB in 196 compressed chunks; 87 chunks were mapped
  without decompressing their data pages. Setup took 12.57 s versus
  13.76 s in the initial experiment that decompressed all chunks.
  Charging setup to the measured cold replay gives 24.41 s, so a
  one-off gain was not demonstrated. Source SHA-256 took another
  29.11 s and was shared by both benchmark arms.

  The exact `result_digest` values, by source:

  ```text
  1cd32af53184314d115ba18f7534a322735d0c9098ade36c6b663798e7115c56
  6f2c151bdc4baec30c37a140793670441471df137d24ba6f9b8811e72c9d984e
  d8a7e037be346c37c26cf4fbe5c495147f5fc06f192f4d4518bab6e4bdfb6c1a
  ```
