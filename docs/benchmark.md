# FIDX Benchmarks (TPC-H SF1 Parquet, Entropy-Optimal SoA `TAGS`/`REFS`)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → pure-C warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -std=c11 -Iinclude bench/c_probe_bench.c build/libfidx.a -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 42
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 42
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3`, 1 core)

### 1. Build & Storage Cost (4 Indexed Columns + Embedded `PAGE_MAP`, Zero Bloom Redundancy)

| Table | Rows / Groups | Parquet (ZSTD) | Sidecar Before → After (SoA+REF16+1B SVB) | EOF ID | Pure-C Build | RG Skip Rate |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` (`o_orderkey`, `o_custkey`, `o_clerk`, `o_orderdate`) | 1,500,000 / 23 | 38.12 MB | 46.19 MB → **30.23 MB (-34.6%)** | 19.9 ms | **0.77 s** | **86.05%** |
| `tpch.lineitem` (`l_orderkey`, `l_partkey`, `l_suppkey`, `l_shipdate`) | 6,001,215 / 92 | 136.73 MB | 202.76 MB → **108.37 MB (-46.6%)** | **0.65 ms** | **2.95 s** | **99.21%** |

### 2. Pure-C Warm Cross-Group Probe (`fidx_probe_groups`, `mmap`, 0 allocs)

| Table / Column | Groups | Total Miss (µs) | Per-Group Miss (ns) | Total Hit (µs) |
| --- | ---: | ---: | ---: | ---: |
| `tpch.orders.o_orderkey` (`REF16`) | 23 | **0.434 µs** | **18.9 ns/group** | **0.525 µs** |
| `tpch.lineitem.l_orderkey` (1B SVB) | 92 | **2.383 µs** | **25.9 ns/group** | **2.931 µs** |

### 3. End-to-End Parquet Replay vs. Full Parquet Scan (Exact Oracle Parity)

| Table | Workload | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 84.23 | 0.13 | **639.8×** |
| `tpch.orders` | 1-hit (Inline `REF16`) | 94.84 | 4.11 | **23.1×** |
| `tpch.orders` | `AND` 2-col (`o_clerk` ∧ `o_orderdate`) | 156.28 | 5.72 | **27.3×** |
| `tpch.lineitem` | 0-hit (Miss) | 382.16 | 0.40 | **944.7×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 395.49 | 5.19 | **76.2×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 584.45 | 6.47 | **90.3×** |

Every query in both tables passed `EXACT_MATCH` parity against an independent full Parquet scan.

### 4. Empirical Threshold Sweep (`bench/threshold_sweep.py`, TPC-H SF1)

Verified selection pushdown crossover on `tpch.lineitem` (RG 10, `N = 65,536`, 4 cols, 64 pages/RG, full scan `7.083 ms`):

| Selectivity | Rows | Scattered Pages Hit | Est. Page-Skip (ms) | Arrow Take (ms) | Pushdown vs Scan |
| ---: | ---: | ---: | ---: | ---: | ---: |
| `0.010%` (`1/10000`) | 7 | 7 / 64 (10.9%) | 0.828 | 0.054 | **8.55× (PUSH)** |
| `0.050%` (`1/2000`) | 33 | 25 / 64 (39.1%) | 2.828 | 0.061 | **2.50× (PUSH)** |
| **`0.100%` (`1/1000`)** | **66** | **40 / 64 (62.5%)** | **4.498** | **0.072** | **1.57× (PUSH — cutoff)** |
| `0.200%` (`1/500`) | 131 | 54 / 64 (84.4%) | 6.056 | 0.080 | 1.17× (marginal) |
| `0.500%` (`1/200`) | 328 | 64 / 64 (100.0%) | 7.189 | 0.107 | **0.99× (SCAN)** |
| `3.000%` (`3/100`) | 1,966 | 64 / 64 (100.0%) | 7.298 | 0.216 | **0.97× (SCAN)** |

- **Pushdown cutoff (`1/1000`)**: Empirically confirmed — `0.10%` is the last clear win (`1.57×`, 62.5% pages hit); by `0.50%`, 100% of pages are hit and pushdown is strictly slower than sequential scan (`0.99×`).
- **Slot omit cutoff (`3/100`)**: On low-cardinality columns (`o_orderpriority` `D=5`, `l_shipmode` `D=7`), omits 100% of posting rows (`140.8 KB/group` saved, exact `row_count` preserved in `REF32`), while retaining 100% of postings on medium/high-cardinality columns (`l_shipdate`, `l_orderkey`).
- **Post-refactor regression check (`94309f8`)**: Zero regression — `tpch.lineitem` 0-hit `1,022.6×`, multi-hit `90.0×`, `AND` `97.9×`, pure-C warm miss `22.8–28.5 ns/group`, 100% `EXACT_MATCH`.

## Real TLB ID point queries (2026-12-08)

The native replay now uses the current FIDX API and supports six indexed
columns. `prepare_workload.py --with-ids` generates only single-term full-value
equality queries on `log_id` and `device_id`. Both use `h(sub(r,-8,8))`.
There are no conjunctions in this workload.

Three independently verified compressed snapshots contain 14,051,789 rows
and 49 row groups. There are 113 point queries and three paired trials:
300 full-scan/indexed, cold/warm records all match the exact ordered-row oracle.
Two expired original blocks were replaced with sealed December 5 23:00
blocks; this corpus differs from the earlier four-column corpus.

| Isolated case | Sources | Cold speedup | Warm speedup | Compressed bytes avoided |
| --- | ---: | ---: | ---: | ---: |
| `log_id` absent | 3 | 19.4x | 625.2x | 100.0% |
| `log_id` same suffix, absent full value | 3 | 15.7x | 87.3x | 99.1% |
| `log_id` one hit | 3 | 8.5x | 22.1x | 95.8% |
| `log_id` ten hits | 1 | 12.5x | 45.1x | 98.2% |
| `device_id` absent | 3 | 14.6x | 424.6x | 100.0% |
| `device_id` same suffix, absent full value | 3 | 9.5x | 26.4x | 96.7% |
| `device_id` one hit | 3 | 8.8x | 30.1x | 97.3% |
| `device_id` ten hits | 3 | 9.2x | 27.3x | 96.7% |

Each table row uses one deterministic representative per source/category.
Times are summed over participating sources within each trial before taking
the median paired ratio. Exact ten-hit log IDs were available only in the
first source's sample. These are representative timings, not query latency
percentiles.

Individual warm one-hit log queries take 2.05-24.66 ms (8.5-106.4x faster);
device queries take 4.54-5.92 ms (26.8-36.6x faster). A log one-hit query
returns 126 suffix candidates and decodes 472,032 row positions before
finding its one full-value match. Suffix sharing remains a material cost.

Batched independent point queries run 2.9x faster cold and 9.4x warm, with
91.2% fewer compressed data bytes. Row selection drives page pruning, but
selected pages are decoded in full. Ordinary misses read no Parquet data
pages; suffix-sharing misses require exact rechecking. No real query/group
required fallback.

The sidecars contain all six indexes: 368.42 MB total, including 125.35 KB
of page maps; build takes 6.57-6.59 s per source. Replay reads only the ID
columns. These build/storage figures are six-column costs. The host is
shared, CPU affinity is 8, NUMA policy is default, eviction is best effort,
and scan-before-index arm order is fixed. See [the reproduction guide](../bench/README.md)
for commands, counters and timing boundaries.
