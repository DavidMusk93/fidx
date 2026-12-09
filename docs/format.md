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

1. **`RIBBON1` (Primary `9..15`-Bit 64-Row Bit-Sliced Ribbon, `1.20–2.00 B × D`)**:
   - Each group chooses minimal `blk_bits ∈ {0, 2, 3, 4, 5, 6}` from Parquet
     page count (`ceil(log2(P + 2))`), packed into the top byte of `r1.seed`
     (zero extra descriptor bytes!).
   - `blk_bits = 0` (`P <= 2` pages, e.g. low-cardinality dictionary columns):
     pure 9-bit RG membership filter (`1.20 B/key`, 0 bytes in `RIBBON2`).
   - `blk_bits ∈ 2..6`: `B = (1 << blk_bits) - 2` exact buckets (`2, 6, 14, 30,
     62`), `r1_bits = 9 + blk_bits` (`fp9` + tag), mapped canonically to the
     62-bit selection mask (zero false negatives, 1-cycle cross-column `AND`).
   - **Branchless 97% fast path** + 1-OS-page contiguous read (`POSIX_MADV_RANDOM`
     + single-threaded `POSIX_MADV_WILLNEED`, with single-span prefetch for
     small columns `<= 256 KiB`).
2. **`RIBBON2` (Secondary `4..64`-Bit 64-Row Bit-Sliced Ribbon)**:
   - Uses only `1 << blk_bits` bit-planes (`4, 8, 16, 32, 64`), storing
     `(fp2 << B) | exact_maskB` — 4×–8× smaller on 3–14 page columns!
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
