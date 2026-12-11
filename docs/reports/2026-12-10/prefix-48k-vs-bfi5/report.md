---
doc_id: fidx-prefix-48k-bfi5-2026-12-10
kind: study
status: archived
authority: evidence
applies_to:
  - feedback-0034
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# 0034: 48 KiB inline prefix versus fresh Tide BFI5 v2

On `0cc149f`, FIDX won **11/12 cold** and **12/12 warm** scenarios by median, with **71/72 paired wins**. Traced sidecar preads fell from **132 to 114**. All 9/9 sidecars matched 0033 byte for byte, with **51,568,530 B** (1.390679x BFI5).

Missed gates: Cold 12/12 median wins; Cold 36/36 paired wins; Cold Batch >= 2.80x; 72/72 paired wins; Warm Q2 <= 0.382 ms.

[Feedback 0034](../../../../feedback/0034-48k-prefix-zero-tier1-tail.md) raises the initial `fidx_open()` read from 12 KiB to 48 KiB so `fidx_column()` can use GLOBAL and Tier 1a directly from that buffer. The benchmark built exact source with GCC/G++ 8.3.0 and `-Werror`. The timed adapter matches 0033's generated source; indexed replay shared one 65,536 B Arrow footer read per source between metadata parsing and the identity hash.

The corpus held 14,051,789 rows in 49 row groups. The run used physical CPU 8 (Intel(R) Xeon(R) Platinum 8336C CPU @ 2.30GHz; SMT siblings 8,72) from 2026-12-11T03:19:28+00:00 to 2026-12-11T03:37:01+00:00; one-minute host load ranged from 1.40 to 2.87. For each source, fresh FIDX/BFI5 build and replay pairs alternated arm order in three trials. The third build pair supplied every replay trial. Cold replay requested eviction; warm replay reopened in the same process. A trial total sums the three source times. Scenario wins compare arm medians; paired wins compare matched trials. Batch is timed separately and excluded from the sweep.

## Paired timings

| Cache | Median wins | Paired wins | FIDX batch (s) | BFI5 batch (s) | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: |
| cold | 11/12 | 35/36 | 7.072700 | 19.600480 | 2.771287x |
| warm | 12/12 | 36/36 | 1.777867 | 8.000890 | 4.500275x |

| Query | Cold FIDX (ms) | Cold BFI5 (ms) | Warm FIDX (ms) | Warm BFI5 (ms) | Paired wins cold / warm |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q0 | 146.996 | 250.712 | 50.211 | 163.858 | 3/3 / 3/3 |
| Q1 | 133.782 | 299.902 | 76.735 | 248.612 | 3/3 / 3/3 |
| Q2 | 2.571 | 4.255 | 0.384215 | 0.396271 | 3/3 / 3/3 |
| Q3 | 109.281 | 2170.609 | 11.435 | 830.357 | 3/3 / 3/3 |
| Q4 | 4022.993 | 16283.890 | 798.979 | 6395.340 | 3/3 / 3/3 |
| Q5 | 68.640 | 120.103 | 0.430 | 4.802 | 3/3 / 3/3 |
| Q6 | 50.673 | 252.772 | 3.367230 | 66.097400 | 3/3 / 3/3 |
| Q7 | 591.171 | 930.002 | 418.377 | 698.478 | 3/3 / 3/3 |
| Q8 | 39.761 | 154.631 | 0.411 | 50.899 | 3/3 / 3/3 |
| Q9 | 83.682 | 108.965 | 9.068030 | 31.678610 | 3/3 / 3/3 |
| Q10 | 532.776 | 717.259 | 364.969 | 549.839 | 3/3 / 3/3 |
| Q11 | 18.912 | 18.853 | 0.403 | 3.278 | 2/3 / 3/3 |

Pairs without a FIDX win: cold Q11 trial 3 (18.912289 vs 18.853440 ms).

## Warm phases versus 0033

| FIDX metric | 0033 (12 KiB) | 0034 (48 KiB) |
| --- | ---: | ---: |
| Q2 total (ms) | 0.385496 | 0.384215 |
| Q2 sidecar open (us) | 12.489000 | 26.678000 |
| Q2 column open phase (us) | 10.386000 | 1.339000 |
| Q2 footer read and identity (us) | 70.103000 | 68.457000 |
| Q6 total (ms) | 3.369840 | 3.367230 |
| Q9 total (ms) | 9.082550 | 9.068030 |

