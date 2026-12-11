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

## Build & Test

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

## Benchmarks & Reports

- **Converged Final Corpus Reports (14.05M rows vs Tide BFI5 v2, Xeon 8336C)**:
  - Domain-separated Buddy & Peak RSS (`502.11 MiB`, `22.53 s` build, `12/12`
    warm wins, `36/36` paired warm wins):
    [final-domain-separated-buddy-vs-bfi5](docs/reports/2026-12-11/final-domain-separated-buddy-vs-bfi5/report.md)
  - Zero-Thrift open (`10.58 µs` trusted / `57.6 µs` raw 0-hit) & pushdown
    plan parity (`980/980` groups, `0` omissions):
    [zero-thrift-and-pushdown-plan-vs-bfi5](docs/reports/2026-12-11/zero-thrift-and-pushdown-plan-vs-bfi5/report.md)
- TPC-H SF1 Parquet benchmarks: [docs/benchmark.md](docs/benchmark.md)
  (`bench/tpch_bench.py`).
- Architectural RFCs & feedback log: [feedback/README.md](feedback/README.md).
