# FIDX tiered column members (versions 3–5)

## Version 5

v5 keeps the v4 record, frame, and page sizes. The former per-page CRC
positions and the final four bytes of the column header are reserved zero
bytes. A standalone v5 file ends with one little-endian CRC32C over all
preceding bytes, with initial CRC zero. Its header's file size field
excludes those four trailer bytes.

A FIDB v3 package uses the aligned FIDB v2 member directory with its final
four header bytes reserved as zero. All members are v5 and their extents
exclude a member checksum. The last four bytes of the package carry the
CRC32C for the complete envelope, padding, and members.

A FIDB v4 package adds a `PAGE_MAP` to this layout. The column directory
starts at byte 64 rather than 48. Bytes 48–55 and 56–63 hold the map offset
and length as `u64` values. The map starts immediately after the last
member and ends immediately before the single CRC32C trailer. It must be
nonempty. The library treats its bytes as opaque; `fidx_block_page_map()`
borrows a mapped view from the package handle.

The native Parquet tool writes `PMAP` version 1, with little-endian fields.
The 16-byte header holds the four-byte `PMAP` magic, version, row-group
count and indexed column count. The latter three fields are `u32`. A
32-byte directory entry for each `(row group, indexed column)` follows in
row-group order, then workload column order.

| Entry | Fields in order |
| --- | --- |
| Chunk (32 bytes) | dictionary offset `u64` (zero if absent), dictionary length `u32`, data page count `u32`, map-relative offset of the data page records `u64`, Parquet leaf ordinal `u32`, all-pages-dictionary flag `u32` |
| Data page (24 bytes) | Parquet offset `u64`, compressed length `u32` (including page header), first row `u32`, row count `u32`, dictionary-encoding flag `u32` |

Dictionary lengths include their page header. Byte ranges are absolute
in the Parquet file and rows are relative to their group. Replay validates
each used chunk's page records against the footer's byte range, ordinal
and row count before requesting data pages. This map supports flat
required or nullable byte arrays.

These Parquet packages use `SHA256(u64_le(file_size) || footer_bytes ||
u32_le(footer_length))` for the source identity. This binds the package to
the size and footer of an immutable source snapshot. It does not detect
changes to data pages that leave the size and footer intact.

`FIDX_OPEN_FAST` (the default) does not checksum the v5 payload.
It checks structure and accesses only the selected filter and bucket
records and posting pages. Use `FIDX_OPEN_VERIFY` or `fidx_verify_file`
when admitting a file to a trusted cache, then keep the file immutable
while any reader uses it. Corrupted data can change results in FAST mode,
even when it passes all structural checks. Older formats retain their
original integrity checks.

## Version 4

Version 4 keeps the tiered header and descriptor counts from version 3. The
version byte is `4`. The version 3 rules below still apply to version 3.

| Tier | Record | Full page | Group record count |
| --- | ---: | --- | --- |
| Filter | 32 bytes | 127 records, 28 zero bytes, CRC32C | `ceil(distinct / 24)` |
| Directory | 96 bytes | 42 records, 60 zero bytes, CRC32C | v3 bucket count |

Each full page is 4,096 bytes. A nonempty tail uses
`round_up(record_count * record_width + 4, 64)` bytes, with zero padding
before its final CRC32C. There is no page for an empty tail or any padding
per record. The page offsets are relative to each group's tier extent.

Extend the version-bound identity CRC with the four ASCII bytes `FILT` or
`DIRS` for the two tiers. Then use the v3 unit CRC with that identity, the
actual page length, group ordinal and zero-based page index. The posting
layout and CRC rule are unchanged, with the v4 identity. Readers check only
the pages touched by a probe and can reuse a checked directory page while
probing neighboring buckets.

## Version 3

All integers are unsigned little endian. Offsets and alignment below are
relative to the start of the column member, including when it lives inside a
FIDB package. A reader uses the same snapshot, pipeline and query semantics
as [v1/v2](format.md): returned rows are candidates to verify against Parquet.

```text
header (multiple of 64)
  -> (directory, posting pages) for each group in ordinal order
  -> contiguous filter blocks for all groups in ordinal order
```

