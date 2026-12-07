---
id: "0003"
title: "SSD-Isolated Single-File Sidecar with Embedded Page Map, Zero Hot-Path CRC & x86_64-Only SIMD"
status: done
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

- **Stage 2 (`fac14a2708e47391215e685d78a4e9880116adb9`)**:
  The native build read 2,882,209,999 compressed bytes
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
  All four x86_64 DST seeds passed under GCC and FIL-C, including
  map checksum and extent corruption. A large-footer fixture also
  confirmed the second read and the identity formula independently.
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

- **Stage 3 (`c2bac093a5d79937f825f3fadce9298da1445bee`)**:
  Each sample opened a single Parquet source for one query.
  The timer includes source open, the EOF footer identity, metadata
  decoding, FIDB and column reader open, map access, lookup, and exact
  Parquet recheck. It excludes loading the workload and oracle, eviction
  advice, and computing the result digest. The scan arm reads all rows of
  only the columns that query references. The three sparse local Parquet
  files have 25.66 GB of logical extent and 2.883 GB of allocated blocks.
  The four indexed columns account for 2.882 GB of compressed input.
  Point queries use
  `fidx_lookup_into`; AND uses `fidx_and_into`. The initial trial sent
  points through `fidx_and_into`, whose selectivity cutoff forced a scan
  in 12 groups of the first source's 10-hit case. The point lookup
  reduced the query's compressed Parquet requests from 725.749 MB to
  213.560 MB and eliminated those fallbacks.

  For each source we chose the first workload ordinal with 0, 1 or 10
  hits and one term, and the first nonempty AND. Each case has three
  serial trials per cache mode. All runs used GCC 8.3 Release, Arrow 20,
  and one x86_64 Xeon Platinum 8457C CPU (CPU 62, NUMA node 1, no memory
  binding or guest frequency control). The disk arm put `.fidx` in a
  separate directory on the disk that held Parquet. The tmpfs arm used
  a byte-identical standalone copy. Cold trials advised file eviction;
  warm trials reopened the same files after the cold run. The host
  exposed only rotational virtual disks, so tmpfs is a memory-resident
  cache proxy. No physical SSD latency was measured.

  Latencies are medians in milliseconds over three trials per cell.
  Compressed Parquet data requests exclude the 64 KiB EOF read.
  None of the twelve indexed cases fell back to a scan.

  | Source | Case / ordinal | Scan cold / warm (ms) | Disk cold / warm (ms) | tmpfs cold / warm (ms) | Candidates | Parquet scan → indexed (MB) |
  | --- | --- | ---: | ---: | ---: | ---: | ---: |
  | 1 | 0-hit / 0 | 4913.180 / 4317.700 | 6.013 / 0.215 | 1.090 / 0.155 | 0 | 863.251 → 0 |
  | 1 | 1-hit / 6 | 4960.700 / 4318.250 | 17.151 / 6.355 | 12.846 / 6.332 | 12 | 863.251 → 1.358 |
  | 1 | 10-hit / 12 | 4861.240 / 4309.940 | 1446.840 / 991.458 | 1464.320 / 1043.750 | 90,678 | 863.251 → 213.560 |
  | 1 | AND / 15 | 5065.080 / 4376.680 | 315.444 / 204.729 | 304.206 / 205.842 | 417 | 867.281 → 35.005 |
  | 2 | 0-hit / 0 | 4989.230 / 4639.230 | 6.542 / 0.235 | 0.991 / 0.109 | 0 | 866.507 → 0 |
  | 2 | 1-hit / 6 | 4949.660 / 4556.920 | 744.735 / 520.139 | 756.420 / 527.866 | 320 | 866.507 → 104.360 |
  | 2 | 10-hit / 12 | 5006.890 / 4388.470 | 395.797 / 250.729 | 384.523 / 246.665 | 559 | 866.507 → 56.609 |
  | 2 | AND / 14 | 5219.010 / 4563.020 | 42.263 / 20.643 | 29.544 / 20.595 | 2 | 870.331 → 1.690 |
  | 3 | 0-hit / 0 | 4718.560 / 4401.930 | 8.480 / 0.233 | 1.121 / 0.171 | 0 | 830.520 → 0 |
  | 3 | 1-hit / 6 | 4651.390 / 4098.310 | 24.654 / 11.153 | 19.330 / 8.891 | 4 | 830.520 → 1.740 |
  | 3 | 10-hit / 12 | 4783.810 / 4336.250 | 409.053 / 261.206 | 417.503 / 313.858 | 850 | 830.520 → 55.212 |
  | 3 | AND / 13 | 4885.300 / 4454.930 | 20.411 / 9.391 | 17.523 / 10.505 | 1 | 834.996 → 0.693 |

  Pooled cold medians use nine samples per case and placement.
  Speedup is the scan median divided by the indexed median.

  | Case | Scan (ms) | Disk (ms / speedup) | tmpfs (ms / speedup) | Median storage bytes: scan / disk / tmpfs |
  | --- | ---: | ---: | ---: | ---: |
  | 0-hit | 4913.180 | 6.545 / 751× | 1.072 / 4585× | 883,032,064 / 86,016 / 12,288 |
  | 1-hit | 4924.540 | 24.655 / 200× | 19.330 / 255× | 883,032,064 / 1,863,680 / 1,765,376 |
  | 10-hit | 4861.240 | 409.915 / 11.9× | 417.503 / 11.6× | 883,032,064 / 66,101,248 / 65,904,640 |
  | AND | 5035.110 | 42.263 / 119× | 29.544 / 170× | 887,119,872 / 1,835,008 / 1,691,648 |

  All warm samples reported zero kernel storage reads. For indexed cold
  samples, median footer identity was 583 µs on disk and 647 µs with
  tmpfs. Median package open was 437 / 28 µs, map access 370 / 7 µs,
  and lookup 8787 / 91 µs. The cold misses read no Parquet data pages.
  The 10-hit class stayed below the 100× target: scattered candidates
  caused 55–214 MB of compressed page reads per query, so faster index
  placement made little difference.

  Each of the 216 samples agreed with the exact rows independently
  obtained from the original full-scan workload. The digests below
  hash ordered `(original_query_ordinal, group, row)` tuples of three
  little-endian `u32`s. Query 0 for all sources returned no rows and
  hashed to `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`.

  | Source | Ordinal | Rows | `result_digest` in all arms and cache modes |
  | --- | ---: | ---: | --- |
  | 1 | 6 | 1 | `5696507e8a666e22b7d36f747d113e1ffe83860f57d5bf05131f0e7413f827b8` |
  | 1 | 12 | 10 | `45cbedc87f169f8db2aaad27d3f7d8ad804765fd867915e44f0b2ab2e59a228b` |
  | 1 | 15 | 1 | `4ef549f6914db1bedddfcc42c2c811dcbc84f9286122261e9927a56985f7a84e` |
  | 2 | 6 | 1 | `766c7d8060dcec8c60510c743b002ca3ce002be3df78a354c640df2c2e85d887` |
  | 2 | 12 | 10 | `01f3d51eadf2c8dba64fa8fda50b1cb6005094ca3f822c515a825aec51a4c6ee` |
  | 2 | 14 | 1 | `d9b6a7ec8f389d96acf797a1d53f962680fc2d2815bab44e16aa5511998c6e94` |
  | 3 | 6 | 1 | `ae9ac15f1c4aacc5c6c63d49548c2e5a3ef0689827d92f56521a4cc0fcd7a833` |
  | 3 | 12 | 10 | `8e2d939fe2fd812b5110f182aea45d966c927a83c3d3c34f45f3611bde8e4263` |
  | 3 | 13 | 1 | `72232cd3a16bc832a189fe17a15b9eb7eda28984435da45c3f48103b4db9f302` |

  The four GCC DST seeds and mixed nullable fixture passed. The CLI
  rejected invalid ordinals; GCC covered all 59 changed executable
  benchmark lines.
