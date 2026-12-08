# Benchmark test details

The reports record three separate runs. Counts below describe the named
revision and preserved evidence. This publication adds documentation and copies
of evidence; no production line changes.

The publication recipe was also verified from a separate local FIDX checkout:
native 5/5, Python 8/8, and the unmodified archived comparison script passed
54 fresh smoke replay records plus 192 synthetic records against their exact
oracles. This one-trial, 4,096-row smoke run verifies reproduction; it is
separate from the real performance corpus. Its checks and log identities are
recorded in [publication-validation.json](publication-validation.json).

## Corpus and workload

The ID runs use three six-column projections with 14,051,789 rows and 49 row
groups. Source 01 has 4,500,000 rows from December 5 11:00. Sources 02 and 03
have 4,707,060 and 4,844,729 rows from December 5 23:00. The original earlier
source-02/03 blocks expired and were replaced before ID capture. Compressed
column bytes and row positions are preserved, with range-hash receipts in
`id-tail8/evidence.tar.gz`.

There are 38/37/38 independent full-value equality queries, respectively.
Each term references `log_id` or `device_id`; no conjunction is timed in the
ID runs. Categories are ordinary absent values, absent full values sharing a
present eight-byte suffix, exact one-hit keys, and exact ten-hit keys.
Preparation requests six keys per category but keeps underfilled categories.
Only source 01 supplies a ten-hit log representative. All three sources supply
one-hit and ten-hit device representatives.

Arrow preparation independently scans original values and writes exact ordered
`(query ordinal, row group, row)` positions. Replay must match every position,
match count and SHA-256 digest. The runner additionally checks declared query
counts, original ordinals, source-file/workload/manifest identity, source stat
identity and the complete phase/cache record set.

## Native and Python verification

At ID revision `a18ba4a38746e454f316d98c96a6ebc74d3dca00`, native CTest
passes 5/5 and Fil-C CTest passes 5/5:

| CTest | Purpose |
| --- | --- |
| `fidx.bench.workload` | Workload format, ID pipeline and malformed-input checks |
| `fidx.dst.1` | Deterministic randomized library checks, seed 1 |
| `fidx.dst.42` | Same checks, seed 42 |
| `fidx.dst.1592594996` | Same checks, seed 1592594996 |
| `fidx.dst.18446744073709551615` | Same checks, maximum unsigned 64-bit seed |

The full Python suite passes 8/8:

| Module | Tests | Scope |
| --- | ---: | --- |
| `test_prepare_workload` | 3 | Four-column compatibility, missing IDs, six-column ID equality and suffix aliases |
| `test_parquet_replay` | 2 | Nullable dictionary/plain pages, empty/short IDs, repeated values, prefix/small-group fallback, malformed sidecars and actual runner subprocesses |
| `test_run_real_bench` | 3 | Oracle identity/order/counts, four exact arms and original ordinal, paired-trial statistics |

The final full eight-test evidence is
[final-coverage-python.log](id-tail8/tests/final-coverage-python.log).
`final-integration.log` inside the archive runs only the first two modules
(5/5); it is not the evidence for all eight tests. The coverage trace log also
records an initially absent counts file, followed by successful test execution.
Changed-line coverage was subsequently collected and checked separately.

Native and Fil-C logs are exposed as
[final-native-ctest.log](id-tail8/tests/final-native-ctest.log) and
[ctest-fil.log](id-tail8/tests/ctest-fil.log). C++ diff lint passes; its
[final result](id-tail8/tests/final-cpp-lint.json) is preserved alongside them.

GCC gcov and Python trace cover **351/370 changed executable production lines
(94.9%)** in the ID implementation. Comments, declarations and CMake settings
are outside the denominator. Tests are reported separately. See
[coverage.json](id-tail8/coverage.json) for per-file denominators and uncovered
lines, and [code-review.md](id-tail8/code-review.md) for resolved review findings
and review limits.

The earlier baseline revision `bb9eb495d26b5b9ce750a6b86f3152133830a83d`
passes native 4/4, Fil-C 4/4 and explorer parity. Its adapter predates the
committed supported replay. Its archive preserves the adapter and build recipe.

## Controlled hash comparison

The full-versus-tail experiment links the identical FIDX static library and
replay C++ object. Only `log_id` and `device_id` pipeline literals in
`bench/workload.c` change. All other column descriptor/payload hashes and the
derived page-map hash match. The encoded per-column accounting reconciles the
column descriptors, tags, references and postings with the sidecar totals.

All **450 real records** and **192 synthetic records** match the exact oracle.
The synthetic experiment covers dictionary/plain encoding, null/empty/short
IDs, repeated IDs, suffix-sharing misses and fallback groups. Prefix cases
exist only as correctness checks; the measured real workload guard rejects
prefixes, conjunctions and non-ID terms. Alias checks assert zero full-hash
candidates versus two tail-eight candidates before full-value rechecking.

Three trials cover 25 source/scope combinations (three batches and 22 isolated
representatives). For the ID baseline, `25 * 3 * 4 = 300` records cover
scan/index and cold/warm. For the controlled comparison,
`25 * 3 * 6 = 450` records cover scan/full/tail and cold/warm.
The final validator rejects duplicates/missing arms and recomputes pooled
summaries. This report-only experiment has no changed production-line coverage
denominator.

## Timing boundaries

Runs use CPU 8 on Intel Xeon Platinum 8457C, native Release `-O3 -DNDEBUG`,
Arrow/Parquet 20 and GCC 8.3.0. Cold runs advise file eviction; warm runs reopen
without eviction. The shared host, default NUMA policy and unavailable governor
limit attribution. The scan arm runs first; the two index arms alternate in
the controlled comparison.

Timed replay includes fresh file opens, footer/metadata parsing, sidecar open,
page-map copying, lookup, compressed-page reads, whole selected-page decoding
and full-ID equality rechecking. Workload/oracle loading, eviction advice and
final digest verification are outside the timer. `parquet_bytes` counts
compressed data requests; footer counters are separate. `decoded_rows` counts
decoded row positions across columns, including nulls.

Pooled ratios sum participating sources within each paired trial, then take
the median ratio. Isolated cases select one deterministic representative per
source/category. These are representative costs, not workload-wide latency
percentiles. Batch replay shares page reads across independent point queries.
Build timings have one observation per source/arm. ID storage excludes shared
sidecar metadata and the page map. The six-column sidecar totals include them.
