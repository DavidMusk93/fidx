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
