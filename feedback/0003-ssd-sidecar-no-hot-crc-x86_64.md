---
id: "0003"
title: "SSD-Isolated Single-File Sidecar with Embedded Page Map, Zero Hot-Path CRC & x86_64-Only SIMD"
status: in_progress
priority: P0
area: [wire-format, lookup, io, parquet, bench]
created: 2026-12-07
updated: 2026-12-07
target_gain: "Eliminate 12.57s page-map setup + 29.11s SHA-256, 20-30x faster warm v4 lookup (5.78 -> ~0.2 us), 100x+ single-query HDD->SSD speedup"
compat: "x86_64-only focus; standalone single-file .fidx sidecar decoupled from Parquet storage path"
---

# 0003: SSD-Isolated Single-File Sidecar, Zero Hot-Path CRC & x86_64-Only SIMD

## Summary

The `0002` real-corpus (25.66 GB) measurements pinpointed the exact remaining
bottlenecks preventing true 100x production latency:

1. **Hot-path per-page CRC32C is destroying warm lookup latency and cache
   locality**: Warm v4 miss took **5.78 µs vs v2's 0.50 µs (11.5x slower)**
   because v4 re-CRCs every 4 KiB page on every query — touching **64 cache
   lines (4,096 B)** just to probe **1 cache line (32 B)** of a Split-Block
   Bloom filter.
2. **Parquet coupling & HDD scans dominate end-to-end latency**:
   - Full-file SHA-256 of the 25.66 GB Parquet took **29.11 s**.
   - Rebuilding the Parquet page map (since real files lack Parquet
     OffsetIndexes) scanned **2.882 GB** and took **12.57 s**.
   - Keeping `.fidx` logically/physically tied to the Parquet file on HDD
     forces slow HDD I/O for index probes.
3. **Unnecessary AArch64/QEMU maintenance**: Production targets **x86_64 only**
   (AVX2 / SSE4.2 / BMI2 / POPCNT).

This proposal turns `.fidx` into a **100% isolated, single-file, SSD-cacheable
sidecar** with an **embedded binary Parquet page map**, **fast Parquet footer
identity**, **zero hot-path CRC**, and **x86_64-native AVX2 kernels**.

## First-Principles Root Cause

1. **Per-Query Page CRC32C = 64x Cache-Line Amplification**
   - `0002` log (`Warm v4 logical bytes equaled the cold counts`) shows v4
     re-validates the 4 KiB CRC32C on every lookup.
   - In production (immutable sidecar cached on local NVMe/SSD), storage +
     filesystem already provide media integrity. Verifying **once on file
     open/ingest** (or opt-in `FIDX_OPEN_VERIFY`) eliminates 100% of hot-path
     CRC overhead and reduces a filter probe from **64 cache lines -> 1 cache
     line**.
2. **HDD Parquet Coupling (`12.57 s` Page Map + `29.11 s` SHA-256)**
   - The real 25.66 GB Parquet files live on slow HDD and have no Parquet
     OffsetIndex.
   - Computing full-file SHA-256 reads 25.66 GB (`29.11 s`). Hashing
     `(file_size, parquet_footer_bytes)` at EOF takes **< 0.2 ms** (1 read).
   - Extracting page offsets at query time reads 2.882 GB (`12.57 s`).
     Embedding the compact binary page map inside the single `.fidx` file
     at build time reduces setup to **< 0.1 ms** (zero HDD reads).
3. **x86_64-Only Simplification**
   - Removing AArch64/NEON/QEMU gates lets the hot path directly use x86_64
     AVX2 (`_mm256_cmpeq_epi16` for 16-way 16-bit fingerprint probe in 1
     instruction, `_mm256_cmpeq_epi32` for SIMD merge) with zero cross-arch
     boilerplate.

## Architecture / Flow

