# FIDX wire format (v1 and v2)

One `FIDX` member indexes one top-level scalar column of one immutable
Parquet snapshot. A standalone file may hold one member or a block package
of members. No original key bytes occur in the sidecar. Byte order for fixed
integers is little endian. `u32v` below is canonical unsigned LEB128, at most
five bytes, with only four payload bits permitted at byte five. Zero is
`00`. All offsets are in bytes.

## Block package

Put multiple column indexes for the same immutable Parquet block in a single
file with the `FIDB` envelope. The prefix is `FIDB`, `u32` version (`1` or `2`), `u32`
header size, `u32` column count (1–1024), and the 32-byte block identity. The
directory has one record per column: `u64` byte offset, `u64` member length,
`u32` name length, and the nonempty column name bytes. Names have no NUL
and are strictly sorted by bytes. An IEEE CRC-32 over the prefix and directory
ends the header. The header is at most 8 MiB.

Every member is a complete `FIDX` file with member-relative offsets. One
package can contain different member versions, including [v3](format-v3.md).
In envelope version 1, the first member starts immediately after the header
and all members are contiguous. Version 2 rounds the first member's offset
and each following member's offset up to a multiple of 64, filling each gap
with zero bytes. The last member ends at EOF in either version. The packer
requires identical source identities and
row-group counts from all inputs. The reader checks the envelope identity and
CRC, then separately verifies the addressed member's source, column, lengths,
and checksums. It never needs to read other columns' postings. Readers that
only understand `FIDX` must treat `FIDB` as unsupported. An older reader that
supports only envelope version 1 cannot open version 2.

## Keys and predicates

The input is the byte sequence of the stored value (no normalization). Nulls
have no slot; row numbering still includes them. The DSL is `h(r)` or
`h(sub(r, offset, length))`. Spaces and tabs between tokens are allowed.
`offset` is signed decimal, with magnitude at most 2,147,483,647, and `length`
is decimal in `1..2^32−1`. A nonnegative offset starts that many bytes from
the start. A negative offset starts that many bytes before the end. Clamp the
start to `[0, len(r)]`, then return up to `length` bytes. The result can be
empty, including for a nonempty key. For byte equality, build and probe
transform the same key bytes. A byte prefix can be probed only if the slice
starts at a nonnegative offset and the fixed prefix has at least
`offset + length` bytes. This makes every matching row's whole slice identical
to the query's slice. Other predicates contribute no narrowing.

Hash identifier 1: start with `0xcbf29ce484222325 XOR seed`. For each
transformed byte `b` set `x = (x XOR b) * 0x100000001b3`. After the last byte,
apply the following unsigned 64-bit operations (multiplication wraps):

```text
x = (x XOR (x >> 30)) * 0xbf58476d1ce4e5b9
x = (x XOR (x >> 27)) * 0x94d049bb133111eb
x =  x XOR (x >> 31)
```

