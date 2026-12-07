# Format review and explorer corrections

This record follows the review of the explorer's delivered sample files.
The 241,767,424-byte sample used FIDX v3 members with artificial duplicate
column aliases. A normal first-source sidecar from the native replay has
four v5 columns and occupies 64,209,020 bytes.

| Concern | Observed cause | Resolution |
| --- | --- | --- |
| Copy columns | The size-test fixture repeated four streams under two additional aliases each | Replaced the delivered file with the normal four-column source and supplied one sidecar per real source |
| FIDB envelope | A file catalog locates columns and the embedded page map | Share metadata and use FIDX v7 for new blocks |
| Shared header | The old package embeds complete column files, repeating source identity and row counts per column | Add a shared block metadata layout while retaining old readers |
| Bloom padding | v3 has 28 zero bytes per filter; v5 retains page-tail reservations | Store new filters contiguously as 32-byte records |
| Bucket padding | v3 has 28 zero bytes per bucket; v5 retains page-tail reservations | Store new buckets contiguously as 96-byte records |
| Ranks | Tiered Bloom filters test membership; direct bucket references locate postings | Explain direct addressing and expose the rank checkpoints used by legacy occupancy |
| Row IDs | Posting deltas accumulate within a list whose IDs remain relative to its row group | Display encoded deltas, reconstructed IDs, and the row-group origin separately |

The real first-source v5 sidecar contains 4,105,504 active Bloom bytes in
4,139,968 stored bytes, and 25,964,544 active bucket bytes in 26,379,840 stored
bytes. Its remaining filter/bucket reservations total 449,760 bytes (0.70%
of the file). The outdated v3 size-test sample amplified both this earlier
layout overhead and the repeated columns.

Verification and the revisions for each correction are recorded below as
their patches are completed.

## Copy-column correction

The first replacements were byte-identical to the three native replay
sidecars from feedback 0003. The final delivered files are rebuilt in the
shared, dense format below. Each contains exactly the four real indexed
columns and its own source's page map. The original size-test fixture
remains outside the workspace outputs for historical benchmark evidence.

## Block catalog explanation

The first patch called the envelope **Block catalog (FIDB)** and explained
its file-level column lookup, source binding, page-map and checksum roles.
It occurs once per sidecar, never once per row group. The follow-up below
uses **Block catalog** and FIDX version 7 to identify the shared layout.
Old standalone readers reject version 7.

## Shared metadata

FIDX v6 / FIDB v5 adds one shared catalog with source identity and row counts.
Column payloads no longer contain nested FIDX headers. Each column retains
its own name, pipeline, hash, seed and 12-byte group layouts. The explorer
decodes these directly and highlights shared row counts at their true offsets.
See [the wire layout](format-v6.md).

Native and JavaScript decoding agree on 896 lookups across 14 fixtures,
including a two-column shared block and shared blocks with/without a page map.
All five CTest checks pass, including malformed shared metadata, FAST bounds
checks, whole-file corruption and range-provider reads. The C++ version
selection passes the required changed-scope cpp-lint check.

## Dense Bloom records

V6 flag bit 0 stores each Split-Block Bloom filter in exactly 32 bytes.
The first real source now uses 4,105,504 stored and active Bloom bytes,
removing 34,464 bytes of reservations. Its sidecar is 64,173,897 bytes.
The shared-header-only version is 64,208,361 bytes.

C/JavaScript parity passes on 16 files and 1,024 fixture lookups, including
375-filter groups spanning the old page boundaries. The first real source
passes 1,035 term/group comparisons and independent page plans. CTest is
5/5. Chromium checks the shared catalog, exact row-count byte highlights,
dense Bloom inspection, inline/list/miss traces and 390-pixel layout.

## Dense bucket records

V6 flag bit 1 stores each bucket in exactly 96 bytes, with no tier padding.
On the first real source this removes 415,296 bytes. Its bucket storage
equals active payload at 25,964,544 bytes. Both dense tiers together remove
449,760 bytes; shared metadata removes another 659 bytes. The final first
source sidecar occupies 63,758,601 bytes.

All four v6 flag combinations pass C/JavaScript parity, including 1024-bucket
groups crossing the old 42-record page boundaries. The 18-file fixture suite
covers 1,296 lookups. All 1,035 real first-source term/group results are
byte-identical to the original v5 sidecar's native oracle. CTest 5/5 and
browser inspection of both tiers pass.

## Rank visibility

The legacy raw occupancy layout stores exclusive `u32` ranks every 512
slots. Roaring occupancy is expanded and its ranks rebuilt once when a
group opens. Both native and explorer lookups add the checkpoint value to
a local popcount covering at most 511 bits. They do not count the whole
occupancy bitmap per lookup.

The explorer now displays checkpoint values and their actual stored byte
locations, or labels them as rebuilt for Roaring. Lookup traces show the
checkpoint, local bit count, popcount and final posting ordinal. Tiered
Bloom and bucket views explain direct reference addressing: Bloom tests
membership, and each bucket slot carries its posting reference, so a
Bloom rank is unnecessary.

Native/JavaScript parity remains 18 files and 1,296 lookups. Independent
bit-by-bit checks agree with every traced rank; explicit tests cover slots
0, 511, 512, 1023 and the final slot. Chromium verifies stored checkpoint
byte highlights, rebuilt Roaring labels and the local-popcount trace.
Measured changed-line coverage is 35/35 JavaScript lines.

