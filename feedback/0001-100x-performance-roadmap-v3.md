---
id: "0001"
title: "100x Performance Roadmap: Zero-Copy 3-Tier v3 Format, Fingerprints & Parallel Radix Build"
status: done
priority: P0
area: [wire-format, lookup, build, io, parquet]
created: 2026-12-07
updated: 2026-12-07
target_gain: "100x+ cold/multi-group lookup, 10-30x warm lookup, 10-25x build throughput"
compat: "Stage 1 is v1/v2 compatible; Stages 2-4 introduce v3 wire format while keeping v1/v2 readers intact"
---

# 0001: 100x Performance Roadmap — Zero-Copy 3-Tier v3 Format, Fingerprints & Parallel Radix Build

## Summary

FIDX has a clean, zero-dependency C11 foundation, but its current v1/v2 wire
format and runtime perform **O(N) I/O and O(N) CPU work on an O(1) cold point
lookup** and suffer up to **~60% false-positive rate on high-cardinality
misses** (forcing wasted posting decodes and Parquet data page reads).

This proposal specifies a **final-stage, production-grade v3 architecture**
(grounded in SOTA storage/query engine practices from RocksDB, ClickHouse,
DuckDB, Tantivy, Velox, and DataFusion) to unlock **100x+ cold/selective query
speedup**, **10–30x warm lookup/intersection throughput**, and **10–25x index
build throughput**, structured into 4 verifiable execution stages for an
implementing agent.

## First-Principles Root Cause

Auditing the current implementation reveals five structural bottlenecks:

