# FIDX Benchmarks (TPC-H SF1 Parquet — 1-OS-Page Branchless 64-Bit Ribbon, 62-Block)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → pure-C warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -mpopcnt -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude bench/c_probe_bench.c build/libfidx.a -lm -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 1
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 1
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3 -mpopcnt`, 1 core)

### 1. Storage & Cold-Miss Evolution (4 Indexed Columns + Embedded `PAGE_MAP`)

| Table | Rows / Groups | Parquet (ZSTD) | Initial v1 | 4-Wise Fuse (`14b/u64`) | **64-Bit Ribbon (`15b/u64`, Exact-62)** | Cold 0-Hit Delta |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | 46.19 MB | 9.03 MB (23.7%) | **8.71 MB (22.9%, 5.30× vs. init)** | **-24.2% faster** (`5.17 → 3.92 ms`) |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | 202.76 MB | 34.72 MB (25.4%) | **32.62 MB (23.9%, 6.22× vs. init)** | **-28.2% faster** (`6.16 → 4.42 ms`) |

### 2. Pure-C Warm Cross-Group Probe (`fidx_probe_groups`, `mmap`, 1 OS page, branchless `POPCNT`)

| Table / Column | Groups | Total Miss (µs) | Per-Group Miss (ns) | Total Hit (µs) |
| --- | ---: | ---: | ---: | ---: |
| `tpch.orders.o_orderkey` | 23 | **1.862 µs** | **81.0 ns/group** | **2.378 µs** |
| `tpch.lineitem.l_orderkey` | 92 | **5.120 µs** | **55.7 ns/group** | **4.990 µs** |

### 3. End-to-End Parquet Replay vs. Full Parquet Scan (`EXACT_MATCH` Oracle Parity)

| Table | Workload | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 98.21 | 0.14 | **699.7×** |
| `tpch.orders` | 1-hit (`o_orderkey`) | 95.64 | 3.75 | **25.5×** |
| `tpch.lineitem` | 0-hit (Miss) | 416.90 | 0.34 | **1,227.5×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 425.38 | 4.59 | **92.6×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 634.63 | 5.96 | **106.4×** |
