# FIDX Binary Format Specification (Dual 3-Wise Binary Fuse 62-Block Map)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. Designed to live isolated on local NVMe/SSD while Parquet stays cold
on HDD/S3, mapped zero-copy via `mmap`.

All integers are little-endian. One hash (`XXH3-64`) and one file-level
checksum (`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

## Information-Theoretic Design (Zero Overflow Table, ~2.26 B/key)

Every column/row-group divides its rows into **62 fine blocks (`0..61`)** and
uses **two 16-bit 3-wise Binary Fuse Maps** (pure O(1) 3-XOR lookup, zero
binary search, zero posting lists):

1. **`FUSE1` (Primary `u16` Binary Fuse, `~2.26 B × D`)**:
   - `val = A1[h0] ^ A1[h1] ^ A1[h2]` (~13–19 ns/group).
   - Bits `6..15`: **10-bit fingerprint (`fp10`)** → **0.097% FPR** (10× tighter
     than BFI5's 1% Bloom).
   - Bits `0..5` (`blk6`):
     - `0..61`: **single-block key** — skips 61/62 (**98.4%**) of the RG, 0
       bytes in `FUSE2`.
     - `62`: **hot key** (spans `> 8` coarse super-blocks = `> 50%` of RG) →
       `FX_ALL_BLOCKS`, 0 bytes in `FUSE2`.
     - `63`: **multi-block key** → O(1) probe in `FUSE2`.
2. **`FUSE2` (Secondary `u16` Binary Fuse, `~2.26 B × D_multi`)**:
   - Stores a **16-bit coarse super-block bitmask** (`bit c` covers 4 fine
     blocks `[4c .. min(4c+3, 61)]`) — **7.1× smaller** than 16-byte overflow
     entries and pure O(1) 3-XOR lookup.
3. **Multi-column `AND` (`fidx_and_blocks`)**: 1-cycle bitwise `&` across
   62-bit block masks (0 heap allocations, 0 posting decoding).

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
|     type 3 = FUSE1     (Primary u16 Binary Fuse: fp10 | blk6)     |
|     type 4 = FUSE2     (Secondary u16 Binary Fuse: coarse16 mask) |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
