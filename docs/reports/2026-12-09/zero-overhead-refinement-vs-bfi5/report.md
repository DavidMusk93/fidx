---
doc_id: fidx-zero-overhead-refinement-bfi5-real-corpus-2026-12-09
kind: study
status: archived
authority: evidence
applies_to:
  - zero-overhead-refinement-vs-bfi5-real-corpus
depends_on: []
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# FIDX equality refinement and wider sticky cohorts versus Tide BFI5 v2

FIDX beat fresh Tide BFI5 v2 by median on **12/12 cold and 12/12 warm**
isolated queries. Q0, Q1, Q7, and Q10 passed all eight absolute time
caps. The batch reached **3.694× cold and 4.498× warm**, and interleaved
coverage rose from **114/196 to 127/196**. All **702** exact replay
records and **nine** native file checks passed. Warm Q2 was the closest
case: the median lead was about 7 µs, and FIDX won only one of three
paired trials.

## Match and method

[Feedback 0014](../../../../feedback/0014-zero-overhead-refinement-and-cohort-tuning.md)
measures `200ee424b1e1579c2290c1f39fd142ef49d85488` against a fresh native
Tide BFI5 v2 control. Input hashes match [0013](../sticky-cohorts-vs-bfi5/report.md):
three TLB captures, **14,051,789 rows in 49 row groups**, and 36 file-local
equality representatives. Both indexes cover `domain`, `url_uri`, `log_id`,
and `device_id`; FIDX hashes full values with `h(r)`. The selected Parquet
chunks occupy 2,765,414,661 compressed bytes. BFI5 is built on all four
columns, outside its production auto-disable and file budget.

Three paired builds and three paired replay trials per file alternate arm
order and run serially on CPU 8, on a shared Xeon Platinum 8457C host.
Cold means eviction-advised. Warm reopens in the same process. Each table
reports a median of three source-summed trials unless otherwise stated.
Each speedup divides the paired campaign's BFI5 median by its FIDX median;
the JSON also keeps individual trial values. Elapsed time includes open,
lookup, refinement and result assembly, excluding oracle checks.
The 0013 figures are from a separate run on the same host and inputs.

## Timed adapter

The adapter uses the source-bound 0014 code for:

- `refine()` single equality: a length check and byte comparison without
  a hash-map lookup; `hit_ptr` reuses a confirmed dictionary value address
  only for a dictionary-only chunk.
- Direct single-term output: emit `(group, row)` into the result vector,
  bypassing both intermediate row vectors. The final vector can still grow.
- All selected pages: use local row numbers directly when the selected
  pages cover the entire group. Otherwise remap through the selected pages.
- Batch dispatch: use `exact_len_mask` ahead of hash lookup, with lengths
  63 and above sharing a bit. Exact equality still checks the full value.
- `visitColumn()`: read up to 4,096 rows per batch and skip per-row
  definition-level checks when the batch has no nulls.

The original materializing generation path still builds the sidecar,
using the new shared decoder. Native BFI5 and full scan use the original
pinned executable and library closure. The BFI5 replay still uses
1,024-row decoder batches and hash-map dispatch for exact refinement.
The indexed path keeps one adapter-only addition: count rows for
fallback groups in telemetry. This is an end-to-end comparison of these
replay paths; it does not isolate index-format cost or predict how BFI5
would run with the same refinement changes. `parquet_s` includes work
inside refinement, so moving hit emission there changes its scope.

## Scenario sweep

The isolated queries reuse the original ordering: sample hit, frequent
hit, and confirmed miss for each of four columns. The 0013 journal
records **8/12** cold and **9/12** warm wins against its fresh BFI5;
Q1 already won warm. The four focus queries below match the brief.
A win requires strictly lower elapsed time; the explicit time caps
are scored separately. Logical Parquet bytes count requested compressed
pages or chunks and any needed dictionaries. They exclude the footer
and sidecar. `kernel_bytes` is the process's Linux `read_bytes` delta,
which also includes other file reads and is not a device trace.

### Cold

