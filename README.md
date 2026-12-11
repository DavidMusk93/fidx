# FIDX

FIDX is a zero-dependency C11 approximate row-index and selection-pushdown
sidecar library for immutable Parquet snapshots. One standalone `.fidx` file
indexes 1–1,024 columns plus an optional embedded Parquet `PAGE_MAP`, designed
to live on local NVMe/SSD while Parquet data stays cold on HDD or object
storage.

## Final Converged Architecture (`FIDX` v1)

- **Single final-stage wire format (`FIDX_VERSION = 1`)**: 64-byte header +
  dynamic section directory (`ROWS`, `COLUMNS`, `BUCKETS`, `BUMP`, `GLOBAL`,
  `RIBBON1`, `RIBBON2`, `PAGE_MAP`) + trailing `CRC32C`. Zero legacy
  compatibility, zero background threads, zero dynamic-array exports in the
  reader API.
- **Entropy-optimal 128-bit Smash-32 BuRR & Bit-Plane Striping**:
  - **Bumped Ribbon (`BuRR`)**: `1.022–1.024×` slots with seed-invariant start
    positions (`fx_mix64(h)`), solving `~99.9%` of groups in 1 pass (`seed=1`)
    while routing rare bumped keys to an exact `BUMP` section (`0` omissions).
  - **Progressive 256-Stripe `[FP | BLK]` Layout**: `RIBBON1` splits tiny RGs
    (`< 256` blocks) and small columns (`<= 256 KiB`) into a `12 KiB`
    `fidx_open()` prefix; larger columns use 256 proportional stripes with
    per-stripe `[FP | BLK]` separation so misses read only FP planes.
  - **Cardinality-Gated `GLOBAL` Ribbon**: Low-cardinality `blk_bits == 0`
    columns with cross-RG reuse are promoted to a single file-level `GLOBAL`
    Ribbon queried via a **3-block (`<= 624 B`) stack probe**.
  - **Exact Page Alignment (`BUCKETS` + `RIBBON2`)**: Delta+LEB128 `BUCKETS`
    align 63 buckets (`0..62`) 1:1 with Parquet data-page boundaries; multi-page
    keys route to `RIBBON2` (`4..64` bit-planes).
- **Zero-Hot-Path-Alloc Memory Architecture**:
  - **Persistent vs. Transient Domain Separation**: `fx_buf` outputs grow via
    `1.25×` page-aligned `realloc`, while all transient RG scratch (`entries`,
    `sort_tmp`, `kv1`/`kv2`, zero-provenance `rlo`-only Ribbon scratch) and
    Reader buffers run on an O(1) power-of-2 Buddy Allocator (`src/arena.c`).
- **Flexible External Integration & Hardware `SHA-NI`**:
  - **Trusted Catalog Mode**: `fidx_open(out, path, NULL, FIDX_OPEN_FAST)` skips
    redundant metadata verification (`0 µs` identity cost).
  - **Zero-Thrift Cold Mode**: `fidx_open_parquet()` hashes only the raw EOF
    tail via GCC 8-safe CPUID `SHA-NI` (`fidx_parquet_identity()`), bypassing
    Parquet Thrift parsing on 0-hit.
  - **Cardinality-Ordered Pushdown Plans**: `fidx_column_stats()`,
    `fidx_eval_and()`, and `fidx_eval_in()` automatically order predicates
    `[GLOBAL -> high-card -> low-card]` and emit exact intervals via
    `O(k1 + k2)` monotonic two-pointer intersection (`fidx_eval_emit_ranges()`).

See [docs/format.md](docs/format.md) and [include/fidx.h](include/fidx.h).

## Quick Start (Prebuilt Release or Source)

Download the prebuilt Linux `x86_64` bundle (`include/fidx.h`, `libfidx.a`, `libfidx.so`) from [GitHub Releases](https://github.com/DavidMusk93/fidx/releases/latest):

```sh
curl -sLO https://github.com/DavidMusk93/fidx/releases/download/v1.0.0/fidx-v1.0.0-linux-x86_64.tar.gz
tar -xzf fidx-v1.0.0-linux-x86_64.tar.gz
cc -O3 your_app.c -Ifidx-v1.0.0-linux-x86_64/include fidx-v1.0.0-linux-x86_64/lib/libfidx.a -lm
```

Or build from source:

```sh
make all test
```

Or with CMake:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Interactive Format Explorer

Open `tools/explorer/` via any static HTTP server (100% client-side, lazy
`Blob.slice` reads, built-in TPC-H demo):

```sh
python3 -m http.server 8000 -d tools/explorer
# Verify bit-exact JS/C parity:
node tools/explorer/test_parser.mjs
```

## TPC-H SF1 Benchmarks (`EXACT_MATCH` Oracle Parity)

Measured with `bench/tpch_bench.py` on DuckDB TPC-H SF1 ZSTD Parquet (4 indexed columns + embedded `PAGE_MAP` per table):

| Table | Rows / RGs | Parquet (ZSTD) | Sidecar Size | Build (Pure C) | RG Skip Rate | Workload | E2E Full Scan | E2E FIDX | Speedup |
| --- | ---: | ---: | ---: | ---: | ---: | --- | ---: | ---: | ---: |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | **8.60 MB (22.6%)** | 1.24 s | 62.32% | 0-hit (Miss) | 100.62 ms | **0.20 ms** | **491.8×** |
| `tpch.orders` | 1,500,000 / 23 | 38.12 MB | **8.60 MB (22.6%)** | 1.24 s | 62.32% | 1-hit (`o_orderkey`) | 98.12 ms | **3.73 ms** | **26.3×** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | **31.60 MB (23.1%)** | 3.24 s | 98.85% | 0-hit (Miss) | 398.77 ms | **0.91 ms** | **436.4×** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | **31.60 MB (23.1%)** | 3.24 s | 98.85% | Multi-hit (`l_orderkey`) | 453.13 ms | **9.26 ms** | **48.9×** |
| `tpch.lineitem` | 6,001,215 / 92 | 136.73 MB | **31.60 MB (23.1%)** | 3.24 s | 98.85% | `AND` 2-col | 705.80 ms | **9.49 ms** | **74.4×** |

See [docs/benchmark.md](docs/benchmark.md) for reproduction commands and [feedback/README.md](feedback/README.md) for architectural notes.
