# Feedback 0039 — All 3 Query-Engine Directions: Zero-Thrift Open (`fidx_open_parquet`) + Cardinality-Ordered Multi-Column `AND`/`IN` Plan (`fidx_eval_and`/`fidx_eval_in`) + Exact Monotonic 2-Pointer Range Intersection

## Summary of All 3 Implemented Directions (Zero Wire-Format Change, 100% Additive API)

1. **Direction 1 — Zero-Metadata-Overhead / Zero-Thrift Fast Entry & O(1) Column Cardinality Stats (`include/fidx.h`, `src/lookup.c`):**
   - `fidx_open(out, path, source == NULL, flags)`: when the external catalog / metadata cache already guarantees sidecar-to-Parquet binding, `source == NULL` skips redundant footer reading and identity hashing completely (`0 µs` metadata overhead!).
   - `fidx_open_parquet(out, sidecar_path, parquet_path, flags)`: for stateless cold reads without a metadata cache, computes hardware `SHA-NI` `fidx_parquet_identity()` directly from raw EOF tail bytes (**zero Arrow Thrift `FileMetaData` parsing!**) and opens the sidecar in one call, enabling 0-hit bypass of external Parquet metadata parsing (`~370 µs -> ~40 µs`).
   - `fidx_column_stats(file, column, out)`: O(1) lookup from the `12 KiB` `fidx_open()` prefix returning `distinct_est` (derived from `r1.nblocks`), `avg_blk_bits`, `is_global`, and `striped` for external optimizers / lazy column loaders.
2. **Direction 2 — Multi-Column Cardinality/Cost-Ordered Pushdown Plan (`fidx_eval_and`, `fidx_eval_in`, upgraded `fidx_and_blocks`):**
   - `fidx_eval_and(file, preds, n, &plan, &surviving_groups)`:
     - Automatically reorders predicates into optimal execution order: **`[GLOBAL 1-probe (624 B) -> descending distinct_est (high-card -> low-card)]`**.
     - Lazily opens columns only if `surviving_groups > 0` and short-circuits across ALL row groups (e.g. `domain` miss never opens `url_uri` / `log_id`; Tier 2 stripe window is restricted strictly to surviving RGs).
     - Buddy-backed zero glibc `malloc`, zero dynamic-array exports.
   - `fidx_eval_in(file, col, pred, keys, key_sizes, m, &plan, &surviving_groups)`:
     - Single-column multi-key `OR / IN` with proportional-stripe key sorting for cache locality and early full-RG (`FX_ALL_BLOCKS`) short-circuit.
   - Upgraded `fidx_and_blocks()` to also sort terms by `[GLOBAL -> high-card -> low-card]`.
3. **Direction 3 — Exact Monotonic Two-Pointer Row-Range Intersection (`fidx_eval_emit_ranges`):**
   - Keeps each column's native exact Parquet page mask instead of degrading to uniform 63-block `canonical63`.
   - Decodes strictly increasing `[start_row, end_row)` intervals on the stack (`<= 63` entries, zero alloc) and intersects them in **O(k1 + k2) monotonic two-pointer merge**, pruning disjoint pages in the same RG to `alive = 0` and preserving 100% exact Parquet page boundaries!

## Verification Protocol (Real Corpus vs Tide BFI5 v2)

- **Compiler:** Pure **GCC 8.3** (`-Werror`, zero warnings — no Clang fallback, no source edits).
- **Adapter:** Stock single-read adapter for scored 12-query sweep (plus supplemental verification of `fidx_open_parquet()`, `fidx_column_stats()`, `fidx_eval_and()` on `domain + url_uri`, and `fidx_eval_in()`).
- **Report path:** `docs/reports/2026-12-11/zero-thrift-and-pushdown-plan-vs-bfi5/report.md`

### Acceptance Gates

| Metric | Target |
| --- | --- |
| Pure GCC 8.3 `make clean && make test && make build/libfidx.so` | **PASS** (4/4 DST seeds including `fidx_eval_and`/`fidx_eval_in`/`fidx_column_stats`, 0 warnings) |
| Pure GCC 8.3 CMake + CTest (`5/5`) | **PASS** (`5/5`) |
| Exact ordered-row & digest parity | **702 / 702** (`100%`) |
| `fidx_verify()` / Explorer parity / BUMP omissions | **9/9**, **588/588**, **0 omissions** |
| Total sidecar storage | **`51,568,530 B`** (9/9 byte-identical to `0033–0038`) |
| **Max Peak RSS (`ru_maxrss`)** (from `0038` phase-scoped Buddy) | **`<= 515.0 MiB`** |
| Fresh build wall time | **`<= 22.85 s`** |
| Cold Batch / Warm Batch | **`>= 2.80x`** / **`>= 4.48x`** |
| Warm scenarios (`Q0..Q11`) | **12/12 median wins** (**`36/36` paired wins**, Warm `Q2 <= 0.380 ms`) |
| Supplemental Dir 1–3 checks on real corpus | `fidx_open_parquet()` zero-Thrift 0-hit latency, `fidx_column_stats()` ordering (`log_id > url_uri > device_id > domain`), `fidx_eval_and()` exact 2-pointer parity on `domain + url_uri`, `fidx_eval_in()` parity |
