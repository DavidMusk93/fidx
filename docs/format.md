# FIDX Binary Format Specification (Entropy-Optimal Dynamic Struct)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. It is designed to live completely isolated on local NVMe/SSD while
Parquet stays on HDD or object storage, mapped zero-copy via `mmap`.

All integers are little-endian. One hash (`XXH3-64`) and one file-level
checksum (`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

## Information-Theoretic Design (Zero Redundancy)

1. **No redundant Bloom filter**: A separate Bloom filter duplicates membership
   information already present in the 16-bit fingerprint table. Instead, FIDX
   splits buckets into **Structure-of-Arrays (`TAGS` || `REFS`)** with `fp == 0`
   reserved as the **EMPTY sentinel** (real `0` maps to `1`, preserving
   15.99998 bits of entropy):
   - **Miss**: touches **only 1 cache line** (32 B in `TAGS`), runs 1 AVX2
     `VPCMPEQW` (or 2 SSE2 `PCMPEQW`), sees `tags[15] == 0`, and stops without
     ever touching `REFS` — **0.02% FPR** (50× tighter than a 10-bit Bloom!).
   - **Hit**: the exact `(bucket, slot)` is already known → 1 direct load from
     `REFS` (zero separate Bloom probe).
2. **Entropy-adaptive `REF16` mode**: When a row group has `rows <= 65,536` and
   all keys are unique (`K == 1`), `REFS` stores **16-bit row IDs** (`2 B/slot`
   instead of `4 B/slot`), approaching the Shannon lower bound (`~4.5 B/row`).
3. **1-byte header for short postings (`2 <= K < 128`)**: Eliminates 16-byte
   skip-frame header waste on short postings; long postings (`K >= 128`) use
   `0x80` + 16-byte skip header + 4-lane BP128 for O(log K) frame-skipping.
4. **Selection Pushdown & Entropy-Grounded Thresholds (`3/100` and `1/1000`)**:
   - **Omitted slot (`K > 3/100 * N`)**: `REF32` encodes `0x40000000 | K` —
     **zero row IDs stored**, exact `row_count` preserved for cardinality
     estimation in 0 posting bytes.
   - **AND-chain pushdown cutoff (`final_count > 1/1000 * N`)**: `fidx_and_into`
     and `fidx_select_and` return `FIDX_UNAVAILABLE` (with exact `out_count`),
     instructing the Parquet engine **not to push down** and to scan the row
     group sequentially instead.
   - **Information-theoretic duality**: For Parquet data pages holding
     $r_{\text{page}} \approx 1{,}000$ rows each, the Bernoulli expected page
     hit fraction for scattered selectivity $p = K/N$ is
     $P_{\text{hit}} = 1 - (1 - p)^{r_{\text{page}}} \approx 1 - e^{-p \cdot r_{\text{page}}}$.
     At $p = 1/1000$, $P_{\text{hit}} = 63.2\%$ (the random-seek vs sequential
     scan crossover). Two independent predicates at the storage cutoff
     $p_1 = p_2 = 3/100$ intersect to $p_1 p_2 = 0.0009 < 1/1000$ — making
     `3/100` (per-slot storage) and `1/1000` (final selection pushdown) exact
     mathematical duals. When `PAGE_MAP` provides the exact page count $M$,
     `fidx_should_pushdown(K, N, M)` evaluates $K / M \le \ln 2 \approx 0.69$.

## Container Layout (Dynamic Section Directory)

```text
+-------------------------------------------------------------------+
| Header (64 bytes)                                                 |
|   0..3   magic       = "FIDX"                                     |
|   4..7   version     = 1 (u32)                                    |
|   8..11  flags       = 0 (u32)                                    |
|  12..15  sec_count   = S (u32)                                    |
|  16..47  source_id   = 32-byte Parquet EOF footer identity        |
|  48..55  body_size   = file bytes excluding 4B CRC32C trailer     |
|  56..59  group_count = G (u32)                                    |
|  60..63  col_count   = C (u32)                                    |
+-------------------------------------------------------------------+
| Dynamic Section Directory (S * 24 bytes)                          |
|   { u32 type, u32 flags, u64 offset, u64 size } x S               |
|     type 1 = ROWS      (G * u32 Parquet row counts)               |
|     type 2 = COLUMNS   (C sorted column descriptors + G * 12 B)   |
|     type 3 = TAGS      (Contiguous 32B blocks: 16 * u16 fp16)     |
|     type 4 = REFS      (Parallel 16*u16 [REF16] or 16*u32 [REF32])|
|     type 5 = POSTINGS  (Compact 1B-short SVB / 0x80 skip BP128)   |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
