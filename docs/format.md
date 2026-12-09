# FIDX Binary Format Specification (Dual 4-Wise Binary Fuse 60-Block Map)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. Designed to live isolated on local NVMe/SSD while Parquet stays cold
on HDD/S3, mapped zero-copy via `mmap`.

All integers are little-endian. One hash (`XXH3-64`) and one file-level
checksum (`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

## Information-Theoretic Design (~1.88 B/key, Exact 60-Block Precision)

Every column/row-group divides its rows into **60 exact fine blocks (`0..59`)**
and uses **two 4-wise Binary Fuse Maps** (`1.075×` slot overhead, pure O(1)
4-XOR lookup, zero binary search, zero posting lists):

1. **`FUSE1` (Primary 4-Wise 14-Bit Packed Binary Fuse, `~1.88 B × D`)**:
   - `val14 = A1[h0] ^ A1[h1] ^ A1[h2] ^ A1[h3]` (~23–24 ns/group).
   - Bits `5..13`: **9-bit fingerprint (`fp9`)** → **0.195% FPR** (5× tighter
     than BFI5's 9-bit SBBF).
   - Bits `0..4` (`blk5`):
     - `0..29`: **single 2-block pair** (`[2*blk5, 2*blk5+1]`) — skips 29/30
       (**96.7%**) of the RG, 0 bytes in `FUSE2`.
     - `30`: **hot key** (spans `> 30` of 60 fine blocks = `> 50%` of RG) →
       `FX_ALL_BLOCKS`, 0 bytes in `FUSE2`.
     - `31`: **multi-block key** (`2..30` fine blocks across `>=2` pairs) →
       O(1) probe in `FUSE2`.
   - Packed byte length: `cap ? ((cap * 14 + 7) / 8 + 2) : 0` (2-byte trailing
     guard allows branchless unaligned 32-bit reads).
2. **`FUSE2` (Secondary 4-Wise `u64` Binary Fuse, exact 60-block mask)**:
   - Stores `(fp4 << 60) | exact_mask60` — **exact 1/60 RG block precision**
     (~5k rows/block on 300k-row RGs, matching 4,096-row Parquet pages) plus a
     4-bit secondary fingerprint check (`fp4`, rejects 93.75% of multi-block
     false positives).
3. **Multi-column `AND` (`fidx_and_blocks`)**: 1-cycle bitwise `&` across
   60-bit block masks (0 heap allocations, 0 posting decoding).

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
|     type 2 = COLUMNS   (C sorted column descriptors + G * 24 B)   |
|     type 3 = FUSE1     (4-wise 14-bit packed: fp9 | blk5)         |
|     type 4 = FUSE2     (4-wise u64 exact 60-block: fp4 | mask60)  |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
