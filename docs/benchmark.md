# FIDX Benchmarks (TPC-H SF1 Parquet — Dual 4-Wise Binary Fuse 30-Block Map)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → pure-C warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude bench/c_probe_bench.c build/libfidx.a -lm -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 1
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 1
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3`, 1 core)

### 1. Storage Evolution (4 Indexed Columns + Embedded `PAGE_MAP`)

| Table | Rows / Groups | Parquet (ZSTD) | Initial v1 | SoA `TAGS`/`REFS` | 3-Wise Dual Fuse (`u16/c16`) | **4-Wise Dual Fuse (`14b/u32`)** | Total Storage Cut |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | 46.19 MB | 30.23 MB | 7.77 MB (20.4%) | **6.96 MB (18.3% of Parquet)** | **6.64× smaller** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | 202.76 MB | 108.37 MB | 25.17 MB (18.4%) | **24.46 MB (17.9% of Parquet)** | **8.29× smaller** |

*(On DST mixed-cardinality fixtures, file size dropped **7.87×**: `468,397 B` → `247,400 B` → `93,185 B` → `78,705 B` → **`59,525 B`**.)*

### 2. Pure-C Warm Cross-Group Probe (`fidx_probe_groups`, `mmap`, 4 loads + 3 XORs, 0 allocs)

| Table / Column | Groups | Total Miss (µs) | Per-Group Miss (ns) | Total Hit (µs) |
| --- | ---: | ---: | ---: | ---: |
| `tpch.orders.o_orderkey` | 23 | **0.538 µs** | **23.4 ns/group** | **0.547 µs** |
| `tpch.lineitem.l_orderkey` | 92 | **2.292 µs** | **24.9 ns/group** | **2.307 µs** |

### 3. End-to-End Parquet Replay vs. Full Parquet Scan (`EXACT_MATCH` Oracle Parity)

| Table | Workload | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 89.27 | 0.14 | **616.0×** |
| `tpch.orders` | 1-hit (`o_orderkey`) | 101.22 | 3.97 | **25.5×** |
| `tpch.lineitem` | 0-hit (Miss) | 404.54 | 0.38 | **1,051.4×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 446.51 | 4.95 | **90.3×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 641.88 | 5.70 | **112.6×** |