```text
STORAGE TOPOLOGY (SSD-Cached Index, Cold HDD Parquet):
  [HDD: data.parquet (25.66 GB, cold, immutable)]
     ▲
     │ ONLY touched for: (a) 1 EOF footer identity check (<0.2 ms, optional if cached)
     │                   (b) exact surviving Parquet data pages (~1-3 pages/query)
     │
  [SSD: /ssd_cache/<id>.fidx (SINGLE ISOLATED FILE, ~200 MB, mmap'd)]
     ├─ 1. Envelope Header + Fast Footer Identity (file_size + XXH3/SHA256 of Parquet footer)
     ├─ 2. Embedded Binary Parquet Page Directory (all columns, all groups -> <0.1 ms open!)
     ├─ 3. Tier 0: Contiguous 32B Split-Block Bloom Filters (NO per-query CRC -> 1 cache line!)
     ├─ 4. Tier 1: Contiguous 96B Fingerprint/Ref Buckets (1-instr AVX2 PCMPEQW, NO hot CRC!)
     └─ 5. Tier 2: Posting Pages (BP128 + StreamVByte, NO hot CRC; optional verify on open/ingest)
```

## Proposed Final-Stage Implementation

### P0 — Kill Hot-Path CRC (Keep Optional Ingest/Open Integrity)
1. **Default Read Path: Zero CRC on Lookup**
   - Do **not** compute CRC32C during `fidx_lookup`, `fidx_and`, or
     `fidx_probe_groups`.
   - Keep a **single file-level checksum** (e.g., XXH3-64 or CRC32C in the
     envelope trailer) verified **only** when the caller explicitly passes
     `FIDX_OPEN_VERIFY` (e.g., once when copying/warming the sidecar onto SSD
     cache) or via `fidx_verify_file(path)`.
   - Keep structural bounds checks (offset < file_size, count <= rows) on the
     few bytes touched so untrusted/truncated inputs remain memory-safe.
   - Expected effect: Warm v4 miss drops from **5.78 µs -> <= 0.3 µs** (20x+
     faster, beating v2); cold miss touches 1 cache line per group instead of
     64.

### P0 — Single-File Isolated SSD Sidecar + Embedded Parquet Page Map + Fast Identity
2. **Decoupled Single-File Sidecar Format**
   - One Parquet file -> **one standalone `.fidx` file** stored at any
     caller-chosen path (e.g., local NVMe/SSD cache directory completely
     separate from the HDD Parquet directory).
   - Never modify or attach anything to the `.parquet` file.
3. **Embed Binary Parquet Page Map Inside `.fidx`**
   - Add an optional `PAGE_MAP` section inside the `FIDB` envelope storing,
     per `(column, row_group)`: `dictionary_page (offset, compressed_size)`
     and `data_pages[] (offset, compressed_size, first_row_index, row_count)`.
   - Populated once during `fidx` build (when Parquet is already being read);
     loaded via zero-copy `mmap` in **< 0.1 ms** at query open — eliminating
     the **12.57 s** page-map setup completely.
4. **Fast Parquet Footer Identity (Eliminate `29.11 s` Full-File SHA-256)**
   - Compute the 32-byte source identity from
     `SHA256(u64_le(file_size) || parquet_footer_bytes || u32_le(footer_len))`
     (1 single read at EOF, **< 0.2 ms** instead of 29.11 s on 25.66 GB HDD).

### P1 — x86_64-Only AVX2 Hot Path & Single-Query HDD/SSD Benchmark
5. **x86_64-Only Build & AVX2 Kernels**
   - Target `x86_64` only (`-mavx2 -mbmi2 -mpopcnt -msse4.2` or runtime CPUID
     dispatch on x86_64); remove AArch64/QEMU test requirements and NEON
     branches.
   - Use single-instruction AVX2 `_mm256_cmpeq_epi16` + `_mm256_movemask_epi8`
     for 16-slot fingerprint probing in Tier 1.
6. **True Production Single-Query Benchmark (SSD Sidecar vs Cold HDD Parquet)**
   - Measure **one-off cold query latency** (including open + identity check +
     page-map load + index probe + selective Parquet read) on the 25.66 GB
     corpus for selective point/AND queries (0-hit, 1-hit, 10-hit), comparing
     **Full Scan vs. Isolated SSD `.fidx`**.

