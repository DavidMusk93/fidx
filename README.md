# FIDX

FIDX is a zero-dependency C11 approximate row-index library for immutable
Parquet snapshots. One standalone `.fidx` file holds 1–1,024 indexed columns
plus an optional embedded Parquet `PAGE_MAP`, designed to live isolated on
local NVMe/SSD while Parquet stays on HDD or object storage.

## Design (First Principles, Final-Stage Only)

- **Entropy-optimal zero-redundancy layout (`FIDX` v1)**: 64-byte header +
  dynamic section directory (`ROWS`, `COLUMNS`, `TAGS`, `REFS`, `POSTINGS`,
  `PAGE_MAP`) + single trailing hardware `CRC32C`. No redundant Bloom filter
  section and no legacy format baggage.
- **1-cache-line miss, 2-cache-line inline hit**:
  - **SoA `TAGS` (32 B / 16 × `u16` fp16, `0` = EMPTY sentinel)**: probed in 1
    AVX2 `VPCMPEQW` (SSE2 fallback); misses terminate inside the same 32 B cache
    line without touching `REFS` (**0.02% FPR**, 18.9–25.9 ns/group).
  - **Entropy-adaptive `REFS`**: `REF16` (2 B/slot) when `rows <= 65,536` and
    all keys are unique; `REF32` (4 B/slot) with `K == 1` inline rows otherwise.
  - **Compact `POSTINGS`**: 1-byte header + StreamVByte for short postings
    (`2 <= K < 128`), `0x80` + 16 B skip header + 4-lane BP128 for `K >= 128`.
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

- Real-data ID point reports, full-ID versus tail-eight comparison, test
  evidence and FIDX-only reproduction:
  [docs/reports/2026-12-08/README.md](docs/reports/2026-12-08/README.md).
- TPC-H SF1 Parquet benchmarks and exact-parity results:
  [docs/benchmark.md](docs/benchmark.md) (`bench/tpch_bench.py`).
- Architectural RFCs and performance feedback log:
  [feedback/README.md](feedback/README.md).
