# FIDX Binary Format Specification (1-OS-Page Branchless 64-Bit Ribbon, 62-Block Map)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. Designed to live isolated on local NVMe/SSD while Parquet stays cold
on HDD/S3, mapped zero-copy via `mmap`.

All integers are little-endian. Single final-stage format (`FIDX_VERSION = 1`,
zero legacy compatibility). One hash (`XXH3-64`) and one file-level checksum
(`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

## Information-Theoretic & Cache-Physics Design

Every column/row-group divides its rows into **62 exact fine blocks (`0..61`)**
(`~4,839` rows/block on 300k-row RGs — matching 4,096-row Parquet pages) and
uses **two 1-OS-page bit-sliced 64-bit Ribbon Maps** (`~1.07×` slots, zero
power-of-2 segment rounding, 4× fewer cold OS page faults than 4-wise Fuse):

1. **`RIBBON1` (Primary 15-Bit 64-Row Bit-Sliced Ribbon, `~2.00 B × D`)**:
   - Single contiguous 240-byte window (`2 × 15 × 8 B` = 1 OS 4 KB page) + 15
     hardware `POPCNT` parities.
   - Bits `6..14`: **9-bit fingerprint (`fp9`)** → **0.195% FPR** (5× tighter
     than BFI5's 9-bit SBBF).
   - Bits `0..5` (`blk6`):
     - `0..61`: **exact single 1/62 RG block** — skips 61/62 (**98.4%**) of the
       RG, 0 bytes in `RIBBON2`.
     - `62`: **hot key** (spans `> 31` of 62 fine blocks = `> 50%` of RG) →
       `FX_ALL_BLOCKS`, 0 bytes in `RIBBON2`.
     - `63`: **multi-block key** (`2..31` fine blocks) → O(1) 1-OS-page probe
       in `RIBBON2`.
   - **Branchless 97% fast path:** misses, single-block hits, and hot keys
     resolve via branchless bitmask math (`fp_ok & ((single & ~hot) | (ALL & hot))`).
2. **`RIBBON2` (Secondary 64-Bit 64-Row Bit-Sliced Ribbon)**:
   - Stores `(fp2 << 62) | exact_mask62` — **exact 1/62 RG block precision**
     plus a 2-bit secondary fingerprint check (`fp2`) in 1 contiguous OS page.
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
|     type 2 = COLUMNS   (C sorted column descriptors + G * 16 B)   |
|     type 3 = RIBBON1   (1-OS-page 15-bit Ribbon: fp9 | blk6)      |
|     type 4 = RIBBON2   (1-OS-page 64-bit Ribbon: fp2 | mask62)    |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
