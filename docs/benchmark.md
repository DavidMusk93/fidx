# FIDX Benchmarks (TPC-H SF1 Parquet — Dual 3-Wise Binary Fuse 62-Block Map)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → pure-C warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -std=c11 -Iinclude bench/c_probe_bench.c build/libfidx.a -lm -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 42
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 42
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3`, 1 core)

### 1. Storage Evolution (4 Indexed Columns + Embedded `PAGE_MAP`)

| Table | Rows / Groups | Parquet (ZSTD) | Initial v1 | SoA `TAGS`/`REFS` | Fuse + 16B Overflow | **Dual Binary Fuse (`FUSE1+FUSE2`)** | Total Storage Cut |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | 46.19 MB | 30.23 MB | 13.31 MB | **7.77 MB (20.4% of Parquet)** | **5.95× smaller** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | 202.76 MB | 108.37 MB | 51.29 MB | **25.17 MB (18.4% of Parquet)** | **8.06× smaller** |

*(On DST mixed-cardinality fixtures, file size dropped **5.95×**: `468,397 B` → `247,400 B` → `93,185 B` → **`78,705 B`**.)*

### 2. Pure-C Warm Cross-Group Probe (`fidx_probe_groups`, `mmap`, 3 loads + 2 XORs, 0 allocs)

| Table / Column | Groups | Total Miss (µs) | Per-Group Miss (ns) | Total Hit (µs) |
| --- | ---: | ---: | ---: | ---: |
| `tpch.orders.o_orderkey` | 23 | **0.306 µs** | **13.3 ns/group** | **0.307 µs** |
| `tpch.lineitem.l_orderkey` | 92 | **1.755 µs** | **19.1 ns/group** | **1.734 µs** |

### 3. End-to-End Parquet Replay vs. Full Parquet Scan (`EXACT_MATCH` Oracle Parity)

| Table | Workload | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 96.01 | 0.13 | **724.9×** |
| `tpch.orders` | 1-hit (`o_orderkey`) | 100.07 | 4.30 | **23.3×** |
| `tpch.lineitem` | 0-hit (Miss) | 400.81 | 0.33 | **1,209.4×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 439.95 | 5.93 | **74.2×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 634.04 | 5.89 | **107.7×** |
