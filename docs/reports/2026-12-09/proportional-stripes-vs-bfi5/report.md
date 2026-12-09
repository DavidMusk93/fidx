---
doc_id: fidx-proportional-stripes-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - proportional-stripes-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX proportional stripes and lazy column open versus Tide BFI5 v2

0017 passed both storage gates at **51.718 MB (1.39472× BFI5)** and
fixed cold Q5, the URI miss. It missed the build cap at **24.640 s**
and won **10/12 cold and 11/12 warm** scenarios. The **2.717× cold**
batch missed its target; the **4.467× warm** batch passed. The
physical-host run passed **702/702** exact replay checks and
**9/9** FIDX file checks.

## Match and method

[Feedback 0017](../../../../feedback/0017-proportional-stripe-interleaving-lazy-open.md)
measures `1fe771c3fca1eb8b4954e7b4c0a76c1ff288045b` against fresh
native Tide BFI5 v2 on the same physical Xeon Platinum 8336C host as
[0016](../tight-ribbon128-vs-bfi5/report.md). The exact Parquet,
workload and oracle hashes bind **14,051,789 rows in 49 row groups**
and 36 file-local equality representatives. The one-minute load
average ranged from 1.51 to 3.39 across 37 samples on 128 logical
CPUs. Both indexes cover
`domain`, `url_uri`, `log_id` and `device_id` on the same
2,765,414,661 compressed bytes. BFI5 uses its native payload
selection with all four columns built, outside production
auto-disable and the file budget. FIDX uses `h(r)` throughout.

The stock Parquet replay source, generated timed adapter, and public
header are unchanged. The timed executable links the freshly built
0017 library; BFI5 and the full scan use the same pinned executable
and runtime bytes as 0016. Both arms generate sidecars on the physical
host. Three paired builds and three paired replay trials per file
alternate arm order on CPU 8. Cold means eviction-advised; warm
reopens within that process. Each speedup divides the median of
source-summed fresh BFI5 trials by the corresponding FIDX median.
The acceptance timers exclude oracle comparison and verification.

## Stripe layout and storage

RIBBON1 packs 256 stripes per column. Within stripe `k`, each group
contributes blocks from `floor(kN/256)` through
`floor((k+1)N/256) - 1`, where `N` includes the guard block. Stripe
segments follow row-group order. There is no cohort flag, common
block-count pad, or requirement that every small group contribute to
each individual stripe. The independent audit derives all stripe
extents, checks both Ribbon guards, rejects the retired flag, and
compares exact bucket ends against `PAGE_MAP`. The 0016 cohort metric
counted only groups in flagged runs; it is not the 0017 metric.

The C signatures and version field remain unchanged. The physical
RIBBON1 order changed; use newly generated sidecars with the matching
reader. The file version and CRC alone do not distinguish those layouts.

All **196/196** layouts participate and no descriptor carries the old
flag. Only **152/196** use seed 1, down from 188 in 0016. The groups
with other seeds can receive their own prefetch requests.

| Column | Participating groups | Seed 1 groups | Largest stripe in any file (B) |
| --- | ---: | ---: | ---: |
| `domain` | 49 | 49 | 1,224 |
| `url_uri` | 49 | 37 | 25,872 |
| `log_id` | 49 | 27 | 29,400 |
| `device_id` | 49 | 39 | 13,872 |

| File | 0016 FIDX (B) | 0017 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 17,235,336 | 16,894,256 | 12,007,936 |
| `02` | 17,754,908 | 17,508,580 | 12,520,608 |
| `03` | 17,577,184 | 17,315,584 | 12,552,992 |
| **Total** | **52,567,428** | **51,718,420** | **37,081,536** |

Total FIDX storage fell by **849,008 B (1.62%)**. It passed both
gates: **51.718 MB** is below 52.0 MB, and **1.39472×** is at most
1.40× BFI5. RIBBON1 fell by 858,864 B to 49,866,480 B; RIBBON2 grew
by 9,856 B to 1,728,832 B. `BUCKETS` stayed at 16,040 B, `PAGE_MAP`
at 102,680 B, and the other sections were unchanged.

## Build

Median complete FIDX build was **24.640 s**, missing the strict
**23.0 s** cap in every trial (24.640, 24.575 and 24.676 s). The
0016 FIDX median on this host was 22.975 s. Fresh BFI5 took
**20.859 s**, versus 20.823 s in 0016. The FIDX timer includes
file and directory syncs; BFI5 closes without equivalent syncs.
Verification runs after timing. The FIDX adapter's `encode_s`
times feeding values to the writer rather than group completion.

## Query and batch findings

