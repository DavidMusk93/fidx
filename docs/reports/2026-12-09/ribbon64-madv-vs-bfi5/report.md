---
doc_id: fidx-ribbon64-madv-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - ribbon64-madv-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Ribbon64 paging advice versus Tide BFI5 v2

Cold URI and ID misses fell from **38.9–43.6 ms to 13.0–14.6 ms**.
Their process-accounted reads fell from **6.95–7.17 MB to 0.38–0.39 MB**.
All three met their cold-miss targets and beat fresh BFI5. The domain
miss took longer despite lower read bytes. Cold batch improved to
**4.167 s**; warm batch was nearly unchanged at **3.300126 s**.

## Matched run

[Feedback 0009](../../../../feedback/0009-ribbon64-cold-madv-willneed.md)
repeats [0008](../ribbon64-vs-bfi5/report.md) at
`f266bcdf1445aa509599a184cb11ba4bd9c7d35e`. It uses the same three TLB
captures (**14,051,789 rows, 49 row groups**), four columns (`log_id`,
`device_id`, `domain`, `url_uri`), and 36 file-local equality queries.
Every FIDX column uses `h(r)`. Parquet, workload and oracle hashes are
identical to 0008. Both arms cover all four columns; BFI5's production
auto-disable and file budget do not apply.

The stock `fidx-parquet-replay` target and all five CTest checks passed
with the pinned Tide Arrow/Parquet 8 SDK. The timed adapter uses the same
four-column workload and original-byte recheck, with `indexed()` from
the new revision. The runner, BFI5 executable, full scan and loaded
runtime libraries are the same as 0008.

Each source contributes three paired builds and three paired cold/warm
replay trials. Replay uses the last fresh sidecar pair per file. The
runner reverses scan/FIDX/BFI5 order on the middle trial and runs
serially on CPU 8 of a shared Xeon Platinum 8457C host. Cold uses
eviction advice before reopening; warm reopens in the same child without
another eviction. The 0008 timings are a separate session with the same
protocol. Fresh BFI5 is the paired control.

## What the timers include

`fidx_open` requests `POSIX_MADV_RANDOM` on the file mapping. For supported
single-term queries, `indexed()` prepares the key once and calls
`fidx_probe_groups` for all groups in the file. It requests
`POSIX_MADV_WILLNEED` on the 4 KiB-aligned spans containing the primary
Ribbon windows before probing. The implementation does not issue
separate advice for secondary windows. Advice results are ignored by the
implementation; this study observes behavior under that protocol.
It does not confirm that each request completed asynchronously, count
page faults, or isolate the contribution of each change.

`elapsed_s` measures the replay from file open through candidate
selection and exact rechecking, with result verification outside the
timer. In 0008, FIDX `lookup_s` summed individual group calls. In 0009,
it includes the batch loop's key preparation, mask allocation, advice
and probes. BFI5 `lookup_s` wraps `ProbeBfi5` and excludes its separately
performed index open. These are recorded phase times, not identical
microbenchmarks.

`kernel_bytes` is the process's Linux `/proc/self/io` `read_bytes`
delta. It includes attributed reads across the replay, including footer
and index work. It is not logical Parquet data bytes, nor does it
identify the file or count every asynchronous read or page fault.
FIDX takes its final sample before exact verification; BFI5 takes its
final sample after checking rows and computing the digest. Both elapsed
timers stop before verification.
The report uses the median of three source-summed values for each
metric. Median components can come from different trials.

## Cold misses

