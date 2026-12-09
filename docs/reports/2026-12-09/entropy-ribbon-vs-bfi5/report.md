---
doc_id: fidx-entropy-ribbon-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - entropy-ribbon-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Entropy Ribbon FIDX versus Tide BFI5 v2

Entropy Ribbon met both storage goals: **55.85 MB** overall and
**100,470 B** for `domain`. The domain hit and frequent cases matched
BFI5's Parquet read bytes but remained slower warm. The three
high-cardinality cold misses met target; the domain miss and both
batch targets missed.

## Matched run

[Feedback 0010](../../../../feedback/0010-entropy-blkbits-and-domain-fix.md)
repeats [0009](../ribbon64-madv-vs-bfi5/report.md) at
`06e79f3ad4e898116faea20df540cae46b832e9e`. Both arms cover `log_id`,
`device_id`, `domain`, and `url_uri`; all FIDX columns use `h(r)`. The
same three TLB captures hold **14,051,789 rows, 49 row groups**, and
**2,765,414,661 bytes** of compressed indexed chunks. Parquet, workload,
and oracle hashes match 0009, including all 36 file-local queries.
BFI5 runs with forced four-column coverage, outside its production
auto-disable and file-budget policies.

The stock `fidx-parquet-replay` build and all five CTest checks passed
against the pinned Tide Arrow/Parquet 8 SDK. The measured adapter retains
the materializing build and oracle checks. It calls the new page-hint API
before column-group encoding and includes the new dictionary reuse in
`refine()`. The runner, full-scan and BFI5 executable, and loaded
runtime libraries are the same as in 0009.

There are three paired builds and three cold/warm replay trials per
file, with alternating arm order and serial execution on CPU 8 of a
shared Xeon Platinum 8457C host. Cold uses eviction advice; warm reopens
in the same process without a second eviction. All times and work counters
are medians of the three source-summed trial values. Fresh BFI5 is the
paired control; 0009 is a separate session. Generation includes decode,
materialization, construction, file output and cleanup. File and
directory syncs are timed for FIDX; BFI5 closes without equivalent syncs.
Verification and file hashing are outside generation timers.

## Block widths and storage

0010 puts `blk_bits` in the high byte of the primary descriptor's seed
word. A live group with zero bits uses a 9-bit membership filter and
rechecks the whole group on a match. Otherwise a group uses
`(1 << blk_bits) - 2` buckets, expanded to the canonical 62-bit mask.
Nonempty primary and secondary tables store `9 + blk_bits` and
`1 << blk_bits` bit planes respectively, including one guard block per
table. `RIBBON2` is absent for zero bits. The report counts one layout
per source/group, using the final build of each file; all build trials
are verified separately.

The effective builder hint here is the data-page count. The pinned
replay has a special case for dictionary-only chunks with at most four
pages, but the recording path does not set `Chunk::dictionary_only`;
that field is set when the page map is read back. The implementation
can read a descriptor with two block bits, but its page-hint chooser
emits only 0 and 3–6 for populated groups. The report shows the emitted
widths rather than assuming one width for an entire column.

| Source | 0009 FIDX (B) | Entropy Ribbon (B) | Fresh BFI5 v2 (B) |
| --- | ---: | ---: | ---: |
| `01` | 21,470,692 | 18,262,396 | 12,007,936 |
| `02` | 22,126,028 | 18,890,396 | 12,520,608 |
| `03` | 22,108,596 | 18,696,980 | 12,552,992 |
| **Complete total** | **65,705,316** | **55,849,772** | **37,081,536** |

| Section | 0009 total (B) | 0010 `01` (B) | 0010 `02` (B) | 0010 `03` (B) | 0010 total (B) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `ROWS` | 196 | 60 | 68 | 68 | 196 |
| `COLUMNS` | 3,556 | 1,100 | 1,228 | 1,228 | 3,556 |
| `RIBBON1` | 60,294,000 | 17,631,496 | 18,230,296 | 18,043,224 | 53,905,016 |
| `RIBBON2` | 5,304,320 | 596,416 | 624,000 | 617,344 | 1,837,760 |
| `PAGE_MAP` | 102,680 | 33,136 | 34,616 | 34,928 | 102,680 |
| Header, directory and CRC | 564 | 188 | 188 | 188 | 564 |
| **Complete total** | **65,705,316** | **18,262,396** | **18,890,396** | **18,696,980** | **55,849,772** |

The complete files are **55.85 MB**, **15.00%** smaller than 0009 and
**1.506×** the size of BFI5. Both complete-size limits passed. All
9,855,544 saved bytes came from the two Ribbon payload sections.
MB uses decimal bytes. Median complete generation took **25.737 s**
versus **26.264 s** in 0009 and **23.393 s** for fresh BFI5.

| Column | `blk_bits` distribution, row groups | 0010 `RIBBON1` (B) | 0010 `RIBBON2` (B) | 0009 column (B) | 0010 column (B) | BFI5 column payload (B) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `domain` | `0`: 49 | 96,840 | 0 | 647,846 | **100,470** | 2,404,789 |
| `device_id` | `0`: 2; `3`: 47 | 10,249,848 | 304,064 | 15,849,983 | 10,560,503 | 7,419,744 |
| `log_id` | `0`: 2; `4`: 47 | 24,098,648 | 72,576 | 28,186,710 | 24,186,086 | 16,036,384 |
| `url_uri` | `0`: 1; `4`: 1; `6`: 47 | 19,459,680 | 1,461,120 | 21,019,969 | 21,001,905 | 11,219,392 |

