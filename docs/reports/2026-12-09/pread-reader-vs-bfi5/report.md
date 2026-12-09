---
doc_id: fidx-pread-reader-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - pread-reader-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX pread reader versus Tide BFI5 v2

0019 passed **702/702** ordered-row and digest checks, **9/9**
`fidx_verify_file` checks and **5/5** CTests. FIDX used seed 1 in
**193/196** groups, built in **22.731 s**,
and used **52.498 MB (1.41575× BFI5)**.
It won **11/12 cold** and **12/12 warm** scenarios. The batch
speedups were **2.776× cold** and **4.508× warm**.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Ordered rows and digest | 702/702 | 702/702 | Pass |
| File checks / CTest | 9/9 and 5/5 | 9/9 and 5/5 | Pass |
| RIBBON1 layout | Contiguous `domain`, 256 stripes for larger columns | 49 contiguous, 147 striped groups | Pass |
| Seed 1 | At least 192/196 | 193/196 (0018: 188/196) | Pass |
| Total storage | At most 52.6 MB | 52,498,036 B | Pass |
| Storage ratio | At most 1.42× BFI5 | 1.41575× | Pass |
| Complete FIDX build | Below 23.0 s | 22.731250 s | Pass |
| Cold query sweep | 12/12 | 11/12 | Miss |
| Warm query sweep | 12/12 | 12/12 | Pass |
| Sidecar reader | No mapping or advice | See syscall audit | Pass |
| Q5 cold major faults | Zero in every FIDX trial | 0, 0, 0 (0018: 7, 6, 6) | Pass |
| Q9 cold major faults | Zero in every FIDX trial | 0, 0, 0 (0018: 12, 12, 12) | Pass |
| Warm Q2 index phases | Improve over 0018 | 34.267 µs (0018: 88.525 µs) | Pass |

## Match and method

[Feedback 0019](../../../../feedback/0019-zero-mmap-pread-reader-and-seed1-tuning.md)
measures `f330172b6127c1654a4ef4313b30ef936dc61204` against fresh native Tide BFI5
v2 on the same physical Intel Xeon Platinum 8336C host as
[0018](../seed1-small-columns-vs-bfi5/report.md). The one-minute load
average ranged from 1.47 to 2.87 across 36 samples on
128 logical CPUs. The files contain 14,051,789 rows in 49 row groups,
with 36 file-local equality representatives over `domain`, `url_uri`,
`log_id` and `device_id`.

The C API, stock Parquet adapter, writer layout code and Explorer
match 0018 byte for byte. The timed adapter links freshly built
`libfidx`; all nine BFI5 sidecars
were regenerated with the same native v2 control. Their hashes and
payload structures match 0018. Each arm builds all four columns over
2,765,414,661 compressed Parquet bytes. BFI5 runs
outside production auto-disable and the file budget. FIDX uses `h(r)`
throughout. The executable and loader hashes bind the run to the
archived source and runtime receipts.

Three paired builds and replays per source alternate arm order on CPU
8. Both cold and warm replay verify ordered rows against the same
oracle; a full scan runs alongside the two index arms. Cold means
eviction-advised, and warm reopens in the same process. Each reported
time is the median of three source-summed trials. Each win requires
strictly lower elapsed time than the fresh BFI5 median.

## Layout, storage and build

The audit derives `col_r1_size` from the descriptors, including each
nonempty group's guard block. At **262,144 bytes or less**, RIBBON1
stores whole groups in order. Above that it stores **256 proportional
stripes**. For stripe `k`, a group with `N` blocks including the guard
contributes `[floor(kN/256), floor((k+1)N/256))`. The audit checks the
layout's extents, zeroed Ribbon guards, exact bucket ends against
`PAGE_MAP`, section sizes and file hashes. No descriptor uses the
retired run flag. The version field remains 1, so use newly generated
sidecars for the benchmark. In a separate untimed compatibility check,
the 0019 reader matched all six cold and warm results for Q2, Q5 and
Q9 on source 01's 0018 sidecar, verified against its published hash.