Warm Q2 was **0.384215 ms**. The stock column open timer measured **1.339000 us** across all three sources. Q2 uses only `domain`, so that phase spans one `fidx_column()` call per source, plus the adapter's loop and reader bookkeeping. Phase medians are independent. The larger prefix shifts bytes into sidecar open; a lower column open time alone cannot establish a lower end-to-end time.

## Where the reads went

| Read class | 0033 | 0034 |
| --- | ---: | ---: |
| `GLOBAL` | 6 | 0 |
| `OPEN_PREFIX` | 42 | 42 |
| `PAGE_MAP` | 18 | 18 |
| `TIER1_TAIL` | 12 | 0 |
| `TIER2_LAZY_BLK` | 18 | 18 |
| `TIER2_WINDOW` | 36 | 36 |
| Total | 132 | 114 |

The trace covers 42 sidecar lifetimes: seven queries, three sources, and both cache states. Every initial read was **49,152 B**, adding 36,864 requested bytes to the opener. The traced syscalls requested 3,605,120 B in total versus 2,233,276 B for 0033, including bytes served by the page cache. GLOBAL ends at 25,455, 31,844, and 34,235 B on the three sources; source 02's last Tier 1a byte is below offset 48,620. The Q2 cold/warm trace totals are 3/3 across all three sources. Q11 cold preads per source: 2/2/2. Split-buffer fallback reads: **0**. The first read grew and the 18 documented follow-ups disappeared; all other read offsets and sizes matched 0033.

The [0033 journal](../warm-regression-fix-vs-bfi5/report.md) had one cold Q11 paired loss. FIDX's three source times for that trial were 0.760, 1.146, and 21.732 ms; source 03 dominated the total. The eliminated Tier 1a read was on source 02, so the syscall change does not establish the cause of the earlier loss.

0034 cold Q11 trial 3 missed by 58.849 us. FIDX's source times for that pair were 1.028, 0.967, 16.917 ms (01 through 03).

## Correctness and storage

| Source | FIDX (B) | BFI5 v2 (B) |
| --- | ---: | ---: |
| 01 | 16,845,955 | 12,007,936 |
| 02 | 17,451,944 | 12,520,608 |
| 03 | 17,270,631 | 12,552,992 |

Median build times were 22.783 s for FIDX and 20.689 s for BFI5 across the corpus. The runner verified **702/702** exact ordered-row and digest replays and **9/9** physical FIDX sidecars with `fidx_verify()`. Strict GCC 8.3 `make test` passed **4/4** DST seeds and the library build; **5/5** CTests passed. Explorer matched **588/588** native results (432 striped).

The BUMP audit checked all 1,346 stored records and 6,764 exact matching row occurrences, including 4,785 outside the stored groups. Native omissions: **0**; Explorer omissions: **0**. The wire and workload hashes bind the audit to the timed files.

## Acceptance gates

| Gate | Result |
| --- | --- |
| Pure GCC/G++ 8.3 with -Werror, make test (4 DST seeds), shared library | PASS |
| Stock single-read adapter on 234 FIDX replays | PASS |
| 702 exact replays and 9 file verifications | PASS |
| 5 CTests | PASS |
| 588 Explorer/native comparisons | PASS |
| Zero BUMP omissions | PASS |
| 114 preads across 42 lifetimes, zero GLOBAL, TIER1_TAIL, or split-buffer fallbacks | PASS |
| 51,568,530 B, <= 1.393x BFI5 and 9/9 byte-identical to 0033 | PASS |
| Cold 12/12 median wins | **MISS** |
| Cold 36/36 paired wins | **MISS** |
| Cold Batch >= 2.80x | **MISS** |
| Warm 12/12 median wins | PASS |
| Warm 36/36 paired wins | PASS |
| 72/72 paired wins | **MISS** |
| Warm Q2 <= 0.382 ms | **MISS** |
| Warm Q2 fidx_column phase <= 3 us | PASS |
| Warm Q6 <= 3.40 ms | PASS |
| Warm Q9 <= 9.10 ms | PASS |

See [per-trial results](results.json), [source and executable hashes](source-provenance.json), and [reproduction instructions](reproduce.md).
