# FIDX Binary Format Specification (Final-Stage Dynamic Struct)

One standalone `.fidx` file indexes 1–1,024 columns of one immutable Parquet
snapshot. It is designed to live completely isolated from the Parquet file
(e.g., cached on local NVMe/SSD while Parquet stays on HDD or object storage)
and is mapped zero-copy via `mmap`.

All integers are little-endian. One hash (`XXH3-64`) and one file-level
checksum (`CRC32C` trailer, verified on demand via `FIDX_OPEN_VERIFY` /
`fidx_verify_file`, never on the hot lookup path).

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
|     type 2 = COLUMNS   (C sorted column descriptors + layouts)    |
|     type 3 = FILTERS   (contiguous 32B Split-Block Bloom blocks)  |
|     type 4 = BUCKETS   (contiguous 96B 16-slot fp/ref buckets)    |
|     type 5 = POSTINGS  (contiguous StreamVByte / BP128 frames)    |
|     type 6 = PAGE_MAP  (optional embedded Parquet page directory) |
+-------------------------------------------------------------------+
| Contiguous Section Payloads                                       |
+-------------------------------------------------------------------+
| Whole-File CRC32C Trailer (4 bytes)                               |
+-------------------------------------------------------------------+
```

## Section Details

1. **Fast Parquet Identity (`source_id`)**
   `SHA-256(u64_le(parquet_file_size) || parquet_footer_bytes || u32_le(footer_len))`.
   Computed in a single EOF read (< 0.2 ms even on 25+ GB HDD files).

2. **`COLUMNS` (Type 2)**
   Columns are sorted lexicographically by name. Each column record consists of:
   - 24-byte prefix: `u64 seed`, `u16 name_len`, `u16 pipe_len`, `u32 flags`, `u64 reserved`
   - `name` bytes (UTF-8, no NUL), `pipeline` ASCII DSL (`h(r)` or `h(sub(r, off, len))`)
   - `G` group descriptors of 12 bytes each: `u32 buckets`, `u32 filter_blocks`, `u32 posting_bytes`.
     Offsets into `FILTERS`, `BUCKETS`, and `POSTINGS` accumulate contiguously in `(column, group)` order.

3. **`FILTERS` (Type 3 — Tier 0)**
   Contiguous 32-byte (256-bit) Split-Block Bloom filters (`ceil(D / 24)` blocks
   per group, ~10.7 bits/distinct key, zero padding). Block index:
   `((h >> 32) * filter_blocks) >> 32`. Each of the 8 `u32` lanes tests bit
   `((u32)h * salt[lane]) >> 27` — 1 cache line per probe.

4. **`BUCKETS` (Type 4 — Tier 1)**
   Contiguous 96-byte buckets (`power-of-2 >= 4`, `<= 85%` load):
   - Bytes `0..31`: `16 * u16` fingerprints (`(u16)(h >> 48)`), probed in 1 AVX2 `VPCMPEQW` instruction.
   - Bytes `32..95`: `16 * u32` references:
     - `0`: empty slot
     - `0x7fffffff`: omitted high-frequency slot (`count > 3% * N`)
     - `bit 31 == 1`: **inline `K == 1` row ID** in bits `0..30` (zero posting I/O!)
     - `bit 31 == 0`: 1-based byte offset into the group's `POSTINGS` slice

5. **`POSTINGS` (Type 5 — Tier 2)**
   Contiguous self-framed posting lists (zero 4 KiB page padding waste).
   Each frame starts with a 16-byte header:
   `u32 remaining_rows`, `u32 last_row`, `u32 prev_row`, `u32 next_ref` (`0` on last frame).
   - `take == 128`: 4-lane interleaved **BP128** (`u8 width` in `1..24`, followed by `16 * width` bytes).
   - `take < 128`: **StreamVByte** (`ceil(take / 4)` 2-bit control bytes + little-endian deltas).
   - `fidx_and_into` skips entire frames whenever `last_row < smallest_remaining_candidate`.

6. **`PAGE_MAP` (Type 6 — Optional)**
   Application-defined binary Parquet page offset directory embedded directly
   in `.fidx` so selective Parquet reads require zero upfront Parquet scanning.