| Representative | Counter | 0008 Ribbon64 | 0009 Ribbon64 | Fresh BFI5 v2 |
| --- | --- | ---: | ---: | ---: |
| `domain` | `elapsed_s` (ms) | 9.261 | 14.486 | 8.507 |
| `domain` | `lookup_s` (ms) | 2.148 | 2.238 | 4.038 |
| `domain` | `kernel_bytes` (B) | 1,536,000 | 335,872 | 1,179,648 |
| `url_uri` | `elapsed_s` (ms) | 43.627 | 13.014 | 25.149 |
| `url_uri` | `lookup_s` (ms) | 35.889 | 1.770 | 20.541 |
| `url_uri` | `kernel_bytes` (B) | 7,151,616 | 376,832 | 15,261,696 |
| `log_id` | `elapsed_s` (ms) | 40.917 | 14.574 | 83.028 |
| `log_id` | `lookup_s` (ms) | 33.630 | 2.137 | 29.085 |
| `log_id` | `kernel_bytes` (B) | 7,172,096 | 385,024 | 23,834,624 |
| `device_id` | `elapsed_s` (ms) | 38.874 | 13.038 | 18.323 |
| `device_id` | `lookup_s` (ms) | 31.271 | 2.207 | 13.822 |
| `device_id` | `kernel_bytes` (B) | 6,950,912 | 385,024 | 7,528,448 |

The URI, log, and device misses were **3.35×, 2.81×, and 2.98×** as
fast as in 0008, respectively. They were **1.93×, 5.70×, and 1.41×**
as fast as fresh BFI5. In both Ribbon runs, all four misses returned
zero exact rows and read zero logical Parquet data bytes. BFI5 kept
chunks totaling 900,000 positions and 3,731,371 logical data bytes for
the log miss, then also returned zero rows.

Domain is the exception: accounted reads dropped by 78%, but elapsed
time increased from 9.26 ms to 14.49 ms, with little change in the
recorded lookup phase. The 0008 domain miss had a much smaller lookup
cost than the URI and ID misses to begin with. The measurements do not
identify the cause of the domain difference. Feedback sets no domain
threshold.

## Twelve-case batch

| Cache | 0008 Ribbon64 (s) | 0009 Ribbon64 (s) | Fresh BFI5 (s) | 0009 speedup | 0009 time / speedup targets |
| --- | ---: | ---: | ---: | ---: | --- |
| Cold | 4.415673 | **4.166846** | 9.320990 | **2.237×** | ≤4.2 s met; ≥2.25× missed |
| Warm | 3.318057 | **3.300126** | 8.332820 | **2.525×** | ≤3.3 s missed; ≥2.5× met |

Speedups divide the fresh BFI5 median by the FIDX median. The warm time
exceeded its cutoff by 0.126 ms before rounding; that difference is
smaller than the observed trial spread. The historical warm change is
small compared with the cold improvement.

Both Ribbon runs decoded **43,390,464** positions and requested
**483,221,862 B** of logical Parquet data for the batch. Cold batch
`lookup_s` fell from 232.80 ms to 41.25 ms and `kernel_bytes` from
636,944,384 B to 599,171,072 B. Replay still spends most of its time
outside lookup in this batch; the isolated miss gains do not translate
into a proportional batch gain. The paired speedups ranged from
2.216× to 2.237× cold and from 2.465× to 2.608× warm.

## Exactness and unchanged storage

Each filtering path compares exact ordered `(row group, row)` positions
against the original oracle. The runner binds every `result_digest` to
the corresponding original case and fresh full scan. The build path
runs `fidx_verify_file` on all nine FIDX files outside the generation
timer. The post-run audit reads back the actual files and verifies both
their hashes and the section/column layout against the 0008 data.

Both formats kept their complete four-column file sizes: **65,705,316 B**
for FIDX and **37,081,536 B** for BFI5. Each of the 18 rebuilt artifacts
matches the hash and length of its corresponding 0008 artifact, including
every trial. The FIDX writer and serialized layout were unchanged.

All **702/702** replay records matched the exact ordered rows and digests.
All **9/9** FIDX artifacts passed native verification. An independent
rebuild matched the measured FIDX static archive and executable byte for
byte, and the archived receipts regenerate the published results.

The [evidence archive](evidence.tar.gz) contains the trial journal, CTest
and build logs, readbacks, and reproduction scripts. The
[machine-readable results](results.json) include all paired trials,
counter summaries, and target checks. [Source provenance](source-provenance.json)
binds the artifacts, and the [reproduction guide](reproduce.md) shows
how to rerun or regenerate the results.
