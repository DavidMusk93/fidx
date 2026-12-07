# Standalone FIDX v6 and shared FIDX v7

One immutable Parquet source has one block catalog. The source identity and
row-group row counts are shared by every column. Column payloads contain
only buckets, posting pages and Bloom filters, with no nested FIDX headers.
All integers are little-endian. The whole file ends with one CRC32C.

```text
+------------------------------------------------------------+
| FIDX v7 shared block                                       |
| [prefix + row counts] -> [sorted column records + layouts] |
|                                   |                        |
|                                   v                        |
| [column payloads] -> [optional PMAP] -> [whole-file CRC32C]|
+------------------------------------------------------------+
```

| Prefix offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | `FIDX` |
| 4 | 4 | Version 7 |
| 8 | 4 | Shared header size |
| 12 | 4 | Column count |
| 16 | 32 | Source identity |
| 48 | 8 | Page-map offset, zero if absent |
| 56 | 8 | Page-map size, zero if absent |
| 64 | 4 | Row-group count G |
| 68 | 4 | Reserved zero |
| 72 | 8 | File size excluding the CRC32C trailer |
| 80 | 4G | Row counts in metadata order |

After the row counts, each column record has a 32-byte prefix followed by
its name, pipeline text and G × 12 layout bytes:

| Record offset | Bytes | Field |
| --- | --- | --- |
| 0 | 8 | Absolute payload offset |
| 8 | 8 | Payload size |
| 16 | 8 | Hash seed |
| 24 | 2 | Name length |
| 26 | 1 | Pipeline length |
| 27 | 1 | Hash identifier |
| 28 | 2 | Layout flags |
| 30 | 2 | Reserved zero |
| 32 | variable | Name, then pipeline, then group layouts |

Each group layout contains three uint32 values: bucket count, posting-page
count and Bloom-filter count. Row counts are not repeated here. The header
has no alignment gap or redundant checksum reservation. Payloads follow it
contiguously, including empty columns. Within each column, group buckets and
posting pages come first, followed by all groups' filters.

Standalone FIDX v6 retains the single-column 72-byte prefix and 16-byte group
descriptors used by v5, plus its file checksum. Its layout flags occupy the
uint16 at offset 6. In a shared block, each record carries the equivalent
flags; there is no per-column file prefix. Unknown flags are rejected.

Flag bit 0 stores Bloom filters contiguously, exactly 32 bytes per record.
There are no page tails, alignment bytes or checksum reservations in this
tier. The whole-file CRC32C protects these bytes.

Flag bit 1 stores buckets contiguously, exactly 96 bytes per record: sixteen
uint16 fingerprints followed by sixteen uint32 references. Zero references
denote unused slots; they are table capacity, not padding. The default v6
writer sets both bits (flags = 3). Flags 0, 1 and 2 remain readable and
select the original v5 layout independently for any tier whose bit is clear.
Posting pages retain their 4096-byte address space; references are relative
to each column/group's posting extent, which does not require file alignment.

FIDX v1–v6 and FIDB v1–v5 keep their original readers and layouts.
Legacy FIDB v5 has the same shared layout, with `FIDB` at offset 0 and
version 5 at offset 4. New shared blocks use `FIDX` and version 7 so the
format version alone distinguishes the block from standalone columns.
Both magic and version must match; FIDB v7 and unknown versions are rejected.
The block version is a uint32, while standalone versions use the original
uint16 version field. Headerless column payloads retain v6 encoding.
Selecting `fidx_writer_use_v6` before the first group writes standalone v6
with `fidx_writer_commit`, or shared v7 with `fidx_block_commit`.
