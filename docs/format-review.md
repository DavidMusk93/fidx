# Format review and explorer corrections

This record follows the review of the explorer's delivered sample files.
The 241,767,424-byte sample used FIDX v3 members with artificial duplicate
column aliases. A normal first-source sidecar from the native replay has
four v5 columns and occupies 64,209,020 bytes.

| Concern | Observed cause | Resolution |
| --- | --- | --- |
| Copy columns | The size-test fixture repeated four streams under two additional aliases each | Replaced the delivered file with the normal four-column source and supplied one sidecar per real source |
| FIDB envelope | A file catalog locates columns and the embedded page map | Make its file-level role explicit in the inspector |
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

The replacement files are byte-identical to the three native replay sidecars
from feedback 0003. Each contains exactly the four real indexed columns and
its own source's page map. The original size-test fixture remains outside the
workspace outputs for historical benchmark evidence.

## Block catalog explanation

The explorer now calls the envelope **Block catalog (FIDB)** and explains
its file-level column lookup, source binding, page-map and checksum roles.
It occurs once per sidecar, never once per row group. Retaining distinct
file magic lets old single-column readers reject a multi-column file safely.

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
