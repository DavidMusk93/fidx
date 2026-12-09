---
doc_id: fidx-ribbon128-hot-r2-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - ribbon128-hot-r2-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX 128-bit Ribbon and hot keys in RIBBON2 versus Tide BFI5 v2

0015 preserved **12/12 cold and 12/12 warm** median wins against fresh
BFI5. The device cold miss was **6.046 ms** at fp9, and the URI sample
hit still decoded one page per file. FIDX storage fell **5.64%** to
**53.518 MB (1.44325× BFI5)**, missing both storage caps. Median build
time rose from **24.270 to 25.536 s**, and interleaved coverage increased
from **127/196 to 130/196**. All **702/702** exact replay records and
**9/9** FIDX file checks passed.

## Match and method

[Feedback 0015](../../../../feedback/0015-128bit-ribbon-hot-in-r2.md)
measures `70c67d5e9ab61d3f34ecb8916cfa3056ac1df831` against fresh Tide
BFI5 v2. The Parquet, workload and oracle hashes match the
[0014 comparison](../zero-overhead-refinement-vs-bfi5/report.md):
**14,051,789 rows, 49 row groups**, and 36 file-local representatives.
Both indexes cover `domain`, `url_uri`, `log_id`, and `device_id`; FIDX
hashes full values with `h(r)`. The selected columns occupy 2,765,414,661
compressed bytes. The native BFI5 writer builds all four columns with
its usual payload selection, outside production auto-disable and the
file size budget.

Three paired builds and three paired replay trials per file alternate
arm order and run serially on CPU 8 of a shared Xeon Platinum 8457C host.
Cold means eviction-advised; warm reopens within the same process.
Times are medians of three source-summed trials. Total latency includes
open, lookup, refinement and result assembly; exact oracle checks run
outside the timer. Each ratio divides the same campaign's BFI5 median
by the FIDX median, and the JSON retains individual paired trials.

The generated adapter source is byte identical to 0014, including the
4,096-row decoder and direct equality refinement. The stock
`bench/parquet_replay.cc` and the `fidx_emit_ranges` signature are also
unchanged. Both FIDX executables link the new library, and every sidecar
was rebuilt. The pinned BFI5 and full-scan executable is unchanged,
including its refinement code. The data compares the two end-to-end
replays, with 0014 as a prior run on the same host and inputs.

## Format, cohorts, and storage

Smash-32 uses 128-bit Ribbon rows over adjacent 64-bit stripes.
Each serialized stripe still holds eight bytes per plane, and each
filter has one guard stripe. A probe combines parity across the two
64-bit halves. The primary fingerprint uses eight bits at `blk_bits=4`
and nine bits otherwise, so device layouts with `blk_bits=3` have 12
primary planes instead of 13. A nonzero block width encodes
`B = (1 << blk_bits) - 1` bucket positions and a single escape tag.
The canonical mask now has 63 positions.

A single-bucket key names its bucket in `RIBBON1`. Multi-bucket and
hot keys use the escape tag to consult `RIBBON2`. The secondary payload
has `B` mask bits and a one-bit fingerprint. Hot keys store all `B`
mask bits and still cause a full-group recheck when the probe succeeds.
An escape tag alone no longer requests that recheck. These changes
do not eliminate false-positive candidates, and membership-only
groups still use their primary fingerprint to select the whole group.

The audit reconciles both filter sections, checks the new exact bucket
counts and row ends against `PAGE_MAP`, and accounts for all 196
column-group layouts. A cohort is a maximal flagged run of adjacent
groups with equal block width, primary block count and seed in one
file and column. The starting cushion is `floor(min_nb / 40)`;
the previous count can be reused up to `min_nb + floor(min_nb / 10) + 32`.
The new prefetch window is three stripes before alignment. Run lengths
describe serialized geometry and do not measure kernel faults or disk
I/O.

