# FIDX Binary Format Specification (`FIDX_VERSION = 1`)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. Designed to live on local NVMe/SSD while Parquet data stays cold on
HDD/S3, read via bounded `pread()` calls with zero `mmap` and zero dynamic-array
exports.

All integers are little-endian. Single final-stage format (`FIDX_VERSION = 1`,
zero legacy compatibility). One hash (`XXH3-64`), optional hardware `SHA-NI`
Parquet EOF identity (`32` bytes), and one file-level `CRC32C` trailer (verified
on demand via `FIDX_OPEN_VERIFY` / `fidx_verify_file`).

## Information-Theoretic & Cache-Physics Design

Every column/row-group divides its rows into **63 exact fine blocks (`0..62`)**
aligned to Parquet data-page boundaries when `page_ends[]` are supplied, and
uses **128-bit Smash-32 Bumped Ribbon (`BuRR`) Maps** (`1.022–1.024×` slots,
seed-invariant starts `fx_mix64(hash)`):

1. **`GLOBAL` Ribbon (`FIDX_SEC_GLOBAL`, type `9`)**:
   - Triggered when `blk_bits == 0`, `2 <= groups <= 54`, and cross-RG key
     reuse saves `>= 15%` storage over per-RG Ribbons.
   - Replaces `G` per-RG Ribbons with 1 file-level `(fp9 | rg_mask)` Ribbon,
     queried lazily via a **single 3-block (`<= 624 B`) stack `pread()`** (0
     syscalls when within the `12 KiB` `fidx_open()` prefix).
2. **`RIBBON1` (`FIDX_SEC_RIBBON1`, type `3`, 3-Tier Striping)**:
   - Minimal `blk_bits ∈ {0, 2, 3, 4, 5, 6}` chosen from Parquet page count
     (`ceil(log2(P + 2))`), packed into the top byte of `r1.seed`.
   - `r1_bits = fp_bits(blk_bits) + blk_bits` (`9 + 0` for RG-only, `8 + 3..6`
     for multi-page groups; `B = (1 << blk_bits) - 1` exact buckets, escape tag
     `B` routes to `RIBBON2`).
   - **Three contiguous tiers**:
     - **Tier 1a**: tiny RGs (`r1.nblocks < 256`) from striped columns.
     - **Tier 1b**: small columns (`total_r1 <= 256 KiB`).
     - **Tier 2**: 256 proportional stripes of full RGs with per-stripe
       **`[FP planes | BLK planes]`** bit-plane separation (misses read only FP
       planes; `BLK` half is lazily loaded on hit).
3. **`BUCKETS` (`FIDX_SEC_BUCKETS`, type `7`) & `BUMP` (`FIDX_SEC_BUMP`, type `8`)**:
   - Prefix-resident sections inside the `12 KiB` `fidx_open()` read.
   - `BUCKETS` stores Delta+LEB128 Varint-encoded Parquet page end-rows per
     exact-page RG (`1 B` length + payload).
   - `BUMP` stores sorted `(u64 hash, u16 val)` records for rare BuRR bumped
     keys (`2 B` count + `10 B` per record, always consulted on hit/miss when
     `bump_count > 0` for `0` omissions).
   - `FX_COL_PREFIX` (`24 B`) stores `(col_bk_bytes, col_bump_bytes)` at bytes
     `16..23` when `!FX_COL_FLAG_GLOBAL` so `fidx_open()` skips `BUCKETS` and
     `BUMP` in **O(1)** without touching their cache lines.
4. **`RIBBON2` (`FIDX_SEC_RIBBON2`, type `4`) & `PAGE_MAP` (`FIDX_SEC_PAGE_MAP`, type `6`)**:
   - `RIBBON2` stores `1 << blk_bits` bit-planes (`(fp1 << B) | exact_maskB`)
     for multi-page / hot keys.
   - `PAGE_MAP` stores raw embedded Parquet page directory bytes read via one
     zero-alloc `pread()`.

## Container Layout (Dynamic Section Directory)

```text
+-------------------------------------------------------------------+
| Header (64 bytes)                                                 |
|   0..3   magic       = "FIDX"                                     |
|   4..7   version     = 1 (u32)                                    |
|   8..11  flags       = 0 (u32)                                    |
|  12..15  sec_count   = S (u32)                                    |
|  16..47  source_id   = 32-byte Parquet EOF SHA-256 identity       |
|  48..55  body_size   = file bytes excluding 4B CRC32C trailer     |
|  56..59  group_count = G (u32)                                    |
|  60..63  col_count   = C (u32)                                    |
+-------------------------------------------------------------------+
| Dynamic Section Directory (S * 24 bytes)                          |
|   { u32 type, u32 flags, u64 offset, u64 size } x S               |
|     type 1 = ROWS      (G * u32 Parquet row counts)               |
|     type 2 = COLUMNS   (C sorted column prefixes + G * 16 B desc) |
|     type 7 = BUCKETS   (Delta+LEB128 exact page end-rows)         |
|     type 8 = BUMP      (Sorted BuRR overflow records)             |
|     type 9 = GLOBAL    (Cardinality-gated file-level Ribbon)      |
|     type 3 = RIBBON1   (Tier 1a + Tier 1b + 256-stripe Tier 2)    |
|     type 4 = RIBBON2   (Multi-page bitmask Ribbon: fp1 | maskB)   |
|     type 6 = PAGE_MAP  (Optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```