| Column | RIBBON1 mode | RIBBON1 bytes by file (01 / 02 / 03) | Seed 1 groups (0018 → 0019) |
| --- | --- | ---: | ---: |
| `domain` | contiguous | 28,800 / 33,696 / 35,208 | 49 → 49 |
| `url_uri` | striped | 6,311,520 / 6,508,440 / 6,099,192 | 48 → 49 |
| `log_id` | striped | 6,927,360 / 7,274,784 / 7,452,696 | 43 → 47 |
| `device_id` | striped | 3,278,304 / 3,319,344 / 3,362,544 | 48 → 48 |

| File | 0018 FIDX (B) | 0019 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 17,078,416 | 17,153,656 | 12,007,936 |
| `02` | 17,690,540 | 17,767,844 | 12,520,608 |
| `03` | 17,507,776 | 17,576,536 | 12,552,992 |
| **Total** | **52,276,732** | **52,498,036** | **37,081,536** |

Complete FIDX build moved from 22.914 s to 22.731 s
(trials: 22.759, 22.646, 22.731 s; 3/3 below the cap).
Fresh BFI5 took 20.757 s.
The FIDX timer includes file and directory syncs; BFI5 closes without
equivalent syncs. File verification runs outside the timer.

## Query and batch results

| Query | Case | 0018 cold (ms) | 0019 cold (ms) | BFI5 cold (ms) | Cold ratio | 0018 warm (ms) | 0019 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 183.927 | 157.590 | 254.980 | 1.618× | 51.985 | 49.777 | 164.197 | 3.299× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 126.867 | 120.740 | 298.560 | 2.473× | 79.515 | 76.124 | 249.645 | 3.279× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 3.594 | 2.343 | 4.259 | 1.818× | 0.435 | 0.383 | 0.397 | 1.035× | 3/3 / 3/3 |
| Q3 | `url_uri / sample_hit` | 142.911 | 130.077 | 2,171.335 | 16.693× | 11.507 | 11.495 | 829.115 | 72.130× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,077.590 | 4,110.013 | 16,271.440 | 3.959× | 798.482 | 797.537 | 6,378.626 | 7.998× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 72.354 | 69.837 | 73.412 | 1.051× | 0.464 | 0.434 | 4.799 | 11.055× | 2/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 90.938 | 83.952 | 215.530 | 2.567× | 3.407 | 3.392 | 65.908 | 19.432× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 635.524 | 604.107 | 920.394 | 1.524× | 425.037 | 415.847 | 697.386 | 1.677× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 50.770 | 53.001 | 158.357 | 2.988× | 0.468 | 0.441 | 50.760 | 115.158× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 92.156 | 71.223 | 132.315 | 1.858× | 9.103 | 9.037 | 31.630 | 3.500× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 554.081 | 538.344 | 734.025 | 1.363× | 368.144 | 361.980 | 550.557 | 1.521× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 15.796 | 19.491 | 18.770 | 0.963× | 0.447 | 0.419 | 3.257 | 7.771× | 2/3 / 3/3 |

Cold cases recovered from 0018: Q5. Losses or ties: Q11.
Warm cases recovered from 0018: Q2. Losses or ties: none.

Cold Q5 won two of three pairs, and cold Q9 won all three. Warm Q2
won all three pairs, with FIDX's median dropping from 435.417 to
383.374 µs. Neither arm recorded storage reads for warm Q2.

Cold Q11, the device ID miss, was the only sweep loss. FIDX was
0.721 ms behind by median even though it won two of the three
paired trials. The FIDX median lookup took 17.541 ms versus
16.779 ms for BFI5. Neither arm decoded rows, and FIDX's process
`read_bytes` was 282,624 B versus 7,528,448 B for BFI5. The
smaller read volume did not make this miss faster in the pooled median.

| Cache | 0018 FIDX (s) | 0019 FIDX (s) | Fresh BFI5 (s) | 0018 speedup | 0019 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 6.913090 | 6.953720 | 19.305000 | 2.850× | 2.776× |
| Warm | 1.788873 | 1.773178 | 7.993900 | 4.472× | 4.508× |