| Query | Case | 0013 FIDX (ms) | 0014 FIDX (ms) | Fresh BFI5 (ms) | BFI5 / FIDX | Paired wins | 0014 time cap |
| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 215.604 | 93.683 | 205.300 | 2.191× | 3/3 | Pass: <198 ms |
| Q1 | `domain / sample_hot` | 314.682 | 136.625 | 302.567 | 2.215× | 3/3 | Pass: <300 ms |
| Q2 | `domain / miss` | 5.845 | 6.014 | 9.037 | 1.503× | 3/3 | — |
| Q3 | `url_uri / sample_hit` | 41.577 | 40.304 | 1,031.252 | 25.587× | 3/3 | — |
| Q4 | `url_uri / sample_hot` | 1,545.528 | 1,329.687 | 7,605.480 | 5.720× | 3/3 | — |
| Q5 | `url_uri / miss` | 6.177 | 6.967 | 26.088 | 3.744× | 3/3 | — |
| Q6 | `log_id / sample_hit` | 23.146 | 20.499 | 105.162 | 5.130× | 3/3 | — |
| Q7 | `log_id / sample_hot` | 808.731 | 518.463 | 795.662 | 1.535× | 3/3 | Pass: <790 ms |
| Q8 | `log_id / miss` | 5.814 | 5.966 | 85.461 | 14.325× | 3/3 | — |
| Q9 | `device_id / sample_hit` | 41.831 | 37.475 | 66.649 | 1.778× | 3/3 | — |
| Q10 | `device_id / sample_hot` | 738.387 | 538.844 | 715.703 | 1.328× | 3/3 | Pass: <680 ms |
| Q11 | `device_id / miss` | 6.257 | 6.175 | 18.576 | 3.008× | 3/3 | — |

### Warm

| Query | Case | 0013 FIDX (ms) | 0014 FIDX (ms) | Fresh BFI5 (ms) | BFI5 / FIDX | Paired wins | 0014 time cap |
| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| Q0 | `domain / sample_hit` | 163.462 | 52.467 | 155.396 | 2.962× | 3/3 | Pass: <150 ms |
| Q1 | `domain / sample_hot` | 247.702 | 75.480 | 236.657 | 3.135× | 3/3 | Pass: <235 ms |
| Q2 | `domain / miss` | 0.520 | 0.558 | 0.565 | 1.012× | 1/3 | — |
| Q3 | `url_uri / sample_hit` | 15.735 | 12.504 | 880.620 | 70.430× | 3/3 | — |
| Q4 | `url_uri / sample_hot` | 1,074.071 | 910.686 | 6,804.350 | 7.472× | 3/3 | — |
| Q5 | `url_uri / miss` | 0.524 | 0.498 | 5.790 | 11.623× | 3/3 | — |
| Q6 | `log_id / sample_hit` | 5.353 | 3.689 | 66.634 | 18.061× | 3/3 | — |
| Q7 | `log_id / sample_hot` | 666.873 | 405.712 | 648.898 | 1.599× | 3/3 | Pass: <640 ms |
| Q8 | `log_id / miss` | 0.526 | 0.578 | 50.493 | 87.392× | 3/3 | — |
| Q9 | `device_id / sample_hit` | 15.193 | 9.982 | 34.920 | 3.498× | 3/3 | — |
| Q10 | `device_id / sample_hot` | 579.570 | 392.887 | 571.406 | 1.454× | 3/3 | Pass: <520 ms |
| Q11 | `device_id / miss` | 0.619 | 0.554 | 4.073 | 7.350× | 3/3 | — |

The focus queries requested the same Parquet bytes and decoded the same
number of rows as 0013 FIDX. Fresh BFI5 also did the same data work on
Q0, Q1, and Q10; it read 2,660 more compressed bytes on Q7.
On Q10, both paths decoded 14,051,789 rows and emitted 6,945,034 ordered
matches. FIDX's warm elapsed time fell from 579.570 to 392.887 ms,
with no change in data work. The run supports a lower decode, refinement,
and output cost overall; it does not isolate each code change.

| Focus query | Matches | Decoded rows, FIDX / BFI5 | Parquet bytes, FIDX / BFI5 |
| --- | ---: | ---: | ---: |
| Q0 | 54 | 7,401,069 / 7,401,069 | 6,816,004 / 6,816,004 |
| Q1 | 696,698 | 11,045,798 / 11,045,798 | 9,994,795 / 9,994,795 |
| Q7 | 43,115 | 14,051,424 / 14,051,789 | 58,633,746 / 58,636,406 |
| Q10 | 6,945,034 | 14,051,789 / 14,051,789 | 63,130,984 / 63,130,984 |