1. **O(N) Eager Group Load & Full Posting Validation on First Lookup (The #1 100x Killer)**
   - `read_group()` (`src/lookup.c:298-346`) `malloc`s and `pread`s the **entire**
     row group (bitmap + rank + offsets + checkpoints + all postings, often
     2–10 MiB per group), runs scalar slice-by-8 IEEE CRC-32 over the entire
     payload, expands Roaring into a dense raw bitmap (`calloc` + `fx_roar_decode`
     at `src/lookup.c:325-330`), recomputes all rank checkpoints (`src/lookup.c:338-344`),
     and calls `validate_postings()` (`src/lookup.c:270-296`).
   - `validate_postings()` walks and decodes **every single LEB128 varint of
     every posting list in the group** even when the queried key is absent.
   - Across `G` row groups where 1 group matches, a point query pays `O(total_rows)`
     I/O and CPU.
2. **Row-Count Slot Sizing (`1.1 * N`) & 1-Bit Occupancy = ~60% Miss False Positives**
   - `fx_slots(rows)` (`src/internal.h:43-46`) sizes slots by total rows `N`
     rather than distinct keys `D`. Low-cardinality columns (`domain`) waste
     10–100x space; high-cardinality columns (`url_uri`, `D ≈ N`) have ~60%
     bit density.
   - Consequently, ~60% of misses falsely pass the occupancy check, pay rank +
     offset + posting decode, and trigger **unnecessary Parquet data page reads,
     decompression, and Arrow decoding**.
3. **Syscall/Allocation Overhead & Repeated `FIDB` Opens**
   - `fidx_reader_open()` (`src/lookup.c:231-268`) opens a `FIDB` block package
     independently per column (re-reading and re-CRCing the `FIDB` header `K`
     times with separate caches).
   - Every group read `malloc`s/`pread`s/`free`s; every `fidx_lookup()` `malloc`s
     `out->rows` (`src/lookup.c:428`), and `fidx_and()` allocates per term.
4. **Scalar Hot-Path Primitives (Hardware `DIV`, Branchy LEB128, Naive `fidx_and`, Scalar CRC/Hash)**
   - `fx_hash(...) % slots` (`src/lookup.c:402`, `src/build.c:188`) executes a
     64-bit hardware `DIV` (~40–90 cycles). `bench/micro.c:80-105` already
     implements reciprocal fastmod, but it is not wired into `src/`.
   - `fx_getvar()` (`src/wire.c:33-47`) decodes 1 byte/iteration with
     data-dependent branches (~10–20 cycles/int).
   - `fidx_and()` (`src/lookup.c:442-483`) probes terms in caller order, fully
     decodes every term's posting before intersecting, and runs a branchy linear
     two-pointer merge.
   - `fx_crc_extend()` (`src/wire.c:49-67`) is scalar slice-by-8 (~1.5 GB/s vs.
     20–40 GB/s HW CRC32C); `FIDX_HASH_FNV_MIX` (`src/key.c:102-105`) is a
     serial 1-byte/3-cycle loop; `fx_xxh64()` (`src/xxh64.c`) uses byte-shift
     loads.
5. **Single-Threaded, Cache-Thrashing, Per-Integer-Realloc Build (`src/build.c`)**
   - `fidx_writer_begin()`/`end()` (`src/build.c:170-184, 333-353`) `calloc`/`free`
     `counts` and `row_slots` on every row group.
   - `++w->counts[slot]` and `ids[cursor[slot]++] = r` (`src/build.c:191, 270`)
     do unblocked random DRAM writes.
   - `fx_var()` calls `fx_append()` → `fx_grow()` → `memcpy()` on every integer.
   - `fidx_writer_batch()` (`src/build.c:214-238`) branches per row on offset
     width, validity bitmap, slice mode, and hash ID.

## Architecture / Flow

```text
CURRENT (v1/v2) — Cold Lookup on 1 Key Across G Row Groups:
  fidx_lookup(group g)
    -> pread(ENTIRE group: 2-10 MiB)
    -> scalar IEEE CRC-32 over ENTIRE group
    -> if Roaring: calloc dense bitmap + expand ALL containers + recompute ALL ranks
    -> validate_postings(): decode EVERY varint of EVERY posting in group [O(N)]
    -> check 1 bit -> MISS! (or ~60% FP hit -> decode posting -> Parquet page read)

TARGET (v3 Final-Stage) — Zero-Copy, 3-Tier, Fingerprint-Gated, Page-Framed:
  [Tier 0: Contiguous Cross-Group Filter Block (1 mmap / 1 S3 Range GET for ALL G groups)]
     └─ Per-group 16-bit Binary Fuse / Ribbon Filter OR Split-Block SIMD Bloom
        (>=99.998% miss rejection in ~15 ns; ZERO posting I/O, ZERO Parquet I/O)
           │ hit (<= 0.0015% FPR)
           ▼
  [Tier 1: Zero-Copy 64B-Aligned Slot Directory (mmap or 1 small range read)]
     └─ Distinct-sized power-of-2 SwissTable/F14 (16-bit fp[] + u32 off[])
        OR 2-level MPHF (PtrHash/PTHash) + 16-bit fp[]
        • MSB=1 in off[idx]: K==1 unique row_id INLINED directly (0 posting I/O!)
        • MSB=0 in off[idx]: O(1) direct page+offset pointer (NO rank, NO 31-varint scan)
           │
           ▼
  [Tier 2: 4 KiB–16 KiB Independently HW-CRC32C-Checked Posting Pages]
     └─ Read & HW-CRC32C ONLY the 1 touched page
     └─ Decode via StreamVByte (2<=K<128), SIMD-BP128 with skip-blocks (K>=128),
        or native Roaring containers (K>4096, never expanded to dense bitmap)
     └─ Zero-alloc fidx_scratch -> Cost-ordered Galloping/SIMD fidx_and
```

## Proposed Final-Stage Implementation

### P0 — 100x Cold & End-to-End Wins (v3 Wire Format + I/O)

1. **3-Tier Independently-Checksummed Layout & Lazy Per-Page Validation**
   - Pack all groups' Tier-0 filters contiguously in one section so a single
     `mmap` touch or S3 Range GET covers all `G` row groups.
   - Frame Tier-2 postings into fixed **4 KiB–16 KiB pages**, each ending with
     a hardware **CRC32C**.
   - **Remove eager `validate_postings()` for v3**: verify only the touched
     header, filter, directory bucket, and single posting page's CRC32C plus
     bounds checks during decode.
2. **Distinct-Sized 16-Bit Fingerprint Directory + Inline `K == 1` Row IDs**
   - Size each group's Tier-1 directory to `M = next_pow2(max(D / 0.85, 64))`
     (power-of-2 → `h & (M - 1)` is a 1-cycle bitwise AND).
   - Store 16-bit hash fingerprints in a SIMD-friendly layout (16-way `PCMPEQW`
     probing) to cut miss false positives from ~60% to **0.0015%**.
   - **Inline unique postings (`K == 1`)**: when a slot has 1 row, pack
     `0x80000000u | row_id` directly in `off[idx]`. High-cardinality unique keys
     complete in 1 cache line with zero posting page reads.
3. **Zero-Copy `mmap` + Shared `FIDB` Handle + Pluggable Async I/O**
   - Add `fidx_block_open()` to `mmap` a `FIDB` package once (`MAP_PRIVATE`,
     `MADV_RANDOM`) and vend lightweight column views sharing the mapping.
   - Align v3 fixed tables to 64 bytes for zero-copy, zero-`malloc` access.
   - Abstract storage behind a minimal I/O vtable (`mmap_view` + batched
     `read_ranges`) for `io_uring` and S3/GCS coalesced range reads.
   - Add caller-owned `fidx_scratch` (`fidx_lookup_into`, `fidx_and_into`) for
     zero heap allocations per query.

### P1 — 10–30x Warm CPU & Intersection Wins

4. **SIMD Posting Encodings + Native Roaring**
   - `K == 1`: inlined in Tier-1 slot.
   - `2 <= K < 128`: **StreamVByte** (SIMD `PSHUFB`, branchless).
   - `K >= 128`: **SIMD-BP128 (FastPFor)** in 128-row blocks with block-level
     `(max_row_id, byte_offset)` skip table.
   - `K > 4096`: native **Roaring containers** queried/intersected directly
     without ever expanding to a dense bitmap.
5. **Cost-Ordered, Zero-Decode-First, Galloping/SIMD `fidx_and`**
   - Phase 1: probe Tier-0/Tier-1 metadata for all terms first; short-circuit
     immediately on any miss; sort remaining terms by ascending cardinality `K`.
   - Phase 2: if `K_small == 1`, skip-seek that single row in remaining terms;
     if `K_large / K_small >= 16`, use galloping search + BP128 skip-blocks;
     otherwise use SIMD `VPCMPEQD` / native Roaring container intersection into
     `fidx_scratch`.
6. **Hardware CRC32C, XXH3-64, FastMod, and Pre-Hashed Cross-Group Probe**
   - **CRC32C** with runtime/compile-time SSE4.2 / ARMv8 CRC32 (3-way
     interleaved, 20–40 GB/s) + scalar fallback; `PCLMULQDQ`/`PMULL` for v1/v2
     IEEE CRC-32.
   - **XXH3-64** (Hash ID 3) for 3–5x faster short-key hashing; `memcpy` loads
     in `src/xxh64.c`.
   - Wire `exact_mod` / Lemire fastmod into v1/v2 `src/lookup.c` and
     `src/build.c`; use `h & mask` in v3.
   - Add `fidx_key_prepare()` + `fidx_probe_groups()` to hash a query key once
     across all `G` row groups.

### P2 — 10–25x Build Throughput (`src/build.c`)

7. **Parallel Group Builder + 2-Pass Radix Scatter + Specialized Batch Loops**
   - Expose stateless `fidx_build_group()` for multi-core group builds and
     single-pass `FIDB` assembly (one `fsync` per block package).
   - 2-pass radix partition `(slot, row_id)` by top 8–10 bits into L1/L2-sized
     buckets before counting/scattering to eliminate L3/DRAM thrashing.
   - Hoist `width`, `valid != NULL`, `sliced`, and `hash_id` out of
     `fidx_writer_batch()` inner loops; 4-way unroll + `__builtin_prefetch`.
   - Reuse writer scratch arenas across groups; write directly to pre-sized
     buffers instead of per-integer `fx_var` → `fx_append` → `fx_grow`.

### P3 — End-to-End Parquet Execution

8. **Staged Late Materialization & Coalesced Page Reads**
   - Evaluate the cheapest / dictionary-encoded column first on candidate row
     IDs (matching dictionary codes directly before string materialization),
     then fetch remaining column pages only for surviving rows.
   - Coalesce surviving Parquet page byte ranges within gap thresholds (64 KiB
     NVMe / 1 MiB S3) into vectorized `preadv` / async range requests.
   - Drive production benchmarks from native C++/Rust (`arrow-rs` / DataFusion
     `RowSelection`) rather than pure-Python Thrift parsing in
     `bench/parquet_pages.py`.

## Exact Code Targets

- `include/fidx.h` — `fidx_block_open`, `fidx_scratch`, `fidx_lookup_into`,
  `fidx_and_into`, `fidx_key_prepare`, `fidx_probe_groups`, `fidx_build_group`,
  `FIDX_HASH_XXH3_64`, I/O vtable.
- `src/lookup.c` — wire `exact_mod` for v1/v2; add v3 zero-copy `mmap` reader,
  3-tier lazy validation, cost-ordered galloping/SIMD `fidx_and`.
- `src/build.c` — reuse scratch arenas, hoist `fidx_writer_batch` branches,
  2-pass radix scatter, parallel group builder, v3 encoder.
- `src/wire.c` — HW CRC32C (+ `PCLMULQDQ` IEEE CRC-32), StreamVByte, SIMD-BP128.
- `src/occupancy.c` — native Roaring query/rank/intersection without dense
  expansion; Tier-0 Binary Fuse / Split-Block Bloom filter.
- `src/xxh64.c`, `src/key.c` — `memcpy` unaligned loads, XXH3-64 implementation.
- `src/block.c` — shared `FIDB` `mmap` reader + direct C `FIDB` writer.
- `docs/format.md` (or `docs/format-v3.md`) — normative v3 binary wire spec.
- `tests/dst.c` — v3 deterministic simulation tests + per-page/filter/header
  bit-flip corruption fuzzing.

## Staged Execution Plan & Verification Gates

| Stage | Scope | Target Gain | Acceptance Gate |
| --- | --- | --- | --- |
| **1. Zero-breakage CPU wins (v1/v2)** | Wire `exact_mod` into `src/`, `memcpy` loads in `xxh64.c`, hoist `fidx_writer_batch` branches, reuse writer buffers, cost-order `fidx_and` | **3–5x** build & warm lookup | Existing `ctest` DST suite (4 seeds) + bit-exact v1/v2 compatibility |
| **2. v3 Format + 3-Tier Layout** | Contiguous Tier-0 filter, distinct-sized 16-bit FP directory with inline `K==1`, 4–16 KiB CRC32C posting pages, StreamVByte/SIMD-BP128, lazy validation | **50–500x** cold lookup, **10–30x** warm lookup, **>99.99%** fewer FP Parquet reads | New v3 DST corruption suite (bit-flip every header/filter/page) + `parquet_bench.py` exact `result_digest` parity |
| **3. Zero-Copy `mmap` + Shared `FIDB` + Scratch API** | `fidx_block_open`, 64B-aligned v3 sections, `fidx_scratch` zero-alloc lookup/AND, pre-hashed cross-group probe | **2–5x** additional latency drop, **0** heap allocs/query | `perf stat` / allocator counter: 0 `pread`s on warm `mmap`, 0 `malloc`s per query |
| **4. Parallel Radix Build + HW SIMD** | Parallel `fidx_build_group`, 2-pass radix scatter, HW CRC32C (`SSE4.2`/`ARMv8`), XXH3-64 | **10–25x** build throughput | `parquet_bench.py build` throughput (GB/s) + cross-arch determinism check |

## Decision & Verification Log

- **2026-12-07**: Proposed from full codebase audit of commit `b72919a`.
- **Baseline (`667f7ccac4f84d26b107891a73f72679d5472e8b`)**: Zig 0.17.0 release
  and Fil-C passed all four DST seeds with `-Werror` (Zig CTest: 0.31 s).
  `fidx-micro bench` with CRoaring 4.3.12 passed equality; median modulo
  took 3.344 ns/probe using division and 0.833 ns using a corrected reciprocal.
  The reproducible Parquet fixture used seed 1729, 8 × 65,536 rows, 26,579,776
  input bytes and 49 queries. On CPU 62, XXH64 build used 2,231 ms summed
  column wall time (2,110 ms in C) and wrote 3,503,967 index bytes, excluding
  Bloom. Five repeats per cache mode gave median FIDX cold/warm replay
  of 1,295/903 ms and Bloom of 855/643 ms. FIDX read 6,046 data pages versus
  Bloom's 29,568. Both returned 42,840 exact rows with digest
  `7e6f8f476b277c4361d3c7eeedf1315e01679aaaf8fd9d87a43192b5f37b9772`.
- **Stage 1 (`4a7560528b637363e6c21c982983473768314890`)**: Passed the
  compatibility gate. Zig and Fil-C passed all four DST seeds with `-Werror`,
  including one bit flipped at every byte in a v1 and a v2 header/group,
  and reciprocal tests against division. Twelve generated legacy files and
  all four benchmark sidecars were byte identical before and after. The
  microbench equality check passed (3.292 ns division, 0.851 ns reciprocal).
  In three alternating build pairs reusing Bloom, median summed column
  wall time was 226 → 199 ms, CPU was 199 → 184 ms, and C wall time was
  99 → 86 ms. This repeat exposes the original build wall time as an
  outlier. Five cold/warm FIDX replay repeats measured 1,295 → 1,094 ms
  and 903 → 871 ms respectively. Sidecar bytes, data pages and ordered
  full-scan digest were identical. These gains do not establish 3–5×.
- **Stage 2 (`b75f2bb343089e8b080b7ca1d67fa6a0a2fd480f`)**: Passed the
  v3 corruption and Parquet parity gates. All four DST seeds passed under
  Zig and Fil-C. The v3 fixture flips a bit at every byte of its header,
  each filter and posting page, and its touched directory bucket. Packed,
  cold and warm replay matched the same full-scan digest as the baseline.
  On the baseline fixture, median cold/warm replay improved from
  1,094/871 to 484/319 ms; data pages fell from 6,046 to 5,712 and sidecar
  logical bytes from 1,463,060 to 643,216. Summed column build wall time
  rose from 199 ms (Stage 1 paired median) to 624 ms (one v3 build);
  index size grew from 3,503,967 to 20,361,728 bytes. These measurements
  do not establish the roadmap's target multipliers.
- **Stage 3 (`d012601e866f728e7db1ab6df47303d7a50c41e9`)**: Passed all four
  DST seeds on Zig, Fil-C and GCC. In each seed, linker counters recorded
  zero allocations and zero positional reads across 100 repetitions of v3
  scratch hits, misses, 12-term intersections and prepared group probes.
  Shared block readers survived closing the block; the range adapter
  batched two filter reads and fell back to individual reads on error.
  Full-scan digest parity held for both envelope versions, and all four
  column members were byte identical. On the same version-1 package in
  alternating runs (six repeats per mode and version), median cold/warm
  replay was 528/311 ms before and 588/319 ms after, with 5,712 data pages
  in both. The version-2 aligned package measured 501/365 ms separately.
  Summed build wall time was 624 → 643 ms with unchanged member bytes.
  `fidx-micro` with CRoaring 4.3.12 passed equality (3.328 ns division,
  0.818 ns reciprocal). This fixture does not show the target latency gain.
- **Stage 4 (`7b93eeb5b82f2114d13dbc3282fe94bcabb0db55`)**: The writer builds
  independent groups, appends them in ordinal
  order, and can publish a FIDB with one file sync plus a parent directory
  sync. Stable high-digit histogram and scatter preserve the earlier
  ascending `(hash, row)` order; only large buckets refine another digit.
  All four DST seeds passed on Zig, Fil-C and GCC with strict warnings,
  including corruption checks. The x86-64 and QEMU AArch64 fixtures each
  produced the same six files with runtime CRC and forced scalar CRC,
  including v1/v2 and both v3 hashes. The common package SHA-256 was
  `94eb5a94e774423ef71dde920bb85d6139bcf9f6b7d5bd405628ec53eca3d636`.
  `fidx-micro` passed equality with CRoaring 4.3.12 (3.305 ns division,
  0.816 ns reciprocal). With five alternating builds on the same Parquet
  fixture, Stage 3 to Stage 4 serial XXH64 improved from 656 to 274 ms
  (0.041 to 0.097 GB/s). Stage 4 with two and four workers reached
  232 and 203 ms (0.114 and 0.131 GB/s) with identical sidecars.
  Median summed column CPU time was 627 ms before and 244, 274 and
  281 ms for one, two and four workers respectively. Serial remains the
  default. Four workers with XXH3 took 181 ms unpacked and 191 ms packed
  (0.147 and 0.139 GB/s respectively). Packed and unpacked replay both
  returned the same 42,840 rows and full-scan digest as the baseline,
  with 5,712 pages read. Packed cold/warm replay measured 502/330 ms with
  XXH3. Unpacked XXH64 measured 622/302 ms.
  The four required acceptance gates passed; the speedup targets were
  not reached on this fixture. Native Roaring postings, galloping/SIMD
  intersections, accelerated legacy IEEE CRC, and the native Parquet
  late-materialization path remain follow-up proposals outside these gates.