## Diagnostic replays

Diagnostic timing is separate from the acceptance matrix. The
instrumented replays verify the same ordered rows and digests.
Faults are process `getrusage` deltas. `read_bytes` is the Linux
process counter delta, which can be nonzero even when `pread` incurs
no major page faults. The linker wrapper counts reader RANDOM and
WILLNEED advice calls and their return codes.

| Cold case | Arm | Major faults | Minor faults | Lookup (ms) | `read_bytes` | Elapsed (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Cold Q5 | FIDX | 0 | 86 | 0.773 | 385,024 | 2.796 |
| Cold Q5 | BFI | 0 | 1,162 | 58.205 | 14,475,264 | 77.951 |
| Cold Q9 | FIDX | 0 | 3,601 | 0.602 | 2,113,536 | 48.807 |
| Cold Q9 | BFI | 0 | 3,750 | 16.747 | 11,403,264 | 88.135 |

Warm Q2 open measures `fidx_open()` plus `fidx_column()` or BFI5
`ReadForPruning()`. Close measures destruction of those index objects.
The three phases exclude Parquet file open and close. The total is
the median of the per-trial phase sums, so it can differ from the
sum of phase medians.

| Warm Q2 | Index open (µs) | Lookup (µs) | Index close (µs) | Index total (µs) |
| --- | ---: | ---: | ---: | ---: |
| 0018 FIDX | 31.985 | 13.446 | 43.094 | 88.525 |
| 0019 FIDX | 28.450 | 3.050 | 2.806 | 34.267 |
| Fresh BFI5 | 39.300 | 8.105 | 0.870 | 48.117 |

FIDX won 3/3 warm Q2 acceptance pairs. Diagnostic close moved
from 43.094 to 2.806 µs.
Warm window `perf stat` recorded 1,265,623 cycles and
2,358,661 instructions for FIDX, versus
1,288,292 and 2,392,942 for BFI5. Those counters
include diagnostic boundary overhead.

## Sidecar syscall audit

The symbol audit isolates the compiled lookup object. Its `pread`
dependency and absence of mapping or advice dependencies are
recorded in the JSON. A separate `strace` pass uses the unchanged
timed binary and restricts tracing to the sidecar file. It excludes
the adapter's earlier `POSIX_FADV_DONTNEED` eviction step, as well as
loader, allocator and Parquet operations outside the sidecar.

| Reader check | Result |
| --- | --- |
| No sidecar mapping or advice in traced lookup | Pass |
| Sidecar data reads use `pread` | Pass |
| No `posix_madvise` calls in the instrumented windows | Pass |
| Initial metadata read is 8 KiB | Pass |
| Q2 reads only metadata and the contiguous RIBBON1 column | Pass |
| Q5 and Q9 each load a single complete stripe window per file | Pass |

| Traced cold case | Total sidecar `pread` calls (01 / 02 / 03) | Stripe window bytes (01 / 02 / 03) |
| --- | ---: | ---: |
| Cold Q2 | 2 / 2 / 2 | — |
| Cold Q5 | 2 / 2 / 2 | 25,080 / 203,256 / 47,544 |
| Cold Q9 | 4 / 4 / 5 | 13,152 / 116,568 / 26,328 |

The stripe window takes one read, but its size varies by file.
Source 02 needed about 199 KiB for Q5 and 114 KiB for Q9, above the
brief's estimate of 25–50 KiB. Other reads can cover metadata,
groups outside that window, buckets, RIBBON2 or the page map. The
published trace lists offsets and lengths only.

The separate FIDX build `perf stat` and sampling passes each rebuilt
all three sidecars and matched their hashes. Build counters and the
top symbols are in the JSON. They do not enter the build gate.

[Results](results.json) include the paired trial values and diagnostic
records. [Source provenance](source-provenance.json) binds them to the
executable hashes. The [evidence archive](evidence.tar.gz) contains the
journal and scripts to [rederive the results](reproduce.md).