| Column | Run lengths on `01` | Run lengths on `02` | Run lengths on `03` | 0015 runs | 0014 groups covered | 0015 groups covered |
| --- | --- | --- | --- | ---: | ---: | ---: |
| `domain` | 4, 6, 2 | 17 | 5, 10 | 6 | 40 | 44 |
| `url_uri` | 2, 2, 3, 3 | 2, 2 | 2, 2, 3, 2 | 10 | 21 | 23 |
| `log_id` | 15 | 2, 10, 3 | 9, 7 | 6 | 43 | 46 |
| `device_id` | 2, 2 | 2, 2, 2, 2 | 2, 3 | 8 | 23 | 17 |
| **Total** | **10 runs** | **10 runs** | **10 runs** | **30** | **127** | **130** |

Coverage reached **66.3%**. Device coverage lost six layouts; the other
columns gained nine. The longest run contains 17 domain groups on
`02`, with a 3,672 B three-stripe window before alignment. The largest
window is 4,320 B for 15 `log_id` groups on `01`; that window alone is
larger than one 4 KiB page.

The storage gates apply to complete sidecars: strictly less than
53,000,000 bytes and at most 1.43 times the size of fresh BFI5. Build
measurements use wall time, including Parquet value materialization.
FIDX also syncs its file and directory during publication; the native
BFI5 writer closes without equivalent syncs. Neither timer includes
the post-build integrity checks.

| Source | 0014 FIDX (B) | 0015 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 18,618,260 | 17,568,776 | 12,007,936 |
| `02` | 19,119,916 | 18,054,820 | 12,520,608 |
| `03` | 18,979,988 | 17,894,176 | 12,552,992 |
| **Total** | **56,718,164** | **53,517,772** | **37,081,536** |

The new sidecars are **5.64% smaller** than 0014 (3,200,392 B saved).
At **53.518 MB** and **1.44325×** BFI5, they miss both storage targets.
The total exceeds 53.0 MB by 517,772 B.

| Section | 0014 bytes | 0015 bytes | Change (B) |
| --- | ---: | ---: | ---: |
| `ROWS` | 196 | 196 | 0 |
| `COLUMNS` | 3,556 | 3,556 | 0 |
| `RIBBON1` | 54,868,904 | 51,665,832 | −3,203,072 |
| `RIBBON2` | 1,726,720 | 1,728,832 | +2,112 |
| `BUCKETS` | 15,472 | 16,040 | +568 |
| `PAGE_MAP` | 102,680 | 102,680 | 0 |
| Header, directory and CRC | 636 | 636 | 0 |

`RIBBON1` accounts for all gross savings. The extra bucket endpoints
and the new secondary layout add back 2,680 B. Median complete build
took **25.536 s** for FIDX versus **23.397 s** for fresh BFI5; 0014
FIDX took **24.270 s**. The 1.266 s increase is elapsed time, not a
measurement of extra CPU time.

| Column | `blk_bits` (groups) | 0014 attributed bytes | 0015 attributed bytes |
| --- | --- | ---: | ---: |
| `domain` | 0 (49) | 112,278 | 116,598 |
| `url_uri` | 0 (1), 4 (1), 6 (47) | 21,768,249 | 20,874,473 |
| `log_id` | 0 (2), 4 (47) | 23,082,550 | 22,089,826 |
| `device_id` | 0 (2), 3 (47) | 11,754,207 | 10,435,995 |

Attribution includes column descriptors, both filter tables, bucket
ends and page-map entries. Shared bytes are `ROWS`, the three 16 B
page-map headers and file headers, directories and CRCs. The audit
reconciled the 142 exact bucket tables against mapped Parquet pages:
each gained one stored boundary, for 568 B total.

## Scenario sweep and batch

The 12 isolated scenarios use a hit, frequent hit and confirmed miss
for each column. A win is a strictly lower median than fresh BFI5.
Logical Parquet bytes include requested compressed data and required
dictionaries but exclude footer and sidecar reads. `kernel_bytes`
is Linux process-accounted `read_bytes`, which is not a device trace.