Hash identifier 2: [XXH64](https://github.com/Cyan4973/xxHash/blob/v0.8.3/doc/xxhash_spec.md#xxh64-algorithm-description)
with the header's 64-bit seed. The returned unsigned digest is used as a
number, independent of host byte order. Both identifiers use the same slot
mapping and the same transformation rules.

`S = ((floor(11 * N / 10) + 7) & ~7)`, computed in unsigned 64-bit arithmetic,
where `N` is the group row count. The slot is `x % S`. ID 1 is a noncryptographic
hash. A collision affects selectivity only, even when it makes a slot too
large to retain.

## Header

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | 4 bytes | `FIDX` |
| 4 | u16 | Version, `1` or `2` |
| 6 | u16 | Flags, `0` |
| 8 | u32 | Header size `H`, including its CRC |
| 12 | u64 | Exact file size |
| 20 | u32 | Row-group count `G` |
| 24 | u8 | Hash identifier: `1` for FNV plus mixing or `2` for XXH64 |
| 25 | u8 | Occupancy mode: `1` for v1 raw only, `2` for v2 per-group tags |
| 26 | u16 | Reserved, `0` |
| 28 | u64 | Hash seed |
| 36 | 32 bytes | Immutable snapshot identity, opaque to the library |
| 68 | u32 | Column byte length `C`, `1..4096` |
| 72 | `C` bytes | Column name, no NUL |
| `72+C` | u32 | Pipeline byte length `P`, `1..64` |
| `76+C` | `P` bytes | Pipeline DSL in ASCII, no NUL |
| `76+C+P` | `G × u32` | Parquet row counts |
| `76+C+P+4G` | `G × u32v`, then zero padding to `5G` bytes | Delta boundaries |
| `H−4` | u32 | Header CRC-32 |

`H = 80 + C + P + 9G`. Boundary `B[0] = H`. The directory varint at position
`g` stores `B[g+1] − B[g]`, so group `g` is `[B[g], B[g+1])`. The last
boundary equals the file size. A zero delta represents a skipped group
(exactly the groups with fewer than 1,024 rows). Equal adjacent boundaries
do not represent an indexed group with no non-null rows; such a group has
its own occupancy payload and CRC. The fixed directory allowance lets the writer place
group data directly in its temporary file before the actual lengths are known.

## Group

| Order | Size | Field |
| ---: | --- | --- |
| 1 | 4 × u32 | Occupied slots `O`, offset stream bytes `D`, posting bytes `L`, ordinal and optional tag |
| 2–3 | `M` | Occupancy payload (described below) |
| 4 | `D` | Occupied slot offsets as `O` delta-encoded `u32v` values |
| 5 | `8 × ceil(O/32)` | Offset checkpoints, interleaved `(next_byte, absolute)` u32 pairs |
| 6 | `L` | Packed postings |
| 7 | 4 | Group CRC-32 |

In v1, the fourth word is the group ordinal. In v2, the lowest 28 bits
are the ordinal and the highest four are the occupancy tag. Tag `0` is
raw; tag `1` is Roaring. Other tags are rejected. Derive `M` by subtracting
`16 + D + 8 × ceil(O/32) + L + 4` from the directory's group length.

- **Raw** is `S/8` bitmap bytes followed by `4 × ceil(S/512)` rank bytes.
  Slot `s` is bit `s % 8` in byte `s / 8`, least significant bit first.
  Rank entries are `u32` exclusive ranks at slots `0, 512, …`.
- **Roaring** is the [portable 32-bit no-run
  form](https://github.com/RoaringBitmap/RoaringFormatSpec). It starts
  with `u32` cookie `12346`, then `u32` container count. Each four-byte
  descriptor holds `u16` high bits and `u16` cardinality minus one;
  descriptors are sorted strictly by high bits. A `u32` offset per
  container follows, measured from the cookie. Container payloads are
  contiguous. Cardinalities through 4,096 use strictly increasing
  `u16` low bits; larger cardinalities use an 8,192-byte bitmap with
  the same bit order as raw. There are no run containers. Every occupied
  slot must be below `S`, and all container counts must sum to `O`. An
  empty bitmap is an eight-byte payload. The writer picks this tag only
  when it saves bytes compared with raw; ties use raw. The reader expands
  the occupancy to the raw bitmap and builds rank checkpoints once
  during validation.

Posting offsets are relative to the start of section 6. Entry 0 has delta
zero. Later entries have positive deltas. A set bit's zero-based ordinal is
the number of set bits strictly preceding it, found by adding its rank
checkpoint to the popcount from that checkpoint up to the slot.

For ordinal `i`, checkpoint `floor(i/32)` describes entry
`j = 32 × floor(i/32)`. `absolute` is the posting offset for entry `j`.
`next_byte` is the zero-based byte position in section 4 **after** the
varint for entry `j`. For `i == j`, use `absolute` directly. Otherwise
seek to `next_byte` and add the next `i − j` deltas to `absolute`; at
most 31 deltas are decoded. With no occupied slots, sections 4–6 are empty.

Each posting begins with its positive row count `K` as a `u32v`. Its list
is omitted when `100*K > 3*N`. Otherwise it is followed by exactly `K`
`u32v` row deltas, first relative to zero and then relative to the previous
row. The first row may be zero; later deltas must be positive. All rows
must be less than `N`. Slots are grouped by hash, so both the count and the
omission test include all keys that collide. An omitted posting returns
its count and no usable list. A clear bitmap bit is a usable empty list.

CRC-32 is the IEEE algorithm (reflected polynomial `0xedb88320`, initial
and final XOR `0xffffffff`). The header CRC covers the bytes preceding it.
Treat each group's CRC input as the concatenation of the snapshot identity,
`u64 seed`, `u32 C`, `u32 P`, the column bytes, the pipeline bytes, the
one-byte hash identifier (omitted for ID 1), the one-byte version `2` for
v2 only, and the group bytes excluding its CRC field. The reader rejects
unknown hash IDs, versions or tags and checks the group ordinal
and CRC to reject misplaced groups. It checks header, source, column, section
bounds, CRCs, bitmap ranks, checkpoint consistency and bounded postings
before narrowing. A reader validates each group on load and then probes
the cached bytes. The CRC detects accidental corruption. The writer and the
expected source identity are trusted; the format provides no authentication.

On commit, the writer `fsync`s a same-directory temporary file, renames it
over the target, and `fsync`s the parent directory. These operations are
relative to the directory descriptor held since writer open. A process killed before
rename can leave an unreferenced temporary file; it leaves the previous sidecar
in place. If directory `fsync` fails after rename, commit reports an I/O error
because durability is unconfirmed. A changed Parquet snapshot requires a new
identity and sidecar; appending does not authorize reuse of old positions.

For `AND`, the reader intersects all usable lists and then requires
`1000 × candidate_count <= N`. An empty usable list/intersection rules the
group out. If no list can narrow or the intersection is too large, read
normally. Neither outcome removes the requirement to apply the original
predicate to any surviving rows.
