# FIDX Benchmarks (TPC-H SF1 Parquet)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → cold/warm index lookup & exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3`, 1 core)

### 1. Build & Storage Cost (4 Indexed Columns per Table + Embedded `PAGE_MAP`)

| Table | Rows / Groups | Parquet (ZSTD) | `.fidx` Sidecar | EOF ID Time | Build Wall / Pure-C | Row-Group Skip Rate |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` (`o_orderkey`, `o_custkey`, `o_clerk`, `o_orderdate`) | 1,500,000 / 23 | 38.12 MB | 46.19 MB | 104.46 ms (cold) | 1.35 s / 1.07 s | **86.05%** |
| `tpch.lineitem` (`l_orderkey`, `l_partkey`, `l_suppkey`, `l_shipdate`) | 6,001,215 / 92 | 136.73 MB | 202.76 MB | **0.80 ms** | 4.38 s / 3.49 s | **99.21%** |

### 2. Query Latency & End-to-End Parquet Speedup (Exact Full-Scan Oracle Parity)

| Table | Workload | Index Cold p50 (µs) | Index Warm p50 (µs) | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 3,520.5 | 62.8 | 91.48 | 0.12 | **777.9×** |
| `tpch.orders` | 1-hit (Inline `K=1`) | 3,523.6 | 63.8 | 97.46 | 4.40 | **22.1×** |
| `tpch.orders` | Multi-hit (`o_custkey`) | 3,996.5 | 82.6 | 92.56 | 35.45 | **2.6×** |
| `tpch.orders` | `AND` 2-col (`o_clerk` ∧ `o_orderdate`) | 9,814.9 | 105.3 | 165.17 | 6.31 | **26.2×** |
| `tpch.lineitem` | 0-hit (Miss) | 4,126.3 | 274.2 | 398.75 | 0.32 | **1,258.5×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 4,426.7 | 268.0 | 404.91 | 4.46 | **90.7×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 5,264.6 | 266.7 | 612.05 | 5.88 | **104.2×** |

Every query in both tables passed `EXACT_MATCH` parity against an independent full Parquet scan.
