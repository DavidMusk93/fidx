# FIDX

FIDX is a zero-dependency C11 approximate row-index library for immutable
Parquet snapshots. One standalone `.fidx` file holds 1–1,024 indexed columns
plus an optional embedded Parquet `PAGE_MAP`, designed to live isolated on
local NVMe/SSD while Parquet stays on HDD or object storage.

## Design (First Principles, Final-Stage Only)

- **Single dynamic-struct format (`FIDX` v1)**: 64-byte header + extensible
  section directory (`ROWS`, `COLUMNS`, `FILTERS`, `BUCKETS`, `POSTINGS`,
  `PAGE_MAP`) + single trailing hardware `CRC32C`. No legacy format baggage.
- **Zero-copy `mmap`, zero hot-path CRC, zero allocations per query**:
  `FIDX_OPEN_FAST` trusts immutable sidecars with structural bounds checks;
  `FIDX_OPEN_VERIFY` / `fidx_verify_file()` validates the whole-file `CRC32C`
  once on ingest/cache load.
- **3-Tier x86_64 Lookup**:
  - **Tier 0**: Contiguous 32-byte Split-Block Bloom filters (1 cache line/probe).
  - **Tier 1**: Contiguous 96-byte 16-slot buckets probed with AVX2 `VPCMPEQW`
    (SSE2 fallback), with unique `K == 1` row IDs **inlined directly in the
    bucket** (zero posting I/O).
  - **Tier 2**: Contiguous StreamVByte / 4-lane BP128 posting frames with
    cost-ordered frame-skipping + galloping `fidx_and_into`.
- **Single Hash (`XXH3-64`) & Fast EOF Parquet Identity (`< 1 ms`)**.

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
`Blob.slice` reads for 200 MB+ files, built-in TPC-H demo):

```sh
python3 -m http.server 8000 -d tools/explorer
# Verify bit-exact JS/C parity:
node tools/explorer/test_parser.mjs
```

## Benchmarks & Feedback

- TPC-H SF1 Parquet benchmarks and exact-parity results:
  [docs/benchmark.md](docs/benchmark.md) (`bench/tpch_bench.py`).
- Architectural RFCs and performance feedback log:
  [feedback/README.md](feedback/README.md).