## Row-group row IDs

Row IDs already reset to zero in each row group, including after a skipped
group. Posting deltas reconstruct increasing matching IDs inside that
group. The first frame has base zero; later frames carry the preceding
matching row as their delta base. A key's first match need not be row zero.

The inspector and lookup trace now label the group row space, frame base,
encoded deltas and reconstructed group-relative rows separately. Trace
JSON includes the deltas and row-space origin. The fixture uses the same
empty key at group 0 row 0 and group 2 rows 0 and 17, and `solo` at row 7
in both groups. It tests reset behavior without changing actual row IDs.
The v6 posting-page reserved trailer is now labeled consistently with v5.

All 18 fixtures pass 1,296 native/JavaScript comparisons, including row
zero in multiple groups, a zero first delta, nonzero first matches and
continuation frames. Native and FIL-C CTest both pass 5/5. Chromium checks
the decoded delta/row displays, per-group traces, ranks and mobile layout.
Changed-line JavaScript coverage is 30/32 lines; the two unexecuted lines
format the empty row-space label.

## Final real-data verification

| Source | Original v5 bytes | Final shared v7 bytes | Bytes removed | Queries | Exact matches |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 64,209,020 | 63,758,601 | 450,419 | 33 | 135 |
| 02 | 63,954,380 | 63,503,885 | 450,495 | 32 | 123 |
| 03 | 72,334,228 | 71,826,109 | 508,119 | 31 | 111 |

All three final files contain the four original columns, FIDX v7 shared
metadata, v6 payload encoding with layout flags 3, and their source's unchanged page map.
Stored Bloom and bucket bytes equal active record bytes in every source:
there is no tier padding. Posting pages retain their documented fixed-page
layout and reserved trailer.

All 3,329 term/group lookups and independent page plans agree between C and
JavaScript across 49 row groups. The original and dense native candidate
outputs are byte-identical for every source. Native Parquet replay checks
all 96 queries in cold and warm runs against the full-scan row oracle and
result digest; all pass.

| Source | Result digest (SHA-256) |
| --- | --- |
| 01 | `1cd32af53184314d115ba18f7534a322735d0c9098ade36c6b663798e7115c56` |
| 02 | `6f2c151bdc4baec30c37a140793670441471df137d24ba6f9b8811e72c9d984e` |
| 03 | `d8a7e037be346c37c26cf4fbe5c495147f5fc06f192f4d4518bab6e4bdfb6c1a` |

The final native and FIL-C CTest suites pass 5/5. Chromium checks the
delivered first source's four-column catalog, whole-file CRC32C and
candidate/page trace, as well as synthetic rank/delta inspection and a
390-pixel layout. A Debug gcov build measures the replay's changed version
selection line at 1/1 executable lines, with four executions.

FIL-C verification uses `/opt/fil/bin/filcc` with explicit
`--filc-resource-dir=/opt/fil`, the available LLVM 16 `ld.lld`, its C++
runtime library path, and native archive utilities. The bundled archive
and linker binaries fail to load `libc.so.6`; system GNU ld is too old for
the current FIL-C runtime's RELR sections. No installed toolchain files
were modified.

## FIDX block magic

The separate FIDB magic originated with a wrapper containing standalone
FIDX files. Shared blocks no longer need that distinction. New blocks
use `FIDX` with uint32 version 7; standalone versions 1–6 and legacy
FIDB versions 1–5 remain readable. The v6 column encoding is unchanged.
Native verification, reader dispatch and the explorer recognize the
magic/version pair before reading layout-dependent fields. The explorer
selects the block catalog from the parsed layout, including single-column
shared files.

All three delivered files are regenerated as v7. Every byte after the
magic/version and before the checksum is identical to its FIDB v5
predecessor. Their sizes, candidate lists, page maps, exact matches and
result digests remain unchanged.

Native and Fil-C CTest pass 5/5. Twenty fixtures pass 1,440 C/JavaScript
lookups, including legacy shared blocks with a page map and two columns.
Tests reject incorrect magic/version pairs, unknown versions and nonzero
high version bytes. All 3,329 real term/group lookups and page plans pass,
and native cold/warm Parquet replay verifies all 96 queries.
Chromium checks FIDX v7 magic, shared catalog selection, checksum, byte
inspection, row traces, real-file loading and a 390-pixel viewport.
Changed-line coverage is 22/22 executable C lines and 18/18 JavaScript lines.

## Patch references

Each requested concern has a separate commit and exported patch.

| Concern | Commit |
| --- | --- |
| Copy columns | `3de6654` |
| FIDB catalog role | `890b035` |
| Shared block header | `e512b27` |
| Bloom padding | `cd5729e` |
| Bucket padding | `05c5481` |
| Rank visibility | `dfa9342` |
| Row-group row IDs | `1c67ef8` |

Delivered examples live in `outputs/fidx-explorer/` in the parent workspace:
`real-block-01.fidx`, `real-block-02.fidx`, `real-block-03.fidx`, and the
synthetic `demo.fidx`. `large-real.fidx` is an identical convenience copy of
source 01. The `patches/` directory contains the seven original patches
and an eighth patch switching new shared blocks to FIDX v7.
