# FIDX real-data benchmark — 2026-12-08

Pulled `main` from `890ceec` to `bb9eb495d26b`. The checkout is clean. Native CTest **4/4**, Fil-C CTest **4/4**, explorer demo parity, and all **36 real-data replay records** passed. All 96 queries returned the same 369 exact `(query, row-group, local-row)` matches as the existing full-scan oracle, on every trial and cache mode.

Across the three files, median paired speedup is **1.93× cold** and **2.24× warm** against a freshly measured full-scan control. Compressed Parquet column reads decrease by **53.6%**, from **2.882 GB** to **1.336 GB**. Three fresh sidecars total **151.65 MB**, built in **19.04 s** including Parquet reads, decoding, and page-map construction.

The corpus has **14,132,412 rows / 49 row groups**. These are sparse local copies of three sealed real Parquet files, with the four benchmark columns materialized. Their logical size is 25.656 GB; allocated data is 2.883 GB. The full-scan control reads all values of the four columns, totaling 2.882 GB of compressed column chunks. Sizes use decimal MB/GB.

Columns and unchanged transforms: `domain=h(r)`, `url_uri=h(sub(r,0,19))`, `url_path=h(sub(r,0,19))`, `client_real_ip=h(sub(r,-8,8))`; seed `1729`. Query categories: and_eq=54, positive=78, single_eq=42, zero_hit=18. Private query keys are excluded from this report and evidence bundle.

Each timing below is one batched workload for a file. The scan and indexed arms share dispatch and reads across queries. Values are medians of three trials; speedups are medians of paired ratios.

| File | Rows / RGs | Queries / matches | Cold scan → FIDX | Cold speedup | Warm scan → FIDX | Warm speedup | Parquet reads saved |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 | 4,500,000 / 15 | 33 / 135 | 6.074 → 3.653 s | 1.66× | 5.206 → 2.920 s | 1.78× | 41.7% |
| 02 | 4,521,122 / 16 | 32 / 123 | 6.069 → 3.021 s | 2.01× | 5.417 → 2.347 s | 2.29× | 54.9% |
| 03 | 5,111,290 / 18 | 31 / 111 | 5.907 → 2.492 s | 2.32× | 5.180 → 1.711 s | 3.03× | 64.6% |
| All three | 14,132,412 / 49 | 96 / 369 | 17.936 → 9.105 s | 1.93× | 15.803 → 6.900 s | 2.24× | 53.6% |

| File | Build | Sidecar | Full scan / indexed column bytes | Fallback query-group probes | Indexed candidates | Read ranges scan → indexed |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 | 6.030 s | 48.44 MB | 968.53 / 564.77 MB | 42 / 495 (8.5%) | 68,395 | 60 → 216 |
| 02 | 6.279 s | 48.53 MB | 965.00 / 435.45 MB | 0 / 512 (0.0%) | 4,238 | 64 → 294 |
| 03 | 6.732 s | 54.68 MB | 948.68 / 336.18 MB | 4 / 558 (0.7%) | 19,964 | 72 → 280 |

The indexed path still rechecks the original predicate against Parquet values. It decodes whole data pages containing candidates and scans a group when lookup/AND returns `FIDX_UNAVAILABLE`. Current storage omits postings above 3% of group rows, and AND pushdown returns unavailable above 0.1% final selection. Across this workload, 46 / 1565 query-group probes (2.9%) fall back. Reduced column bytes come with more read ranges; the page rechecks and fallbacks explain why this workload's speedup is modest. The counters do not distinguish individual fallback reasons or count groups skipped by an empty result.

Pure-C warm `fidx_probe_groups` measurements use the repository microbenchmark: 100,000 calls per hit/miss arm, three trials per column, after 1,000 warmup pairs. Times cover all groups in one file. Hits report candidate counts; the replay above establishes exact row correctness.

| File | Column | Groups | Median miss | Miss per group | Median hit |
| --- | --- | ---: | ---: | ---: | ---: |
| 01 | `domain` | 15 | 0.127 µs | 8.4 ns | 0.190 µs |
| 01 | `url_uri` | 15 | 0.123 µs | 8.2 ns | 0.169 µs |
| 01 | `url_path` | 15 | 0.123 µs | 8.2 ns | 0.254 µs |
| 01 | `client_real_ip` | 15 | 0.130 µs | 8.7 ns | 0.141 µs |
| 02 | `domain` | 16 | 0.202 µs | 12.7 ns | 0.180 µs |
| 02 | `url_uri` | 16 | 0.207 µs | 13.0 ns | 0.243 µs |
| 02 | `url_path` | 16 | 0.128 µs | 8.0 ns | 0.226 µs |
| 02 | `client_real_ip` | 16 | 0.145 µs | 9.0 ns | 0.206 µs |
| 03 | `domain` | 18 | 0.153 µs | 8.5 ns | 0.141 µs |
| 03 | `url_uri` | 18 | 0.150 µs | 8.3 ns | 0.145 µs |
| 03 | `url_path` | 18 | 0.197 µs | 10.9 ns | 0.240 µs |
| 03 | `client_real_ip` | 18 | 0.155 µs | 8.6 ns | 0.315 µs |

All timed processes ran sequentially on CPU 8, on a 64-vCPU KVM host with Intel Xeon Platinum 8457C, GCC 8.3.0, CMake Release (`-O3 -DNDEBUG`), and Arrow/Parquet C++ 20. Cold passes advise `POSIX_FADV_DONTNEED` per file and show positive `/proc/self/io` reads; all warm passes show zero kernel reads. Host activity and underlying storage caches remain uncontrolled. This is a fresh full-scan comparison on this host; no timing improvement over the old revision is claimed.

The checkout now uses FIDX format v1 and different writer/reader APIs. The real replay source in the repository still uses earlier APIs, so an isolated adapter uses current column writers, caller-owned result buffers, copied PMAP ownership, and fail-fast corruption handling. The repository itself has no local modifications. These runs use newly built v1 sidecars and do not establish old-v7 compatibility. GCC 8 reported one sign-conversion warning at `src/codec.c:248`; compilation, native tests, and Fil-C tests passed.

Elapsed replay times include footer, metadata, reader opens, lookup, Parquet reads, decoding and rechecks. Eviction, result hashing/comparison, and final Parquet file/metadata teardown are outside the timer. `parquet_bytes` counts compressed column read requests, excluding the 64-KiB footer; `kernel_bytes` includes process-attributed I/O and read-ahead. `sidecar_bytes` is `null` because the current API removed the former reader byte counter. Sidecar file sizes are measured separately.

The [machine-readable results](results.json) contain all 36 replay records, trial ranges, paired ratios, dataset/oracle hashes, build measurements, and 36 microbenchmark trials. The [evidence archive](evidence.tar.gz) contains raw stdout/stderr, test/build/pull logs, adapter source and diff, the build recipe, runner, summary script, and SHA-256 manifest. Workloads, Parquet values, and sidecars are kept in private scratch storage.

Scratch directory: `/data00/agent-scratch/fidx/real-bench-20261208`. The first source's build and first `both` replay were run before the runner; their raw results are included, without process resource receipts. Remaining builds/replays and probes have 46 process receipts. To reproduce, build the current static library in `native`, build the adapter using the included CMake recipe, run the source-01 `build` and `both` commands on CPU 8, then run `run_real.py` for the remaining work. Use fresh scratch paths; existing workload/oracle paths are recorded in `datasets.json`.

Verification result: **PASS**. Full scan and indexed results match every stored oracle row; all structural counters are stable across the three trials.
