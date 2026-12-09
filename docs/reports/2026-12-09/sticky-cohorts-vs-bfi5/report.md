---
doc_id: fidx-sticky-cohorts-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - sticky-cohorts-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Sticky-cohort Ribbon and unified ranges versus Tide BFI5 v2

0013 cut the `device_id` cold miss from **23.450 ms to 6.257 ms** while
passing **702/702** exact replay checks and **9/9** native file checks.
The sparse URI hit preserved one page per file and took **15.735 ms**
warm (**58.03×** fresh BFI5). Interleaving rose from **67 to 114 of 196**
column-group layouts, short of 150. The warm batch passed at **3.15926×**
BFI5; the cold batch fell just short at **2.74735×**.

## Matched run and range API

[Feedback 0013](../../../../feedback/0013-unified-ranges-fp-tuning-sticky-cohorts.md)
repeats the [0012 comparison](../interleaved-exact-ribbon-vs-bfi5/report.md)
at `314c8f677f2dbf99b447a6de0e26c1ed49147415`. Both arms cover only
`log_id`, `device_id`, `domain`, and `url_uri`, with FIDX using full-value
`h(r)`. Matching Parquet, workload and oracle hashes bind **14,051,789 rows
in 49 groups** and the same **36** file-local representatives. BFI5 uses
the original native executable and rebuilds all four columns, outside
production auto-disable and the storage budget.

The stock Parquet replay and five CTest checks passed against the pinned
Tide Arrow/Parquet 8 SDK. The timed adapter uses the unified six-argument
`fidx_emit_ranges(reader, group, rows, mask, emit, ctx)`. Single-column
exact-page masks pass their reader; the canonical mask from `fidx_and_blocks`
uses a null reader. The native test includes uneven exact-page boundaries
and a conjunction with a uniform column. `nm` found one `fidx_emit_ranges`
definition and no `fidx_emit_group_ranges` symbol in each of `libfidx.a`,
the stock `fidx-parquet-replay`, and the timed adapter. The old name remains
in a source comment at the measured revision; no executable uses it.
The real corpus verifies equality queries; the conjunction path is covered
by the native test. The benchmark does not exercise Format Explorer.

The four-column chunks occupy 2,765,414,661 compressed bytes. Each file
contributes three paired builds and three paired replay trials.
The runner alternates order and holds CPU affinity at 8 on a shared
Xeon Platinum 8457C host. Cold means eviction-advised; warm reopens
within the same process. Values are medians of three source-summed trial
values. Fresh BFI5 is the paired control and 0012 is a prior run on the
same inputs. FIDX build times include durable file publication, whereas
the BFI5 writer closes without equivalent syncs; verification is untimed.

## Upgrade compatibility

Build FIDX sidecars and native callers with the same revision. The 0013
fingerprint widths change the serialized `RIBBON1` layout while
`FIDX_VERSION` stays at `1`. An older sidecar can pass `fidx_verify_file`,
which checks the magic, version, body length and CRC, yet fail `fidx_open`
when the reader derives different section extents. Regenerate older
sidecars from Parquet before opening them with 0013.

The C symbol `fidx_emit_ranges` also kept its name when its signature
changed from four arguments to six. Linking can succeed with an old
caller object even though it passes the wrong arguments. Recompile
callers against the 0013 header and relink with the matching library.
A future format and ABI version change could make both mismatches fail
at the respective boundary. The reported parity covers fresh sidecars
and callers built together; the symbol audit cannot establish ABI
compatibility.

## Serialized cohorts and storage

An interleaved run is a maximal sequence of at least two flagged groups
in the same file and column with the same `blk_bits`, primary block
count and seed. Coverage sums groups in these runs across the **196**
column-group layouts. For an unchanged `blk_bits`, the builder may reuse
the previous primary block count if it lies between `min_nb` and
`min_nb + floor(min_nb / 12) + 32`. New sizing adds roughly 2.5% to
`min_nb` before rounding large counts. Ribbon retries can change the seed
or grow the allocated block count. The primary fingerprint is now 9 bits
for `blk_bits=0`, 10 bits for `blk_bits=2–3`, 8 bits for `blk_bits=4`, and
9 bits for `blk_bits≥5`. Sizing and fingerprint changes both affect
storage. Run counts describe layout; they do not measure page faults
or which pages the kernel prefetched.

