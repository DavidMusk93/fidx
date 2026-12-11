# FIDX Benchmarks (TPC-H SF1 Parquet — `FIDX_VERSION = 1`)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → cold/warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -mpopcnt -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude bench/c_probe_bench.c build/libfidx.a -lm -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 1
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 1
```

## Measured Results (TPC-H SF1, 4 Indexed Columns + Embedded `PAGE_MAP`)

### 1. Storage, Build Throughput & Row-Group Skip Rate

| Table | Rows / Groups | Parquet (ZSTD) | Sidecar Size | EOF ID (`SHA-NI`) | Build Wall / Pure-C | RG Skip Rate |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | **8.60 MB (22.6%)** | 1.26 ms | 1.74 s / **1.24 s** | 62.32% |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | **31.60 MB (23.1%)** | 0.70 ms | 4.27 s / **3.24 s** | **98.85%** |

### 2. End-to-End Parquet Replay vs. Full Parquet Scan (`EXACT_MATCH` Oracle Parity)

| Table | Workload | Index Cold / Warm (µs) | E2E Full Scan (ms) | E2E FIDX (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 1,154.6 / **146.3 µs** | 100.62 | **0.20** | **491.8×** |
| `tpch.orders` | 1-hit (`o_orderkey`) | 1,190.9 / **151.6 µs** | 98.12 | **3.73** | **26.3×** |
| `tpch.orders` | Multi-hit | 1,467.2 / **172.4 µs** | 99.52 | **41.63** | **2.4×** |
| `tpch.lineitem` | 0-hit (Miss) | 2,737.8 / **786.5 µs** | 398.77 | **0.91** | **436.4×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 2,940.4 / **785.7 µs** | 453.13 | **9.26** | **48.9×** |
| `tpch.lineitem` | `AND` 2-col | 3,770.4 / **834.0 µs** | 705.80 | **9.49** | **74.4×** |
