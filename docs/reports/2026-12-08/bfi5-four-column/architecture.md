---
doc_id: fidx-bfi5-architecture-2026-12-08
kind: reference
status: archived
authority: evidence
applies_to:
  - four-column-fidx-bfi5-comparison
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - code/replay.cc
  - run-evidence/campaign.jsonl
---

# Current Tide BFI5 v2 architecture

BFI5 stores membership information for Parquet row groups. A negative probe
can skip a group; a positive probe requires reading original Parquet values.
The four-column experiment uses the native writer and pruning reader from
FringeDB `40547f42b157158fbe78597a7c032623e292e0e5`, with a small offline
builder adapter. Its [results](report.md) and [run details](run-details.md)
describe that particular path.

The read-only deployment inspection observed Tide `1.1.0.8194`, StreamEngine
`6225112be738776a8acb32875e0a6aa616dca8da`, and 49 BFI5 version-2 headers
among 56 selected paths; seven were unavailable. This is a bounded observation,
not a fleet-wide version guarantee. Revision and archive hashes are recorded
in [source provenance](source-provenance.json).

## Build and query layers

```text
+------------------------------------------------------------------------+
| Layer 1: original Parquet and offline builder                          |
| +--------------------------------------------------------------------+ |
| | Decode one column of one row group into nullable strings           | |
| +--------------------------------------------------------------------+ |
|                                   |                                    |
|                                   v                                    |
| +--------------------------------------------------------------------+ |
| | HLL sketch plus bounded distinct-value set                         | |
| | At most 4096 distinct values and 1 MiB distinct bytes              | |
| +--------------------------------------------------------------------+ |
|                 |                                |                     |
|                 v                                v                     |
| +-------------------------------+ +----------------------------------+ |
| | Complete bounded set          | | Abandon exact values             | |
| | Encode EXST                   | | Revisit vector; encode SBBF      | |
| +-------------------------------+ +----------------------------------+ |
+------------------------------------------------------------------------+
                                     |
                                     v
+------------------------------------------------------------------------+
| Layer 2: native BFI5 finalization                                      |
| +--------------------------------------------------------------------+ |
| | Choose one structure per column; promote exact groups if           | |
| | needed, build eligible summary, write descriptors and detail       | |
| +--------------------------------------------------------------------+ |
+------------------------------------------------------------------------+
                                     |
                                     v
+------------------------------------------------------------------------+
| Layer 3: native pruning and exact Parquet recheck                      |
| +--------------------------------------------------------------------+ |
| | Check schema, original column identity and row-group coverage      | |
| +--------------------------------------------------------------------+ |
|                                   |                                    |
|                                   v                                    |
| +--------------------------------------------------------------------+ |
| | Probe summary when available, then row-group detail                | |
| | Unavailable pruning retains groups for exact filtering             | |
| +--------------------------------------------------------------------+ |
|                                   |                                    |
|                                   v                                    |
| +--------------------------------------------------------------------+ |
| | Decode retained target chunks and compare full original bytes      | |
| | Require exact ordered rows and independent oracle digest           | |
| +--------------------------------------------------------------------+ |
+------------------------------------------------------------------------+
```

## Row-group payload construction

The adapter's [`buildBfi`](code/replay.cc) visits only `domain`, `url_uri`
(logical `uri`), `log_id` and `device_id`. It materializes nullable strings
for one column/group at a time, then visits non-null values. Null is omitted
from these equality-membership payloads; an empty string is an ordinary value.
The workload tests keep their meanings distinct.

Every non-null value enters the native HLL sketch. The sketch has precision
14 and 16,384 one-byte registers, or 16 KiB. A block-level sketch merges its
row-group sketches. These sketches are process-local and are not serialized
in BFI5; they guide construction, not query evaluation.

The bounded set keeps original distinct bytes until a value would exceed the
1 MiB byte gate or distinct count exceeds 4,096. The value-length gate occurs
**before deduplication**, matching the pinned producer's behavior. Once
abandoned, the set is cleared and does not recover later in that group.

| Builder outcome | Native payload | Construction |
| --- | --- | --- |
| Complete bounded distinct set | `EXST`, encoding `1` | Sorted unique original bytes |
| Abandoned exact set | `SBBF`, encoding `2` | Revisit materialized values and insert their native value hashes |

For the adapter's SBBF detail, `ndv` is
`min(UINT32_MAX, max(4097, HLL.ConservativeEstimate()))`.
The native block count is `max(1, ceil(ndv * 9 / 256))`. Each 32-byte block
has eight 32-bit lanes; a value chooses one block and sets one bit in each
lane. The 9-bit setting sizes the Bloom payload; it does not store row IDs or
original key bytes and does not guarantee a measured false-positive rate.

