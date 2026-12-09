---
doc_id: fidx-tight-ribbon128-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - tight-ribbon128-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX reusable build scratch and tighter Ribbon128 versus Tide BFI5 v2

The quieter-host repeat passed both storage gates at **52.567 MB
(1.41762× BFI5)** and the build gate at **22.975 s**, versus **32.076 s**
on the initial host. It won **10/12 cold and 11/12 warm** scenarios.
The **2.651× cold** batch missed its gate; the **4.469× warm** batch
passed. The hosts produced identical sidecars, and both passed
**702/702** exact replay and **9/9** FIDX file checks.

## Match and method

[Feedback 0016](../../../../feedback/0016-scratch-reuse-block-backsub-tight-128.md)
measures `beb19c0d2a757910527ce03e17b1de4dd2822c86` against fresh native
Tide BFI5 v2. The Parquet, workload and oracle hashes match
[0015](../ribbon128-hot-r2-vs-bfi5/report.md): **14,051,789 rows in 49
groups** across three captures, with 36 file-local equality
representatives. Both indexes cover the original `domain`, `url_uri`,
`log_id`, and `device_id` chunks: 2,765,414,661 compressed bytes. FIDX
uses full-value `h(r)`. BFI5 builds all four columns with its native
payload selection; production auto-disable and storage budget are
outside the test.

The public header, reader, stock Parquet replay and generated adapter
sources are unchanged from 0015. Both FIDX binaries link a freshly
built library, and each arm generates fresh sidecars. The native
BFI5 and scan executable and its pinned runtime are unchanged.

Each host runs three paired builds and three paired replay trials per
capture, alternating arm order on CPU 8. The initial run used a
Xeon Platinum 8457C. The repeat used a quieter Xeon Platinum 8336C.
Both used ext4 on different storage devices. The repeat reused the exact executable and runtime
bytes, corpus and oracle, and built all sidecars afresh. A separate
observer took 36 load samples at the start, end and 30-second intervals.
The one-minute load average ranged from **1.25 to 2.91** on 128 logical CPUs.
The hosts differ in CPU, kernel and storage, so their results cannot
isolate the effect of load alone. The 0015 reference is from the
initial host in an earlier session.

Cold means eviction-advised; warm reopens within the same process.
Reported times are medians of three source-summed trials **within
each host**. Each speedup divides that host's fresh BFI5 median by its
matching FIDX median, with paired ratios kept in the JSON. Query time
includes open, lookup, exact recheck and result assembly; oracle checks
run after timing.

## Build and storage

The sequential column writer retains the sort buffer, deduplicated key
buffers and three Ribbon scratch arrays between groups. The builder
zeros or grows scratch for each attempt. After a group with more than
2,048 distinct hashes, the next group can skip the bounded hash table
and use the sort path directly. Back-substitution still solves each row,
but copies the assembled plane words once per 64-row block and clears
only the guard block of the newly allocated output.

The initial capacity factor is 1.020 for up to 65,536 keys and 1.022
above that, plus 128 slots before rounding up to a 64-row block.
The new-run cushion is
`floor(min_nb / 64)` before rounding larger block counts. For an equal
block width, a reusable count must be within
`[min_nb, min_nb + floor(min_nb / 16) + 16]`. These are starting rules;
retries can change the final seed and block count.

The full build wall timer includes materialization, index construction,
publication and cleanup. FIDX's publication includes file and directory
syncs; BFI5 closes without equivalent syncs. Native integrity checks
are outside both timers. The FIDX adapter's `encode_s` times feeding
values to the writer, excluding the group completion at which the new
Ribbon construction runs. The experiment does not measure allocation
calls, page faults or build CPU time separately. The build gate is a
strict 24.8 s cap.

The wire format and exact-page encoding remain those of 0015. The
same audit derives bytes from 64-bit serialized stripes with one guard
stripe and primary fingerprints of eight bits at `blk_bits=4` or
nine bits otherwise. Exact bucket counts are `(1 << blk_bits) - 1`
for nonzero width. The audit compares their row ends with `PAGE_MAP`.
The two storage gates apply to complete files: less than 53,000,000 B
in total and at most 1.43 times the size of fresh BFI5.

| File | 0015 FIDX (B) | 0016 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 17,568,776 | 17,235,336 | 12,007,936 |
| `02` | 18,054,820 | 17,754,908 | 12,520,608 |
| `03` | 17,894,176 | 17,577,184 | 12,552,992 |
| **Total** | **53,517,772** | **52,567,428** | **37,081,536** |

Storage fell by **950,344 B (1.78%)**. At **52.567 MB** and
**1.41762×** fresh BFI5, both storage gates passed. The retained
sidecar hashes and sizes match across the hosts.