A scenario win requires a strictly lower median than fresh BFI5.
The JSON retains the three paired trials; the warm Q2 gate also
asks for a win in all three pairs. Logical Parquet bytes include
requested data and dictionaries but exclude footer and sidecar reads.
`kernel_bytes` is the Linux process `read_bytes` delta.

| Query | Case | 0016 cold (ms) | 0017 cold (ms) | BFI5 cold (ms) | Cold ratio | 0016 warm (ms) | 0017 warm (ms) | BFI5 warm (ms) | Warm ratio | Paired wins cold / warm |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 145.176 | 174.219 | 252.695 | 1.450× | 51.919 | 51.987 | 164.224 | 3.159× | 3/3 / 3/3 |
| Q1 | `domain / sample_hot` | 137.482 | 125.958 | 299.545 | 2.378× | 79.508 | 79.295 | 248.968 | 3.140× | 3/3 / 3/3 |
| Q2 | `domain / miss` | 2.394 | 2.320 | 4.120 | 1.776× | 0.417 | 0.423 | 0.390 | 0.923× | 3/3 / 0/3 |
| Q3 | `url_uri / sample_hit` | 215.399 | 157.377 | 2,169.744 | 13.787× | 11.540 | 11.492 | 828.704 | 72.111× | 3/3 / 3/3 |
| Q4 | `url_uri / sample_hot` | 4,072.345 | 4,070.335 | 16,402.780 | 4.030× | 801.708 | 796.669 | 6,387.598 | 8.018× | 3/3 / 3/3 |
| Q5 | `url_uri / miss` | 126.862 | 79.577 | 108.277 | 1.361× | 0.480 | 0.476 | 4.823 | 10.142× | 3/3 / 3/3 |
| Q6 | `log_id / sample_hit` | 93.209 | 104.318 | 237.302 | 2.275× | 3.374 | 3.414 | 65.937 | 19.311× | 3/3 / 3/3 |
| Q7 | `log_id / sample_hot` | 623.808 | 638.297 | 924.898 | 1.449× | 423.438 | 424.640 | 697.498 | 1.643× | 3/3 / 3/3 |
| Q8 | `log_id / miss` | 38.624 | 85.860 | 139.130 | 1.620× | 0.439 | 0.492 | 50.960 | 103.555× | 3/3 / 3/3 |
| Q9 | `device_id / sample_hit` | 122.214 | 79.734 | 77.353 | 0.970× | 11.000 | 9.057 | 31.724 | 3.503× | 1/3 / 3/3 |
| Q10 | `device_id / sample_hot` | 566.635 | 552.357 | 723.428 | 1.310× | 367.643 | 368.227 | 551.873 | 1.499× | 3/3 / 3/3 |
| Q11 | `device_id / miss` | 3.967 | 32.272 | 18.806 | 0.583× | 0.483 | 0.448 | 3.298 | 7.367× | 1/3 / 3/3 |

Cold Q5 recovered in all three pairs. Cold Q9 improved by 42.480 ms
from 0016 but remained 2.381 ms behind fresh BFI5. Cold Q11 became
the other loss: its FIDX lookup took 30.222 ms, with no Parquet bytes
requested or rows decoded. Warm Q2 remained behind BFI5 in all
three pairs. Its FIDX median exceeded fresh BFI5 by about 33 µs.

| Cache | 0016 FIDX (s) | 0017 FIDX (s) | Fresh BFI5 (s) | 0016 speedup | 0017 speedup | Gate |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| Cold | 7.484510 | 7.179850 | 19.505860 | 2.651× | **2.717×** | Miss: ≥3.6× |
| Warm | 1.794090 | 1.790810 | 7.999810 | 4.469× | **4.467×** | Pass: ≥4.45× |

Both FIDX batches requested 347,202,411 logical Parquet bytes, the
same as 0016. Fresh BFI5 requested 1,495,868,029 B.
The URI sample hit kept one 4,096-row page per file in all 18
observations, 12,288 rows pooled per trial.

## Diagnostic telemetry

The telemetry ran separately from the acceptance timings. Diagnostic
copies of the two replay drivers check the same exact rows and
digests. Cold Q5 and Q9 take `getrusage(RUSAGE_SELF)` deltas around
the existing timed window; their lookup and I/O metrics are from
that diagnostic replay. FIDX's linker wrapper counts its submitted
`POSIX_MADV_WILLNEED` calls and bytes in the same window. These counts
and fault totals do not measure physical disk seeks.

For warm Q2, index open includes `fidx_open()` plus `fidx_column()`
for FIDX and `ReadForPruning()` for BFI5. Index close covers destroying
the corresponding reader and file handles or the BFI5 index object.
Parquet file open and close are outside those three index subtimers.
`fidx_open()` still scans descriptors for validation and section
extents; materializing per-group reader state is deferred to
`fidx_column()`. `perf stat` enables events for the warm window only.
The counts include the small diagnostic boundary overhead.