## Exact Code Targets

- `include/fidx.h` — `fidx_open_flags` (`FIDX_OPEN_FAST` default,
  `FIDX_OPEN_VERIFY` opt-in), `fidx_verify_file()`, `fidx_page_map` section
  read/write APIs.
- `src/lookup.c`, `src/v3.c`, `src/block.c` — remove hot-path per-page CRC,
  add AVX2 16-way `PCMPEQW` bucket probe, add zero-copy `PAGE_MAP` section in
  `FIDB`.
- `src/build.c` — write single file-level trailer checksum + optional
  `PAGE_MAP` section in one standalone `.fidx` file.
- `bench/parquet_replay.cc`, `bench/fidx_bench.c`, `bench/parquet_bench.py` —
  fast EOF footer identity, read embedded `PAGE_MAP` from `.fidx`, add
  one-off single-query selective benchmark (SSD sidecar path independent of
  Parquet path).
- `CMakeLists.txt`, `tests/dst.c` — drop AArch64/QEMU gates, test
  `FIDX_OPEN_VERIFY` corruption detection + `FIDX_OPEN_FAST` bounds safety.

## Staged Execution Plan & Verification Gates

| Stage | Scope | Target Gain | Acceptance Gate |
| --- | --- | --- | --- |
| **1. Zero Hot-Path CRC + x86_64 AVX2 Probe** | Remove per-query page CRC (`FIDX_OPEN_FAST` default, `FIDX_OPEN_VERIFY` opt-in), AVX2 16-way FP probe, x86_64-only build | Warm miss **5.78 -> <=0.5 µs (10–30x)**; faster cold miss | `ctest` (4 DST seeds on x86_64) + `FIDX_OPEN_VERIFY` catches bit flips + `fidx-bench` warm/cold comparison |
| **2. Isolated Single-File `.fidx` + Embedded Page Map + Fast Footer ID** | Embed binary `PAGE_MAP` in `FIDB`, fast EOF footer identity, independent `--sidecar` SSD path | Setup **12.57 s -> <1 ms**, identity **29.11 s -> <1 ms** | Exact `result_digest` parity on 25.66 GB corpus with 0 Parquet scan during open/setup |
| **3. One-Off Selective Query Benchmark (25.66 GB)** | Measure cold/warm one-off single-query latency (0-hit, 1-hit, 10-hit, AND) Full Scan vs Isolated `.fidx` | **100x+** one-off selective query speedup (HDD Parquet + SSD `.fidx`) | Reproducible before/after table + exact `result_digest` parity logged here |

## Decision & Verification Log

- **2026-12-07**: Proposed following `0002` completion audit (`3a9acb0`) and user production constraints (x86_64-only, eliminate unnecessary hot-path CRC, standalone SSD-cacheable `.fidx` isolated from HDD Parquet).