| Section | 0015 bytes | 0016 bytes | Change (B) |
| --- | ---: | ---: | ---: |
| `ROWS` | 196 | 196 | 0 |
| `COLUMNS` | 3,556 | 3,556 | 0 |
| `RIBBON1` | 51,665,832 | 50,725,344 | −940,488 |
| `RIBBON2` | 1,728,832 | 1,719,976 | −9,856 |
| `BUCKETS` | 16,040 | 16,040 | 0 |
| `PAGE_MAP` | 102,680 | 102,680 | 0 |
| Header, directory and CRC | 636 | 636 | 0 |

| Column | 0015 attributed bytes | 0016 attributed bytes |
| --- | ---: | ---: |
| `domain` | 116,598 | 109,686 |
| `url_uri` | 20,874,473 | 20,476,393 |
| `log_id` | 22,089,826 | 21,758,234 |
| `device_id` | 10,435,995 | 10,222,235 |

Column bytes include the descriptors, both Ribbon tables, bucket
ends and page-map entries. Shared bytes are `ROWS`, the three
page-map headers and the file headers, directories and CRCs.

On the initial host, median complete FIDX build took **32.076 s**,
missing the **24.8 s** cap in all three trials (29.808, 32.076 and
32.127 s). FIDX took 25.536 s in 0015. The unchanged BFI5 control
also rose from 23.397 to **29.620 s**. These increases (25.6% and
26.6%) show that timing shifted between the two sessions; they do not
isolate the cost or benefit of the builder changes.

On the repeat host, FIDX passed at **22.975 s**, with all three trials
under 24.8 s (23.039, 22.879 and 22.975 s). Fresh BFI5 also built faster
there, in **20.823 s**. The 9.100 s difference between the two FIDX
campaigns applies to the same executable.

| FIDX build timer | 0015, initial host (s) | 0016, initial host (s) | 0016, repeat host (s) |
| --- | ---: | ---: | ---: |
| Complete wall time | 25.536 | 32.076 | 22.975 |
| Decode and materialize values | 15.407 | 19.722 | 14.034 |
| Feed values to the writer | 2.836 | 3.483 | 2.575 |
| Remaining wall time | 7.234 | 8.591 | 6.323 |

The remaining time is the per-trial difference after the two named
stages, and includes group completion, publication and cleanup. Each
row uses its own median, so the component medians need not add to the
total.

## Interleaved cohorts

A cohort is a maximal flagged run of adjacent groups in one file and
column, with the same block width, primary block count and seed.
Coverage counts groups in these runs out of 196 column-group layouts.
The serialized three-stripe window does not establish page residency
or read volume.

| Column | Run lengths on `01` | Run lengths on `02` | Run lengths on `03` | 0016 runs | 0015 covered | 0016 covered |
| --- | --- | --- | --- | ---: | ---: | ---: |
| `domain` | 4, 6, 2 | 2, 11 | 5, 10 | 7 | 44 | 40 |
| `url_uri` | 2, 2, 2, 3 | 2, 2 | 2, 2, 3 | 9 | 23 | 20 |
| `log_id` | 9, 2, 4 | 2, 10, 3 | 3, 2, 2, 2, 3, 3 | 12 | 46 | 45 |
| `device_id` | 2 | 2, 2, 2, 2 | 2, 2 | 7 | 17 | 14 |
| **Total** | **11 runs** | **11 runs** | **13 runs** | **35** | **130** | **119** |

Coverage fell from 66.3% to 60.7%. The longest run is 11 `domain`
groups on `02`. The largest unaligned probe window is 2,880 B for
10 `log_id` groups on `02`. Primary seed 1 was used in 188 of 196
layouts, compared with all 196 in 0015. The other seven `log_id` groups
used seed 2 or 5, and one `device_id` group used seed 2.

## Isolated queries and batch

The suite measures one hit, one frequent hit and one confirmed miss
per column. A win means strictly lower median elapsed time than fresh
BFI5. Each scenario also reports how many of its three paired trials
FIDX won. Logical Parquet bytes include necessary dictionaries and
exclude footer and sidecar reads. `kernel_bytes` is process-accounted
Linux `read_bytes`, which is distinct from device traffic.

The initial host won 12/12 cold and 11/12 warm. The one loss, Q2
(`domain / miss`), took 0.716 ms with FIDX and 0.694 ms with BFI5.
FIDX won one of the three paired trials, and neither arm decoded
Parquet rows for this miss. This loss reproduced on the repeat host:
0.417 versus 0.392 ms, with FIDX losing all three paired trials.