The build counter trial uses the unchanged timed FIDX executable
with `perf stat` over the complete process for each of three files.
One separate fresh sampling pass records user-space cycles and ranks
self samples across those files with `perf report`. Neither
diagnostic timing enters the acceptance medians. The profile and
counter trials verify their sidecars against the timed builds.

| Cold case | Arm | Major faults | Minor faults | Lookup (ms) | `read_bytes` | WILLNEED calls | Advised bytes |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Q5 URI miss | FIDX | 6 | 94 | 1.490 | 589,824 | 15 | 679,936 |
| Q5 URI miss | BFI5 | 0 | 1,159 | 86.284 | 14,475,264 | — | — |
| Q9 device hit | FIDX | 39 | 3,602 | 0.967 | 2,179,072 | 13 | 372,736 |
| Q9 device hit | BFI5 | 0 | 3,753 | 17.185 | 11,403,264 | — | — |

Values are medians of three source-summed diagnostic trials. Q5
submitted 5, 5 and 5 calls; Q9 submitted 4, 5 and 4 across the files.
No advice call returned an error. The one-call expectation did not
hold. FIDX elapsed times in these separate cold diagnostics were
3.545 ms for Q5 and 27.899 ms for Q9, versus 79.577 and 79.734 ms in
acceptance. Eviction advice does not guarantee the same cache state
across invocations; the diagnostics describe their own replay windows.

| Warm Q2 arm | Index open (µs) | Lookup (µs) | Index close (µs) | Cycles | Instructions | Syscall entries |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FIDX | 27.848 | 23.775 | 26.717 | 1,428,591 | 2,621,312 | 54 |
| BFI5 | 40.272 | 8.185 | 0.803 | 1,307,372 | 2,391,544 | 54 |

FIDX opened sooner in the diagnostic run, but spent more time in
lookup and close. The warm-window hardware counters cover the
replay and boundary control, not just the three subtimers.

| Whole-build perf stat event | Three-file count |
| --- | ---: |
| Cycles | 74,336,627,467 |
| Instructions | 175,497,851,168 |
| LLC load misses | 21,807,234 |
| Minor faults | 969,693 |

All events reported 100% running time. The counter trial measured
46.855 s of build wall time; the separate sampling pass measured
24.976 s and kept **68,350** samples with **zero lost**. This
variation is another reason to keep those trials outside the build gate.
Percentages below use all 68,350 samples; the adapter is statically
linked with `libfidx.a`. Exact mangled symbol names are in the JSON.

| Rank | Overall symbol | Share | FIDX executable symbol | Share |
| ---: | --- | ---: | --- | ---: |
| 1 | `ZSTD_decompressSequences_bmi2.isra.5` | 23.37% | `fx_ribbon_build16` | 18.48% |
| 2 | `fx_ribbon_build16` | 18.48% | `fx_xxh3` | 10.19% |
| 3 | Unresolved in `libc.so.6` | 12.04% | `sort_entries` | 3.67% |
| 4 | `HUF_decompress4X2_usingDTable_internal_bmi2` | 11.54% | `fidx_col_writer_end` | 1.17% |
| 5 | `fx_xxh3` | 10.19% | `visitColumn` | 1.01% |
| 6 | `malloc` | 7.52% | `fidx_col_writer_add` | 0.66% |
| 7 | `sort_entries` | 3.67% | `emit_key.part.1` | 0.62% |
| 8 | `HUF_readDTableX2_wksp` | 2.60% | `buildSidecar` | 0.57% |
| 9 | `ZSTD_buildFSETable` | 1.42% | `cmp_entries` | 0.44% |
| 10 | Parquet `PlainDecoder<BYTE_ARRAY>::Decode` thunk | 1.34% | `basic_string::_M_construct` | 0.42% |

## Verification and evidence

The pinned SDK build passed **5/5** CTest cases. Independent builds
reproduced the library, stock replay and timed adapter byte for byte.
All **702/702** timed records matched ordered rows and digests;
**9/9** FIDX artifacts passed `fidx_verify_file`; all nine fresh
BFI5 files matched 0016 byte for byte. Layout audits covered all
18 build artifacts, and all 54 diagnostic replay observations
matched the same exact oracle.

[Results JSON](results.json) includes all paired trials, stripe
geometry, individual telemetry observations and build profiles.
See also the [evidence archive](evidence.tar.gz),
[source provenance](source-provenance.json) and
[reproduction guide](reproduce.md).