- **Baseline (`eef0b8e`) and Stage 1 (`5fabc44c9edad06485af2e773e5b5ff61d3abb69`)**:
  Retained v1–v4 read behavior; new
  v5 members carry no per-unit checksum. The default trusts immutable
  v5 bytes and protects memory with structural checks; opt-in verification
  checks one CRC32C trailer on the host file, including a FIDB package.
  The release binary emits a single `VPCMPEQW` for all 16 fingerprints.
  All four x86_64 DST seeds passed before and after (3.09 s / 3.48 s).
  The new tests cover trailer verification and malformed references and
  truncated files in FAST mode. GCC covered 143/147 changed executable
  lines.

  Pure-C lookup comparisons below use the 96-query real corpus workload
  with three repeats per mode, GCC Release and one x86_64 core. Times are
  p50 / p95 / p99 in µs. The 10-hit class has 18 samples per cache mode;
  other classes have 54. Candidate counts and fallback counts agreed in
  all 576 samples. Allocation and `pread` counts stayed zero.

  | Cache | Case | v4 | v5 |
  | --- | --- | ---: | ---: |
  | Cold | 0-hit | 5512 / 7660 / 7945 | 3405 / 5113 / 13915 |
  | Cold | 1-hit | 13506 / 25832 / 28643 | 10344 / 20608 / 22039 |
  | Cold | 10-hit | 20633 / 26232 / 26232 | 14214 / 28694 / 28694 |
  | Cold | AND 2 | 18870 / 44327 / 47201 | 12853 / 32184 / 59008 |
  | Cold | AND 3 | 29300 / 74086 / 86042 | 21487 / 51541 / 57878 |
  | Cold | AND 4 | 34441 / 108805 / 120115 | 24961 / 75135 / 138112 |
  | Warm | 0-hit | 5.80 / 12.10 / 17.16 | 1.03 / 3.91 / 4.89 |
  | Warm | 1-hit | 17.71 / 54.50 / 65.07 | 4.97 / 18.31 / 47.86 |
  | Warm | 10-hit | 30.38 / 224.15 / 224.15 | 9.27 / 213.53 / 213.53 |
  | Warm | AND 2 | 31.98 / 493.24 / 660.58 | 13.34 / 565.19 / 628.68 |
  | Warm | AND 3 | 54.06 / 813.47 / 1085.05 | 23.63 / 920.33 / 959.70 |
  | Warm | AND 4 | 42.23 / 151.74 / 210.95 | 9.39 / 37.55 / 74.36 |

  Mean miss bytes fell from 42,496 to 587 logical and 107,861 to
  68,267 kernel cold. Kernel bytes were zero warm. Whole-source warm
  miss improved 5.65×, short of the 0.5 µs target. On the same
  11.45 GB decoded buffers, v4 versus v5 writer calls took 6.09 versus
  4.80 s of wall time, including durable publication (1.88 versus
  2.38 GB/s). Standalone v5 adds only the four-byte trailer per file:
  200,389,632 versus 200,389,680 bytes across the twelve columns.

- **Stage 2**: The native build read 2,882,209,999 compressed bytes
  once in 196 indexed column chunks. It recorded 4,212 data pages
  during value decoding and published one verified FIDB per source.
  Build took 20.25 s across the corpus. The three files total
  200,497,628 bytes, of which 107,408 bytes (0.054%) are page maps.
  The sidecars lived in a separate directory and no Parquet file was
  changed.

  | Setup across three sources | `0002` | `0003` cold / warm |
  | --- | ---: | ---: |
  | Source identity time | 29.11 s | 1.845 ms / 0.112 ms |
  | Source identity Parquet bytes | 25,655,787,875 | 196,608 / 196,608 |
  | Page-map setup time | 12.57 s | 1.199 ms / 9.58 µs |
  | Page-map setup Parquet bytes | 2,882,209,999 | 0 / 0 |

  Each indexed open requested one 64 KiB EOF read, with cold footer
  identity at 0.569–0.666 ms and cold map access at 0.364–0.425 ms.
  The indexed arm only decodes map entries for chunks it needs to
  refine. A separate nullable V2 fixture with mixed encodings and
  prefixes matched 942 oracle rows and exercised dictionary rejection.
  EOF identity assumes an immutable source; it cannot detect a change
  that preserves the size and every footer byte.

  | Source | Queries / exact rows | Full scan cold / warm (s) | Indexed cold / warm (s) |
  | --- | ---: | ---: | ---: |
  | 1 | 33 / 135 | 10.53 / 5.43 | 8.69 / 4.25 |
  | 2 | 32 / 123 | 6.22 / 5.28 | 3.16 / 2.26 |
  | 3 | 31 / 111 | 5.74 / 5.12 | 3.51 / 2.91 |
  | Total | 96 / 369 | 22.49 / 15.84 | 15.36 / 9.42 |

  These batch timings include fresh open and setup. Cold client
  timings varied, especially for source 1. The indexed arm requested
  1.742 GB of compressed Parquet data in each pass, versus 2.882 GB for
  the scan. All cold and warm arms returned the same ordered rows and
  all three exact `result_digest` values recorded in `0002`.