| Query | Case | Initial FIDX cold (ms) | Repeat FIDX cold (ms) | Repeat BFI5 cold (ms) | Cold ratio | Initial FIDX warm (ms) | Repeat FIDX warm (ms) | Repeat BFI5 warm (ms) | Warm ratio | Repeat paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 104.571 | 145.176 | 267.212 | 1.841× | 58.824 | 51.919 | 164.603 | 3.170× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 148.908 | 137.482 | 288.159 | 2.096× | 81.306 | 79.508 | 249.070 | 3.133× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 6.862 | 2.394 | 4.215 | 1.761× | 0.716 | 0.417 | 0.392 | 0.940× | 3/3 / 0/3 |
| Q3 | `url_uri / sample_hit` | 40.903 | 215.399 | 2,178.491 | 10.114× | 14.849 | 11.540 | 829.228 | 71.858× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 1,391.984 | 4,072.345 | 16,295.180 | 4.001× | 1,090.685 | 801.708 | 6,390.814 | 7.971× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 6.349 | 126.862 | 104.055 | 0.820× | 0.670 | 0.480 | 4.811 | 10.030× | 0/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 21.695 | 93.209 | 266.108 | 2.855× | 4.005 | 3.374 | 66.250 | 19.637× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 638.637 | 623.808 | 899.254 | 1.442× | 448.512 | 423.438 | 697.197 | 1.647× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 5.937 | 38.624 | 118.907 | 3.079× | 0.633 | 0.439 | 50.580 | 115.151× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 41.035 | 122.214 | 87.832 | 0.719× | 13.054 | 11.000 | 31.634 | 2.876× | 1/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 635.362 | 566.635 | 749.569 | 1.323× | 461.142 | 367.643 | 549.143 | 1.494× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 6.602 | 3.967 | 18.850 | 4.752× | 0.754 | 0.483 | 3.253 | 6.736× | 3/3 / 3/3 |

The repeat lost cold Q5 and Q9. For Q5, FIDX decoded no Parquet rows
on either host and accounted for the same 225,280 kernel read bytes.
Its lookup timer rose from 1.979 to 83.908 ms. For Q9, the repeat's
FIDX lookup took 76.191 ms versus 27.709 ms for BFI5, even though
FIDX requested fewer Parquet bytes. The slower cold cases did not
arise from extra FIDX candidate rows on the repeat host.

Both hosts passed the device cold miss cap with fp9 at every device
layout: 6.602 ms initially and **3.967 ms** on the repeat. FIDX skipped
the page-map copy and Parquet decode on all four cold miss cases.
The sparse URI hit decoded one 4,096-row page per file in all 18
observations per host: **12,288 rows** pooled per trial. It took
**11.540 ms warm** in the repeat, **71.858×** faster than fresh BFI5.

| Host and cache | FIDX (s) | Fresh BFI5 (s) | Speedup | Gate |
| --- | ---: | ---: | ---: | --- |
| Initial cold | 2.885691 | 10.957160 | 3.797× | Pass: ≥3.65× |
| Repeat cold | 7.484510 | 19.841400 | 2.651× | Miss: ≥3.65× |
| Initial warm | 2.082322 | 9.419560 | 4.524× | Pass: ≥4.45× |
| Repeat warm | 1.794090 | 8.017990 | 4.469× | Pass: ≥4.45× |

The cold batch missed in all three repeat trials (2.651–3.006×).
The warm repeat passed in every trial (4.460–4.472×). FIDX requested
the same 347,202,411 logical Parquet bytes and decoded the same
42,644,627 rows in both hosts' cold batches. Its cold recheck timer
rose from 2.827 to 6.987 s, with lookup also slower. The host-wide
I/O pressure `some avg10` reached 20.95% in the repeat, compared with
a peak of 1.37% for CPU pressure. Those samples are system-wide; they
do not assign wait time to this benchmark or identify a device cause.

## Verification and evidence

Both runs passed **702/702** exact ordered `(row group, row)` and
`result_digest` checks against the original oracle and full scan.
Each passed **9/9** `fidx_verify_file` checks. The pinned SDK build
passed **5/5** CTest checks. The separate layout readbacks reconciled
all sidecar hashes and lengths, exact bucket boundaries and the
interleaved runs. Rebuilding the library and both FIDX executables on
the SDK host yielded identical bytes. The repeat receipt verifies the
same timed binary, BFI5 control and pinned runtime. See the
[evidence archive](evidence.tar.gz),
[repeat results](results.json), [initial host results](results-local.json),
[source provenance](source-provenance.json) and [reproduction guide](reproduce.md).
