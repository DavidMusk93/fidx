# FIDX Binary Format Specification (3-Wise Binary Fuse 63-Block Map)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. Designed to live isolated on local NVMe/SSD while Parquet stays cold
on HDD/S3, mapped zero-copy via `mmap`.

All integers are little-endian. One hash (`XXH3-64`) and one file-level
checksum (`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

## Information-Theoretic Design (BFI-Class Storage + Sub-RG Page Pushdown)

Parquet skips I/O at **data-page / block granularity**, not single-row
granularity. Instead of storing 32-bit row IDs + multi-byte postings
(`8–12 B/key`), FIDX divides each row group into **63 blocks (`0..62`)** and
encodes every column/group as a **16-bit 3-wise Binary Fuse Map**
(`~2.26 bytes / distinct key`):

- **Each `u16` slot stores `(fp10 << 6) | blk6`**:
  - `fp10` (bits `6..15`): 10-bit fingerprint → **0.097% FPR** (10× tighter
    than BFI5's 1% Bloom filter).
  - `blk6` (bits `0..5`):
    - `0..62`: **single-block key** — exact block ID recovered in the same 3
      array loads + 2 XORs (**~13–19 ns/group**, 0 overflow bytes, skips
      62/63 = **98.4%** of the row group!).
    - `63`: **multi-block overflow sentinel** — binary searches the compact
      sorted `(u64 hash, u64 block_mask)` `OVERFLOW` section (keys spanning
      `> 31` blocks store `FX_ALL_BLOCKS` and fall back to sequential scan).
- **Multi-column `AND` (`fidx_and_blocks`)**: a single 1-cycle bitwise `&`
  across 63-bit block masks — zero posting decoding, zero heap allocations.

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
|     type 2 = COLUMNS   (C sorted column descriptors + G * 16 B)   |
|     type 3 = FUSE      (Contiguous u16 3-wise Binary Fuse tables) |
|     type 4 = OVERFLOW  (Sorted (u64 hash, u64 mask) multi-block)  |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
