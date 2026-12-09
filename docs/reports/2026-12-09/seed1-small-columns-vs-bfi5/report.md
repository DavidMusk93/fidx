---
doc_id: fidx-seed1-small-columns-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - seed1-small-columns-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX seed convergence and small column layout versus Tide BFI5 v2

0018 passed **702/702** ordered-row and digest checks, **9/9**
`fidx_verify_file` checks and **5/5** CTests. FIDX used seed 1 in
**188/196** groups, built in **22.914 s**,
and used **52.277 MB (1.40978× BFI5)**.
It won **11/12 cold** and **11/12 warm** scenarios. The batch
speedups were **2.850× cold** and **4.472× warm**.

| Gate | Target | Measured | Result |
| --- | --- | --- | --- |
| Ordered rows and digest | 702/702 | 702/702 | Pass |
| File checks / CTest | 9/9 and 5/5 | 9/9 and 5/5 | Pass |
| RIBBON1 layout | Contiguous `domain`, 256 stripes for larger columns | 49 contiguous, 147 striped groups | Pass |
| Seed 1 | At least 190/196 | 188/196 (0017: 152/196) | Miss |
| Total storage | At most 52.6 MB | 52,276,732 B | Pass |
| Storage ratio | At most 1.42× BFI5 | 1.40978× | Pass |
| Complete FIDX build | Below 23.0 s | 22.914370 s | Pass |
| Cold query sweep | 12/12 | 11/12 | Miss |
| Warm query sweep | 12/12 | 11/12 | Miss |
| Q5 cold WILLNEED | At most 5 per trial | 4, 4, 4 (0017: 15, 15, 15) | Pass |
| Q9 cold WILLNEED | At most 5 per trial | 4, 4, 4 (0017: 13, 13, 13) | Pass |
| Warm Q2 index phases | Improve over 0017 | 88.525 µs (0017: 79.058 µs) | Miss |

## Match and method

[Feedback 0018](../../../../feedback/0018-seed1-convergence-and-small-col-fastpath.md)
measures `e444e6824d366749b9ee888c7ae222282ae2d5c1` against fresh native Tide BFI5
v2 on the same physical Xeon Platinum 8336C host as
[0017](../proportional-stripes-vs-bfi5/report.md). The one-minute load
average ranged from 2.00 to 4.68 across 36 samples on 128 logical CPUs.
The files contain 14,051,789 rows in 49 row groups, with 36 file-local
equality representatives over
`domain`, `url_uri`, `log_id` and `device_id`.

The C API and stock Parquet adapter match 0017 byte for byte. The
timed adapter links freshly built `libfidx`; all nine BFI5 sidecars
were regenerated with the same native v2 control. Their hashes and
payload structures match 0017. Each arm builds all four columns over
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
sidecars with the matching reader.

| Column | RIBBON1 mode | RIBBON1 bytes by file (01 / 02 / 03) | Seed 1 groups (0017 → 0018) |
| --- | --- | ---: | ---: |
| `domain` | contiguous | 28,800 / 33,696 / 35,208 | 49 → 49 |
| `url_uri` | striped | 6,282,360 / 6,478,080 / 6,079,392 | 37 → 48 |
| `log_id` | striped | 6,887,616 / 7,234,272 / 7,410,264 | 27 → 43 |
| `device_id` | striped | 3,271,968 / 3,312,912 / 3,356,016 | 39 → 48 |

Eight groups used seed 2: six in `log_id` and one each in `url_uri`
and `device_id`. The two columns measured for cold prefetch thus each
needed one extra call across the three files.

| File | 0017 FIDX (B) | 0018 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 16,894,256 | 17,078,416 | 12,007,936 |
| `02` | 17,508,580 | 17,690,540 | 12,520,608 |
| `03` | 17,315,584 | 17,507,776 | 12,552,992 |
| **Total** | **51,718,420** | **52,276,732** | **37,081,536** |

Complete FIDX build moved from 24.640 s to 22.914 s
(trials: 22.914, 23.066, 22.892 s; 2/3 below the cap).
Fresh BFI5 took 20.788 s.
The FIDX timer includes file and directory syncs; BFI5 closes without
equivalent syncs. File verification runs outside the timer.

## Query and batch results