| Column | Run lengths on `01` | Run lengths on `02` | Run lengths on `03` | 0013 runs | 0012 groups covered | 0013 groups covered |
| --- | --- | --- | --- | ---: | ---: | ---: |
| `domain` | 4, 6, 2 | 17 | 5, 10 | 6 | 6 | 44 |
| `device_id` | 2 | 2, 2 | 2, 3 | 5 | 13 | 11 |
| `log_id` | 15 | 2, 9, 2 | 2, 3, 2, 5 | 8 | 34 | 40 |
| `url_uri` | 2, 2, 2, 2 | 2, 2 | 2, 2, 3 | 9 | 14 | 19 |
| **Total** | **9 runs** | **8 runs** | **11 runs** | **28** | **67** | **114** |

Coverage grew by 47 layouts, 38 of them in `domain`. It reached 58.2%,
36 layouts short of the target. The `device_id` coverage fell by two and
`url_uri` gained five. The longest run spans 17 domain groups on file
`02`, with a 2,448-byte two-stripe probe window before alignment. The
largest such window is 2,880 bytes for the 15-group `log_id` run on
`01`. Either window can straddle a 4 KiB boundary.

| Source | 0012 FIDX (B) | 0013 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 17,730,068 | 18,308,932 | 12,007,936 |
| `02` | 18,341,580 | 18,846,380 | 12,520,608 |
| `03` | 18,200,524 | 18,695,316 | 12,552,992 |
| **Total** | **54,272,172** | **55,850,628** | **37,081,536** |

FIDX grew by 1,578,456 B (2.91%), all in `RIBBON1`. It is now 1.506×
the size of BFI5. The `device_id` attributed bytes grew by 1,737,240 B;
`log_id` and `url_uri` each shrank. All nine fresh BFI5 sidecars match
0012 byte for byte. Complete median build took **24.875 s** for FIDX
(24.906 s in 0012) and **24.034 s** for fresh BFI5.

| Section | 0012 bytes | 0013 bytes |
| --- | ---: | ---: |
| `ROWS` | 196 | 196 |
| `COLUMNS` | 3,556 | 3,556 |
| `RIBBON1` | 52,422,912 | 54,001,368 |
| `RIBBON2` | 1,726,720 | 1,726,720 |
| `BUCKETS` | 15,472 | 15,472 |
| `PAGE_MAP` | 102,680 | 102,680 |
| Header, directory and CRC | 636 | 636 |

| Column | `blk_bits` (groups) | 0012 attributed bytes | 0013 attributed bytes |
| --- | --- | ---: | ---: |
| `domain` | 0 (49) | 88,174 | 115,230 |
| `device_id` | 0 (2), 3 (47) | 9,860,479 | 11,597,719 |
| `log_id` | 0 (2), 4 (47) | 22,865,270 | 22,731,118 |
| `url_uri` | 0 (1), 4 (1), 6 (47) | 21,457,369 | 21,405,681 |

Column attribution includes its descriptors, Ribbon tables, bucket
ends and page map entries. The shared bytes are `ROWS`, the three
16-byte `PAGE_MAP` headers, and file headers, directories and CRCs.

## Cold misses

`kernel_bytes` is Linux process-accounted `read_bytes`, not per-file
device traffic. `PAGE_MAP` is copied on demand. Zero map bytes show
the replay skipped the copy; an absent key can still require a candidate
recheck. This small panel measures behavior of the original misses and
does not estimate a general false-positive rate.

