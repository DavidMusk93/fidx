# FIDX Benchmarks (TPC-H SF1 Parquet — Dual 4-Wise Binary Fuse 60-Block Map)

Reproduce the TPC-H SF1 benchmark (DuckDB `dbgen(sf=1)` → ZSTD Parquet → standalone `.fidx` sidecar → pure-C warm probe + exact-parity Parquet replay):

```sh
make all test
python3 bench/tpch_bench.py --sf 1.0 --rg-size 65536 --work-dir /tmp/tpch_sf1 --lib build/libfidx.so
gcc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude bench/c_probe_bench.c build/libfidx.a -lm -o build/c_probe_bench
./build/c_probe_bench /tmp/tpch_sf1/orders.parquet /tmp/tpch_sf1/orders.fidx o_orderkey 1
./build/c_probe_bench /tmp/tpch_sf1/lineitem.parquet /tmp/tpch_sf1/lineitem.fidx l_orderkey 1
```

## Measured Results (TPC-H SF1, x86_64 Xeon E5-2697 v2, GCC 12 `-O3`, 1 core)

### 1. Storage & Build Evolution (4 Indexed Columns + Embedded `PAGE_MAP`)

| Table | Rows / Groups | Parquet (ZSTD) | Initial v1 | 4-Wise `14b/u32` (30-blk) | **4-Wise `14b/u64` (60-blk, fast build)** | Pure-C Build |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | 46.19 MB | 6.96 MB (18.3%) | **9.03 MB (23.7%, 5.12× vs. init)** | **0.89 s** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | 202.76 MB | 24.46 MB (17.9%) | **34.72 MB (25.4%, 5.84× vs. init)** | **2.61 s** (-15.8%) |

*(On DST mixed-cardinality fixtures, file size is **`64,581 B`**, **7.25× smaller** than the initial `468,397 B`.)*

### 2. Pure-C Warm Cross-Group Probe (`fidx_probe_groups`, `mmap`, 4 loads + 3 XORs, 0 allocs)

| Table / Column | Groups | Total Miss (µs) | Per-Group Miss (ns) | Total Hit (µs) |
| --- | ---: | ---: | ---: | ---: |
| `tpch.orders.o_orderkey` | 23 | **0.546 µs** | **23.7 ns/group** | **0.626 µs** |
| `tpch.lineitem.l_orderkey` | 92 | **2.134 µs** | **23.2 ns/group** | **2.154 µs** |

### 3. End-to-End Parquet Replay vs. Full Parquet Scan (`EXACT_MATCH` Oracle Parity)

| Table | Workload | E2E Full Scan p50 (ms) | E2E FIDX p50 (ms) | E2E Speedup |
| --- | --- | ---: | ---: | ---: |
| `tpch.orders` | 0-hit (Miss) | 93.26 | 0.12 | **798.9×** |
| `tpch.orders` | 1-hit (`o_orderkey`) | 98.72 | 3.84 | **25.7×** |
| `tpch.lineitem` | 0-hit (Miss) | 403.70 | 0.36 | **1,128.6×** |
| `tpch.lineitem` | Multi-hit (`l_orderkey`) | 448.11 | 4.88 | **91.8×** |
| `tpch.lineitem` | `AND` 2-col (`l_orderkey` ∧ `l_suppkey`) | 630.86 | 5.90 | **107.0×** |