| Query | Case | 0017 cold (ms) | 0018 cold (ms) | BFI5 cold (ms) | Cold ratio | 0017 warm (ms) | 0018 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 174.219 | 183.927 | 251.436 | 1.367× | 51.987 | 51.985 | 163.945 | 3.154× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 125.958 | 126.867 | 311.128 | 2.452× | 79.295 | 79.515 | 248.700 | 3.128× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.320 | 3.594 | 4.224 | 1.175× | 0.423 | 0.435 | 0.392 | 0.900× | 3/3 / 0/3 |
| Q3 | `url_uri / sample_hit` | 157.377 | 142.911 | 2,172.682 | 15.203× | 11.492 | 11.507 | 829.246 | 72.066× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,070.335 | 4,077.590 | 16,405.680 | 4.023× | 796.669 | 798.482 | 6,395.053 | 8.009× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 79.577 | 72.354 | 59.120 | 0.817× | 0.476 | 0.464 | 4.813 | 10.381× | 1/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 104.318 | 90.938 | 268.419 | 2.952× | 3.414 | 3.407 | 65.993 | 19.371× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 638.297 | 635.524 | 939.814 | 1.479× | 424.640 | 425.037 | 696.962 | 1.640× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 85.860 | 50.770 | 154.413 | 3.041× | 0.492 | 0.468 | 50.892 | 108.683× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 79.734 | 92.156 | 122.423 | 1.328× | 9.057 | 9.103 | 31.704 | 3.483× | 3/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 552.357 | 554.081 | 726.202 | 1.311× | 368.227 | 368.144 | 549.263 | 1.492× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 32.272 | 15.796 | 19.275 | 1.220× | 0.448 | 0.447 | 3.282 | 7.341× | 2/3 / 3/3 |

Cold cases recovered from 0017: Q9, Q11. Losses or ties: Q5.
Warm cases recovered from 0017: none. Losses or ties: Q2.

FIDX's cold Q5 took less time than in 0017, but fresh BFI5 sped up more.
FIDX won one of three paired trials; the BFI5 trials ranged from
51.026 to 125.479 ms. FIDX looked up the miss faster and read fewer
bytes than BFI5, yet lost on total time. Cold Q9 won all three pairs
against a slower control than in 0017. Cold Q11 roughly halved FIDX
elapsed time and won two of three pairs. Warm Q2 remained behind
BFI5 in every pair despite spending less time on lookup than in 0017.
Neither arm recorded storage reads for warm Q2.

| Cache | 0017 FIDX (s) | 0018 FIDX (s) | Fresh BFI5 (s) | 0017 speedup | 0018 speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 7.179850 | 6.913090 | 19.704360 | 2.717× | 2.850× |
| Warm | 1.790810 | 1.788873 | 7.999520 | 4.467× | 4.472× |

## Diagnostic replays

Diagnostic timing is separate from the acceptance matrix. The
instrumented replays verify the same ordered rows and digests.
Faults are `getrusage` deltas; `read_bytes` is the Linux process
counter delta. The FIDX linker wrapper counts advice calls and their
return codes. An advice call is not a measured disk seek.

| Cold case | Arm | Major faults | Minor faults | Lookup (ms) | `read_bytes` | WILLNEED calls | Advised bytes |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold Q5 | FIDX | 6 | 87 | 0.845 | 761,856 | 4 | 319,488 |
| Cold Q5 | BFI | 0 | 1,158 | 74.486 | 14,475,264 | — | — |
| Cold Q9 | FIDX | 12 | 3,598 | 0.587 | 2,666,496 | 4 | 184,320 |
| Cold Q9 | BFI | 0 | 3,748 | 16.770 | 11,403,264 | — | — |

Cold Q5 did not reproduce its timed loss in the diagnostic pass:
FIDX took 3.535 ms and BFI5 took 87.980 ms. The advice count is
stable across these diagnostic trials, but their timings do not
isolate the cause of the acceptance loss.

Warm Q2 open measures `fidx_open()` plus `fidx_column()` or BFI5
`ReadForPruning()`. Close measures destruction of those index objects.
The three phases exclude Parquet file open and close. The total is
the median of the per-trial phase sums, so it can differ from the
sum of phase medians.

| Warm Q2 | Index open (µs) | Lookup (µs) | Index close (µs) | Index total (µs) |
| --- | ---: | ---: | ---: | ---: |
| 0017 FIDX | 27.848 | 23.775 | 26.717 | 79.058 |
| 0018 FIDX | 31.985 | 13.446 | 43.094 | 88.525 |
| Fresh BFI5 | 40.451 | 8.017 | 0.796 | 49.252 |

Warm Q2 won 0/3 acceptance pairs. In the diagnostic window FIDX
issued zero RANDOM and WILLNEED calls in all three pooled trials.
Lookup fell by 10.329 µs from 0017, while index close rose by
16.377 µs. The longer close and open erased the lookup gain.
Warm window `perf stat` recorded 1,447,013 cycles and
2,648,683 instructions for FIDX, versus
1,274,013 and 2,383,873 for BFI5. Those
counters include the diagnostic boundary overhead.

The separate FIDX build `perf stat` and sampling passes each rebuilt
all three sidecars and matched their hashes. `fx_ribbon_build16`
accounted for 12.46% of the user-space cycle samples, down from
18.48% in 0017.
Build counters and the top symbols are in the JSON; the profiled
trials do not enter the build gate.

[Results](results.json) include the paired trial values and diagnostic
records. [Source provenance](source-provenance.json) binds them to the
executable hashes. The [evidence archive](evidence.tar.gz) contains the
journal and scripts to [rederive the results](reproduce.md).