| Miss | 0012 FIDX (ms) | 0013 FIDX (ms) | Fresh BFI5 (ms) | 0012 FIDX kernel B | 0013 FIDX kernel B | Fresh BFI5 kernel B | 0013 target |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `device_id` | 23.450 | **6.257** | 18.657 | 1,736,704 | 245,760 | 7,528,448 | Pass: <12 ms |
| `domain` | 6.464 | **5.845** | 8.992 | 159,744 | 188,416 | 1,179,648 | Pass: <8 ms |
| `log_id` | 5.518 | **5.814** | 81.563 | 155,648 | 139,264 | 23,834,624 | Pass: <8 ms |
| `url_uri` | 12.339 | **6.177** | 26.387 | 569,344 | 225,280 | 15,261,696 | — |

All 36 FIDX cold-miss observations skipped the page-map copy and
read zero logical Parquet bytes. In 0012, the device miss on `01`
decoded 300,000 rows (1,464,033 B) and the URI miss on `02` decoded
4,096 rows (290,164 B). Both rechecks disappeared here. Device
lookup time was 2.011 ms versus 1.887 ms in 0012; the end-to-end
drop came with the removal of the Parquet recheck. Fingerprint
widths and primary sizing changed together, so the run does not
isolate their effects on the candidate decision.

| Warm domain case | 0012 FIDX (ms) | 0013 FIDX (ms) | Fresh BFI5 (ms) | Logical Parquet bytes, each arm |
| --- | ---: | ---: | ---: | ---: |
| `sample_hit` | 168.629 | 163.462 | 155.496 | 6,816,004 |
| `sample_hot` | 245.773 | 247.702 | 256.313 | 9,994,795 |

## One-page URI and batch

Sparse URI query ordinal `3` retains its original one-hit-per-file
oracle. Each of the **18 cold and warm file/trial observations**
decoded exactly one 4,096-row data page; that is **12,288 rows** across
the three files per trial. Logical Parquet bytes include necessary
dictionaries and exclude footer and sidecar reads.

| Sparse URI metric | 0012 FIDX | 0013 FIDX | Fresh BFI5 |
| --- | ---: | ---: | ---: |
| Decoded rows | 12,288 | **12,288** | 900,000 |
| Logical Parquet bytes | 2,996,364 | **2,996,364** | 171,430,877 |
| Cold (ms) | 40.594 | **41.577** | 1,028.643 |
| Warm (ms) | 15.779 | **15.735** | 913.140 |

Warm URI passed both the 16 ms cap and the 50× speedup gate (**58.03×**).
FIDX took about the same time as 0012; the larger speedup also reflects
a slower BFI5 median in this session.

| 12-case batch | 0012 FIDX (s) | 0013 FIDX (s) | Fresh BFI5 (s) | 0012 paired-control speedup | 0013 paired-control speedup | 0013 target |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| Cold | 3.416022 | 3.436953 | 9.442500 | 2.75435× | **2.74735×** | Miss: ≥2.75× |
| Warm | 2.618017 | 2.670027 | 8.435310 | 3.13084× | **3.15926×** | Pass: ≥3.1× |

The scorecard divides the BFI5 median by the FIDX median inside
each campaign. Individual 0013 paired ratios spanned 2.719–2.790×
cold and 3.090–3.230× warm. The 0013 batch requested 358,057,881
logical Parquet bytes versus 358,348,045 in 0012. That decrease
matches the removed 290,164 B URI recheck. FIDX batch time rose
slightly in both modes; warm speedup rose because BFI5 also took longer.

## Verification and evidence

All 702 timed records passed exact ordered `(row group, row)` and
`result_digest` verification against the bound manifest and scan.
All nine FIDX artifacts passed `fidx_verify_file`. The audit reconciled
all 18 build hashes and lengths, recovered the per-column sections and
runs from serialized bytes, and matched every bucket boundary against
the page map. The rebuilt static archive and timed executable were byte
identical to the measured ones. For the stock replay, the symbol audit
records the original CMake artifact hash; the independent rebuild covers
the archive and timed executable. The last fresh pair per file feeds replay.

The [evidence archive](evidence.tar.gz) contains the raw trials, build
and CTest receipts, symbol audit, and sidecar readback. See
[machine-readable results](results.json), [source provenance](source-provenance.json)
and the [reproduction guide](reproduce.md).