All three tiers begin at multiples of 64 relative to the column start. A
[version 2 block envelope](format.md#block-package) preserves that alignment
relative to the file. Earlier envelopes can contain unaligned columns.

The first 72 bytes and following name and pipeline fields use the legacy
column layout, except the version and representation bytes are both `3`.
Hash ID `3` is seeded [XXH3-64](https://github.com/Cyan4973/xxHash/blob/v0.8.3/doc/xxhash_spec.md)
with the standard secret and the header seed (`XXH3_64bits_withSeed`).
IDs `1` and `2` retain their original meaning; ID `3` is valid only in v3.
The pipeline is followed by one 16-byte descriptor per group: row count,
directory bucket count, posting page count, and filter block count, as four
`u32`s. Zero padding precedes the final `u32` IEEE CRC-32 of the preceding
header bytes. Header length is `round_up(80 + name_len + pipeline_len +
16 * group_count, 64)`. The declared file length must match the member's
length exactly. Groups with fewer than 1,024 rows and all-null groups have
zero buckets, pages and filter blocks. The former are unavailable; the
latter can reject any indexed predicate.

Each fixed unit ends in a `u32` CRC32C. Start with the legacy versioned member
identity, then extend the Castagnoli checksum with the LE `u32` unit size,
group ordinal, and unit ordinal within its tier followed by the unit bytes
excluding the checksum. CRC extension uses reflected polynomial `0x82F63B78`
and complements its input and output. This binds the checksum to its tier and
location. Validate a unit before using it to exclude candidates.

## Filter and directory

There are `ceil(distinct_hashes / 16)` filter blocks of 64 bytes. The first
eight `u32`s form a split-block Bloom filter, followed by 28 zero bytes and
CRC. For a hash `h`, the block index is `((h >> 32) * block_count) >> 32`.
In lane `i`, set or test bit `(low32(h) * salt[i] mod 2^32) >> 27`. The salts
in order are `47b6137b 44974d91 8824ad5b a2b7289d 705495c7 2df1424b
9efc4947 5c6bfb31` in hexadecimal. A miss needs only this unit.

Each 128-byte directory bucket has 16 `u16` fingerprints, 16 `u32` references,
28 zero bytes, and CRC. Bucket count is a power of two, at least four, sized
so `16 * buckets * 85 >= distinct_hashes * 100`. Insert hashes in ascending
order, in the first free slot of their home bucket (`low32(h) & (buckets-1)`)
or the next bucket, wrapping as needed. Fingerprints use bits 48–63.
A zero reference is empty. A reference with bit 31 set contains one row ID
in bits 0–30; other references are byte offsets relative to the start of
the group's posting pages. Look for matching fingerprints through the first
non-full bucket. Multiple matches make the term unavailable; choosing between
them could omit a valid row. A collision of full hashes combines all rows
with that hash.

## Posting pages

Each 4,096-byte page starts with the used byte count (including that `u32`).
It contains complete consecutive frames, then zero padding up to the CRC at
byte 4,092. A list of two or more rows is split into frames of 128 rows plus
an optional short tail. Each frame starts with four `u32`s: rows remaining
(including this frame), last row ID in the frame, preceding row ID (zero in
the first frame), and next frame reference (zero at the end). The next reference
is strictly larger than the current one. A reader can skip decoding a frame
when its last row is below the smallest remaining intersection candidate.

Rows are encoded as positive deltas from the preceding row, except that the
first row's delta may be zero. In a short frame, StreamVByte stores
`ceil(count / 4)` control bytes followed by the data. Two bits per delta
(low bits first) give the byte length minus one, using the minimum byte length.
One full frame stores a width byte (1–24) followed by `16 * width` bytes.
Assign the 128 deltas to four lanes by ordinal modulo four. Pack the 32
values of each lane into a low-bit-first stream. Store the first `u32` of
each lane in lane order, then the second `u32` of each lane, and so on.
The layout lets SIMD and scalar decoders read the same bytes.

The reader checks the starting reference, extent and count of every frame
it uses. Consecutive frames agree on their remaining counts and row bounds.
Decoded rows must be strictly increasing, below the group row count, and
end at the frame's declared last row. Opening a v3 member does not scan
posting pages; a corrupt unit unrelated to the query need not be read.