All 36 FIDX cold-miss observations skipped copying `PAGE_MAP` and
decoded zero rows. The pooled cold miss medians ranged from 5.966 to
6.967 ms. For sparse URI, all 18 file/cache/trial observations decoded
one data page of 4,096 rows: **12,288 rows** and **2,996,364 B** across
the three captures per trial. BFI5 decoded 900,000 rows and requested
171,430,877 B on that same query.

## Batch

| Cache | 0013 FIDX (s) | 0014 FIDX (s) | Fresh BFI5 (s) | 0013 ratio | 0014 ratio | Target |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| Cold | 3.436953 | 2.592004 | 9.575870 | 2.747× | **3.694×** | Pass: ≥2.85× |
| Warm | 2.670027 | 1.874323 | 8.431240 | 3.159× | **4.498×** | Pass: ≥3.25× |

FIDX batch elapsed time fell 24.6% cold and 29.8% warm from 0013.
Logical Parquet requests stayed at 358,057,881 B in both modes.
Individual paired speedups ranged from 3.533× to 3.710× cold and
4.400× to 4.518× warm.

## Serialized cohorts and storage

The writer now starts a primary run at `min_nb + floor(min_nb / 25)`
before rounding larger sizes, and may reuse the previous block count
up to `min_nb + floor(min_nb / 8) + 32` for an unchanged block width.
This affects primary sizing, not fingerprint widths. A cohort is a
maximal flagged run of at least two adjacent groups in one column and
file with the same block width, primary block count and seed. The
readback counts all 196 layouts across the files. Serialized runs alone
cannot establish fault counts or single-page residency.

| Column | Run lengths on `01` | Run lengths on `02` | Run lengths on `03` | 0014 runs | 0013 groups covered | 0014 groups covered |
| --- | --- | --- | --- | ---: | ---: | ---: |
| `domain` | 4, 6, 2 | 2, 11 | 5, 10 | 7 | 44 | 40 |
| `url_uri` | 3, 2, 2, 3 | 2 | 2, 2, 3, 2 | 9 | 19 | 21 |
| `log_id` | 15 | 2, 9, 3 | 9, 5 | 6 | 40 | 43 |
| `device_id` | 2, 2, 2, 2 | 2, 2, 2, 2 | 2, 2, 3 | 11 | 11 | 23 |
| **Total** | **12 runs** | **10 runs** | **11 runs** | **33** | **114** | **127** |

Coverage reached **64.8%**, above the 0014 target of more than 114
layouts. Device coverage gained 12 and URI gained two; domain lost four.
The longest run is 15 `log_id` groups on `01`. Its 2,880 B two-stripe
probe window can straddle a 4 KiB boundary.

| Source | 0013 FIDX (B) | 0014 FIDX (B) | Fresh BFI5 (B) |
| --- | ---: | ---: | ---: |
| `01` | 18,308,932 | 18,618,260 | 12,007,936 |
| `02` | 18,846,380 | 19,119,916 | 12,520,608 |
| `03` | 18,695,316 | 18,979,988 | 12,552,992 |
| **Total** | **55,850,628** | **56,718,164** | **37,081,536** |

FIDX used **1.530×** BFI5 storage. The 867,536 B increase over 0013
(1.55%) is entirely in `RIBBON1`, which rose to 54,868,904 B.
`BUCKETS` stayed at 15,472 B. Complete FIDX build time fell from
24.875 to **24.270 s**, versus **23.686 s** for fresh BFI5. The FIDX timer
includes durable file publication. The BFI5 writer closes without
equivalent syncs, and verification is outside both timers.

## Correctness and evidence

The pinned SDK build passed **5/5** CTest checks. All **702/702** replay
records had exact ordered row identities and `result_digest` parity
against the original oracle and matched full scan. All **9/9** FIDX
files passed `fidx_verify_file`. Independent readback reconciled all
18 sidecar hashes and lengths, including nine fresh BFI5 files that
match 0013 byte for byte. The rebuilt library, stock replay and timed
adapter were byte identical to the measured artifacts. All three
export the unified emitter and lack the retired symbol.

The parity checks cover the specified equality representatives and
their batch. They do not establish behavior on all Parquet inputs or
compatibility with pre-0013 sidecars or caller objects; see
[the upgrade notes](../sticky-cohorts-vs-bfi5/report.md#upgrade-compatibility).

The [evidence archive](evidence.tar.gz) retains the paired readings,
native verification, and serialized layout audit. See
[results JSON](results.json), [source provenance](source-provenance.json),
and [reproduction steps](reproduce.md).