EXST uses a 32-byte payload header, ULEB128 length-prefixed sorted values,
and four-byte sparse offsets every 32 values plus a terminal offset.
Serialization therefore costs more than distinct-value bytes alone.
The native promotion rule requires the **encoded** exact payload to fit
within 1 MiB and have no more than 4,096 values.

## Finalization and file layout

`WriteBfi5File` invokes native summary construction and file planning.
The final descriptor chooses one representation for an entire column. A
column remains EXACT_SET only when every covered group has a complete,
bounded exact payload. Otherwise, native finalization converts its exact
groups to SBBF by validating and decoding those payloads, without rereading
Parquet. A missing or unpromotable payload can yield NOT_BUILT.

At this revision, SBBF columns are detail-only. Exact block summaries are
retained only when the merge fits the memory bounds and the summary is
smaller than half the detail. A missing process-local sketch after restart
also skips summary construction; detail remains usable.

| File component | Layout and purpose |
| --- | --- |
| Header | 64 bytes; `BFI5`, version `2`, byte-order marker, header CRC32C, schema fingerprint, Parquet/covered group counts, descriptor directory and complete file length |
| Column descriptor | 80 bytes per column; original physical ordinal, name hash/logical identity, structure, offsets/lengths, record count, summary span and hash geometry |
| Optional `BSUM` | 40-byte section header, 32-byte records and membership payloads for summarized group ranges |
| `BDTL` | 32-byte section header, 32-byte records and per-group payloads |
| Membership payload | `EXST` or `SBBF`; headers, checksums and native encoded contents |
| Alignment | Native padding is included in complete file size |

The file descriptor structure values are `0 = NOT_BUILT`, `1 = EXACT_SET`,
`2 = SBBF`, `3 = legacy`. BFI5 version 1 can wrap a BFI3 blob; that is
separate from the native version-2 experiment.

The accepted real files finalize `domain` as EXACT_SET and the other three
columns as SBBF. Both synthetic fixtures start with per-group choices
`2, 1, 1, 1, 2` in every column and finalize all four columns as structure
`2`. The [raw build records](run-evidence/campaign.jsonl) preserve both
`adaptive_groups` and final `structures`, preventing these stages from being
mistaken for one another.

Production also has low-cardinality auto-disable and a complete-file budget.
The pinned reader header identifies the low-cardinality threshold as a
distinct/total ratio below 2%; budget enforcement drops the largest built
column contributions to NOT_BUILT until the budget fits. This experiment
omits auto-disable and the table finalizer's 1% file budget, while retaining
adaptive native payload selection. Its storage comparison requires all
four columns to be built.

## Pruning, identity and fallback

[`bfiScan`](code/replay.cc) opens the native reader through `ReadForPruning`
and calls `ProbeBfi5` with the original physical column ordinal, column name,
schema fingerprint, row-group count and complete equality literal. The
synthetic physical order differs from logical workload order, so substituting
logical ordinals would fail the positive oracle checks.

An available probe returns a row-group bitmap. A false bit skips the group;
a true bit retains it. An unavailable probe falls back to all applicable
groups. A missing summary means detail probing, not an empty result.
Native open/status errors fail this benchmark rather than silently becoming
accepted performance samples.

The adapter unions retained groups for queries on the same column, decodes
each retained target chunk in full, and dispatches exact original-byte
comparisons to its queries. It verifies ordered `(group, row)` results before
emitting a digest. BFI's `candidates` counts query-weighted retained rows,
while `decoded_rows` counts actual chunk decode work after batching.

FIDX `h(r)` stores row candidates and a page map. It selects pages, decodes
selected pages and rechecks the original bytes. This finer candidate
granularity explains the sparse-hit differences in this experiment:
URI decoded rows are 12,288 for FIDX versus 900,000 for BFI. Dense hits can
erase this advantage, and the sampled domain hits favor BFI.

## Boundaries established by this experiment

The retained negative control uses `1 MiB - 1` distinct bytes but exceeds
1 MiB after EXST serialization. The native finalizer cannot promote that
payload, emits NOT_BUILT, and the forced-coverage gate rejects the run.
The accepted exact boundary instead uses 1,039,835 distinct bytes plus
8,740 bytes of overhead, totaling `1 MiB - 1`.

The schema fingerprint is reconstructed for the offline writer/reader pair.
Exact result equality does not independently qualify that reconstruction for
the live producer. The adapter does not invoke the Velox `SealedBatch`
builder, asynchronous finalization, or fsync. These generation measurements
include original-chunk reads, decoding, materialization, encoding and ordinary
file writes; they are not live ingestion throughput.

Native implementation anchors, all at the pinned FringeDB revision:
`v2/storage/bfi5_writer.h`, `v2/storage/bfi5_writer.cc`,
`detail/bfi5_reader.h`, and `detail/block_filter_index.h`.
Only the public benchmark adapter and source hashes are included here;
the native SDK and original Parquet remain authorized private artifacts.