| Query | Case | 0014 cold (ms) | 0015 cold (ms) | BFI5 cold (ms) | Cold ratio | 0014 warm (ms) | 0015 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 93.683 | 92.730 | 213.344 | 2.301× | 52.467 | 49.116 | 157.252 | 3.202× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 136.625 | 141.164 | 305.514 | 2.164× | 75.480 | 88.433 | 252.094 | 2.851× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 6.014 | 5.814 | 9.879 | 1.699× | 0.558 | 0.535 | 0.544 | 1.017× | 3/3 / 2/3 |
| Q3 | `url_uri / sample_hit` | 40.304 | 37.400 | 981.371 | 26.240× | 12.504 | 12.277 | 865.742 | 70.518× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 1,329.687 | 1,269.445 | 7,509.880 | 5.916× | 910.686 | 852.778 | 6,842.876 | 8.024× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 6.967 | 6.336 | 24.589 | 3.880× | 0.498 | 0.602 | 5.649 | 9.383× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 20.499 | 22.661 | 109.155 | 4.817× | 3.689 | 4.003 | 68.158 | 17.027× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 518.463 | 536.569 | 814.086 | 1.517× | 405.712 | 402.268 | 663.882 | 1.650× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 5.966 | 5.749 | 85.060 | 14.796× | 0.578 | 0.540 | 54.886 | 101.704× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 37.475 | 37.188 | 62.078 | 1.669× | 9.982 | 9.523 | 31.961 | 3.356× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 538.844 | 545.871 | 727.506 | 1.333× | 392.887 | 389.147 | 576.136 | 1.481× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 6.175 | 6.046 | 19.675 | 3.254× | 0.554 | 0.538 | 4.049 | 7.532× | 3/3 / 3/3 |

The sweep passed by median. Warm Q2 was the only scenario with a
paired trial loss; its median lead was about 9 µs. All 49 device
layouts used fp9, and the device cold miss passed the strict 10 ms
cap. All 36 FIDX cold-miss observations skipped the page-map copy and
requested zero logical Parquet bytes. The cold device miss accounted
for 229,376 kernel read bytes versus 221,184 B in 0014.

All 18 sparse URI observations (three files, three trials, two cache
modes) decoded one 4,096-row page per file. Each trial read **12,288
rows and 2,996,364 logical Parquet bytes** across the three files.
Warm latency was **12.277 ms**, or **70.518×** fresh BFI5.

| Cache | 0014 FIDX (s) | 0015 FIDX (s) | Fresh BFI5 (s) | 0014 ratio | 0015 ratio | 0015 target |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | 2.592004 | 2.618920 | 9.541080 | 3.694× | **3.643×** | Pass: ≥3.6× |
| Warm | 1.874323 | 1.873562 | 8.345070 | 4.498× | **4.454×** | Pass: ≥4.4× |

The cold batch took 26.9 ms longer than 0014; the warm time changed
by less than 1 ms. Individual paired ratios ranged from 3.612× to
3.832× cold and 4.363× to 4.685× warm. Median logical Parquet bytes
fell by 10,855,470 B to 347,202,411 B in both modes. The isolated
frequent URI hit accounted for the same byte reduction and decoded
53,248 fewer rows. This run changed sizing, fingerprints and bucket
coding together, so it does not isolate which change saved those reads.

## Verification and compatibility

The pinned SDK build passed **5/5** CTest checks. All **702/702**
records matched the original oracle's ordered `(row group, row)`
positions and the matched full scan's `result_digest`. All **9/9**
fresh FIDX files passed `fidx_verify_file`. The audit independently
reconciled all 18 sidecar hashes and lengths, including nine freshly
generated BFI5 files that match 0014 byte for byte. The library, stock
replay and timed adapter all matched an independent rebuild. The local
Explorer parser also passed against its bundled demo, outside the
timed corpus run. The
[evidence archive](evidence.tar.gz) includes raw journals and build
receipts; [results JSON](results.json),
[source provenance](source-provenance.json) and the
[reproduction guide](reproduce.md) describe the checks.

Rebuild before using the new reader. The layout and mask constants
changed even though the C signatures and on-disk `FIDX_VERSION = 1`
remain. A CRC pass alone does not establish cross-version readability.
Callers using `FIDX_BLOCKS` or `FIDX_ALL_BLOCKS` should compile against
the matching header. The run checks fresh artifacts and the specified
equality workload.
