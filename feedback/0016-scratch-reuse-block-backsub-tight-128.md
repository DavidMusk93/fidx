# Feedback 0016: Reusable Build Scratch, Block-Level Back-Sub, and Tight 128-Bit Ribbon

Supersedes `0015` at the new `HEAD` commit on `main`. Wire format (`FIDX_VERSION = 1`), C API (`fidx_emit_ranges`), and `bench/parquet_replay.cc` are **100% unchanged** from `0015` (no adapter changes needed; just rebuild `libfidx` + sidecars).

## Fixes for `0015` Regressions

1. **Eliminated per-RG `mmap`/`munmap` kernel page faults during build (`src/internal.h`, `src/build.c`, `src/codec.c`):**
   - `fidx_col_writer` now owns reusable `fx_ribbon_scratch` (`rlo`, `rhi`, `rval`), `sort_tmp`, `kv1_buf`, and `kv2_buf` across all 49 RGs of a column (`memset` instead of `calloc`/`free` on every RG).
   - Added `prev_high_card` flag to skip the wasted 64 KB L1-4096 hash-table probe attempt on subsequent RGs of high-cardinality columns (`log_id`, `device_id`, `url_uri`).
2. **64-row block-level back-substitution (`src/codec.c`):**
   - Uses the exact shift identity `slo[j] == blocks[b * r_bits + j]` after 64 left-shifts (bit `63..0`), replacing 64 per-row `dst[j] |= (sol << bit)` memory RMWs with a single `memcpy(dst, slo, r_bits * 8)` per 64-row block (and `malloc` + zero guard block only instead of full `calloc`).
3. **Tighter 128-bit Smash-32 Ribbon overhead (`src/codec.c`):**
   - Tuned `ov = 1.020` (`<= 65k`) / `1.022` (`> 65k`) with `+1.5%` cohort cushion (`min_nb / 64`) and `<= 6.25%` sticky reuse (`min_nb / 16 + 16`), verified `368/368` `seed=1` convergence on TPC-H SF1 `lineitem.fidx` (`32.01 → 31.69 MB`, `orders` `8.79 → 8.66 MB`).

## Verification & Targets on Real Corpus (14,051,789 rows / 49 RGs / 4 cols)

- **Exactness:** `702/702` exact ordered-row & digest parity, `9/9` `fidx_verify_file`, `5/5` CTest.
- **Storage:** Total FIDX **`< 53.0 MB`** and **`<= 1.43×` BFI5** (down from `53.52 MB` / `1.443×` in `0015`).
- **Build time:** Complete build **`< 24.8 s`** (recovering the `0015` `25.54 s` build regression).
- **12/12 Sweep & Batch:** Preserve **12/12 cold** and **12/12 warm** wins over fresh BFI5 (`>= 3.65×` cold batch, `>= 4.45×` warm batch, 1-page `url_uri / sample_hit`, `device_id` cold miss `< 10 ms`).

## Decision & Verification Log

Measured `beb19c0d2a757910527ce03e17b1de4dd2822c86` on the matched
14,051,789-row, 49-group TLB corpus with fresh BFI5. Both hosts used
the same executable and input bytes. See the
[report](../docs/reports/2026-12-09/tight-ribbon128-vs-bfi5/report.md),
[repeat results](../docs/reports/2026-12-09/tight-ribbon128-vs-bfi5/results.json)
and [initial results](../docs/reports/2026-12-09/tight-ribbon128-vs-bfi5/results-local.json).

| Gate | Initial host | Quieter repeat host |
| --- | ---: | ---: |
| Exact rows/digests and native file checks | Pass: 702/702 and 9/9 | Pass: 702/702 and 9/9 |
| Storage `<53.0 MB` and `≤1.43×` BFI5 | Pass: 52.567 MB, 1.41762× | Pass: byte identical |
| Complete build `<24.8 s` | Miss: 32.076 s | Pass: 22.975 s |
| Cold / warm scenario wins | 12/12 / 11/12 | 10/12 / 11/12 |
| Cold batch ≥3.65× | Pass: 3.797× | Miss: 2.651× |
| Warm batch ≥4.45× | Pass: 4.524× | Pass: 4.469× |
| Device cold miss `<10 ms` at fp9 | Pass: 6.602 ms | Pass: 3.967 ms |
| Sparse URI hit | Pass: one page per file, 12,288 rows | Pass: one page per file, 12,288 rows |

The pinned build passed 5/5 CTest checks. Both hosts produced 119/196
interleaved layouts, down from 130/196 in 0015. The repeat lost cold
Q5 and Q9; warm Q2 lost on both hosts. The build improvement across
hosts used identical code; the change in platform and cold I/O
timing prevents attributing it to scratch reuse alone.