All 196 column-group layouts are populated. The FIDX column totals
include their descriptors and page-map records, excluding 808 shared
bytes. BFI5 column payloads are the native summary and detail extents
and exclude its shared overhead. Domain is **23.94× smaller** than
that BFI5 payload and passed both domain size limits.

## Domain replay

For dictionary-only chunks, 0010 can reuse the buffer from dictionary
rejection when refining retained data pages. Logical Parquet bytes
count the compressed data ranges requested, including dictionaries.
They exclude footer and sidecar reads. A row-group membership match
can retain more rows overall, so fewer dictionary requests do not
ensure lower summed bytes or latency.

| Cache | Domain case | Exact matches | 0009 ms | 0009 Parquet B | 0010 ms | 0010 Parquet B | BFI5 ms | BFI5 Parquet B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | `sample_hit` | 54 | 236.631 | 7,168,254 | 237.089 | 6,816,004 | 202.620 | 6,816,004 |
| Cold | `sample_hot` | 696,698 | 350.460 | 10,523,113 | 345.366 | 9,994,795 | 301.268 | 9,994,795 |
| Cold | `miss` | 0 | 14.486 | 0 | 13.710 | 0 | 8.212 | 0 |
| Warm | `sample_hit` | 54 | 179.162 | 7,168,254 | 178.767 | 6,816,004 | 159.632 | 6,816,004 |
| Warm | `sample_hot` | 696,698 | 257.722 | 10,523,113 | 255.579 | 9,994,795 | 233.194 | 9,994,795 |
| Warm | `miss` | 0 | 0.654 | 0 | 0.611 | 0 | 0.532 | 0 |

The hit and frequent cases requested **352,250 B** and **528,318 B**
less than 0009, respectively. Their decoded row counts did not change:
7,401,069 for the hit and 11,045,798 for the frequent case. The read
reduction is consistent with removing the repeated dictionary request.
Even at equal logical data bytes, the 0010 warm medians were **12.0%**
and **9.6%** above fresh BFI5, so matching bytes did not reach runtime
parity.

## Cold misses and twelve-case batch

Small primary spans (at most 256 KiB before page alignment) get a single
`WILLNEED` request per query/file probe instead of per-group requests.
The experiment observes the combined layout, advice, and replay changes.
`lookup_s` includes key preparation and batched probes for FIDX;
BFI5's phase wraps the native index probe after its index open.
`kernel_bytes` comes from Linux process-accounted `read_bytes`.
It does not identify the file, count faults, or establish physical
device reads. Cold is eviction-advised.

| Cold miss | 0009 ms | 0010 ms | Fresh BFI5 ms | 0009 kernel B | 0010 kernel B | BFI5 kernel B |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `domain` | 14.486 | **13.710** | 8.212 | 335,872 | 282,624 | 1,179,648 |
| `url_uri` | 13.014 | **13.987** | 27.336 | 376,832 | 389,120 | 15,261,696 |
| `log_id` | 14.574 | **14.446** | 83.325 | 385,024 | 393,216 | 23,834,624 |
| `device_id` | 13.038 | **14.279** | 18.195 | 385,024 | 380,928 | 7,528,448 |

The 0010 lookup medians were 1.609 ms (domain), 2.053 ms (URI),
2.410 ms (log), and 1.842 ms (device); the results retain all three
arms' phase times. Domain improved but missed 9.5 ms. URI, log,
and device stayed below 15 ms and beat fresh BFI5. FIDX read zero
logical Parquet data bytes on all four misses. BFI5 retained 3,731,371
logical data bytes for the log miss, then returned zero exact rows.

| 12-case batch | 0009 FIDX (s) | Entropy Ribbon (s) | Fresh BFI5 (s) | BFI5 / Entropy Ribbon | 0010 targets |
| --- | ---: | ---: | ---: | ---: | --- |
| Cold | 4.166846 | **4.208818** | 9.422950 | **2.239×** | Missed: ≤4.1 s and ≥2.25× |
| Warm | 3.300126 | **3.339900** | 8.473460 | **2.537×** | Missed: ≤3.25 s and ≥2.55× |

The batch medians rose by 42 ms cold and 40 ms warm versus 0009. The
current batch requested 484,146,115 logical Parquet bytes and decoded
43,398,656 positions, up from 483,221,862 bytes and 43,390,464 positions.
Speedups divide the fresh BFI5 median by the FIDX median; paired ratios
are retained separately in the results. Per-trial ratios ranged from
2.202× to 2.312× cold and 2.372× to 2.630× warm.

## Exactness and evidence

Each replay path checks exact ordered `(row group, row)` positions
against the original oracle, and each `result_digest` is bound to the
original manifest and corresponding full scan. The runner calls
`fidx_verify_file` on each retained FIDX sidecar. It replays the final
fresh pair per file as in 0009.

All **702/702** replay records matched ordered rows and digests. All
**9/9** FIDX files passed `fidx_verify_file`; readback checked the
lengths and hashes of all 18 artifacts. All nine BFI5 files matched
0009 byte for byte. An independent rebuild reproduced the measured
adapter and FIDX library, and public archive re-aggregation reproduced
the published results without the private files.

The [evidence archive](evidence.tar.gz) contains raw trials, CTest logs,
sidecar readbacks, and reproduction scripts. See
[results](results.json) for paired medians, group widths and target
checks, [source provenance](source-provenance.json) for input and binary
identities, and [reproduction](reproduce.md) for commands.
