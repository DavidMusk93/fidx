# FIDX Feedback Mechanism

`feedback/` is a first-class, versioned inbox for architectural RFCs,
performance proposals, production findings, and API refinements. It is designed
so both maintainers and autonomous coding agents can submit, triage, execute,
and verify improvements directly in git without losing context.

## Lifecycle

```text
proposed ──> accepted ──> in_progress ──> verified ──> done
   │            │              │
   └──> rejected└──> deferred  └──> superseded
```

- **proposed**: Submitted with first-principles diagnosis, exact code targets,
  and objective verification gates.
- **accepted**: Approved for implementation; ready to be claimed by a human or
  coding agent.
- **in_progress**: Actively being implemented against a recorded baseline.
- **verified**: All acceptance gates and benchmarks pass; awaiting merge/tag.
- **done**: Landed on `main` with before/after measurements logged.
- **rejected / deferred / superseded**: Kept in git history for institutional
  memory; never delete closed feedback files.

## Submitting Feedback

1. Copy [TEMPLATE.md](TEMPLATE.md) to `feedback/NNNN-short-kebab-slug.md` using
   the next sequential 4-digit ID.
2. Ground every claim in exact file paths, line numbers, or benchmark evidence.
3. Prefer **final-stage, production-grade designs** over incremental workarounds.
4. Define objective **Acceptance & Verification Gates** (`ctest`, `fidx-micro`,
   `parquet_bench.py`, `perf stat`, fuzz/corruption tests).
5. Add a row to the [Index](#index) below.

## Executing Feedback (For Maintainers & Agents)

1. Pick the highest-priority `proposed` or `accepted` item.
2. Record baseline numbers (`ctest`, `fidx-micro`, `parquet_bench.py`) before
   editing code and update `status: in_progress`.
3. Implement stage-by-stage, keeping every commit green against existing tests.
4. Append measured before/after results and commit hashes to the item's
   `## Decision & Verification Log`, then set `status: done` (or `verified`).

## Index

| ID | Title | Priority | Area | Status |
| --- | --- | --- | --- | --- |
| [0001](0001-100x-performance-roadmap-v3.md) | 100x Performance Roadmap: Zero-Copy 3-Tier v3 Format, Fingerprints & Parallel Radix Build | P0 | wire-format, lookup, build, io, parquet | done |
| [0002](0002-compact-v3-and-native-bench.md) | Compact v3 Page-CRC Layout, Single-Pass Multi-Column Build & 25GB+ Native Benchmark | P0 | wire-format, lookup, build, bench, parquet | done |
| [0003](0003-ssd-sidecar-no-hot-crc-x86_64.md) | SSD-Isolated Single-File Sidecar with Embedded Page Map, Zero Hot-Path CRC & x86_64-Only SIMD | P0 | wire-format, lookup, io, parquet, bench | done |
| [0004](0004-format-explorer-fe.md) | Interactive Client-Side FIDX Format Explorer Frontend (sqlite-internals / page_explorer style) | P1 | wire-format, docs, tools | done |
| [0005](0005-dual-fuse-vs-bfi5-real-corpus.md) | Matched 4-Column Real-Corpus Re-Run: Dual Binary Fuse FIDX vs. Tide BFI5 v2 | P0 | wire-format, lookup, build, bench, parquet | done |
| [0006](0006-dual-fuse-v2-vs-bfi5-real-corpus.md) | Real-Corpus Re-Run: 4-Wise 14-Bit FUSE1 + Exact 30-Block u32 FUSE2 vs. Tide BFI5 v2 | P0 | wire-format, lookup, build, bench, parquet | done |
| [0007](0007-dual-fuse-v3-exact60-fast-build.md) | Real-Corpus Re-Run: Exact 60-Block u64 FUSE2 + Fast Single-Pass Build vs. Tide BFI5 v2 | P0 | wire-format, lookup, build, bench, parquet | done |
| [0008](0008-ribbon64-exact62-vs-bfi5.md) | Real-Corpus Re-Run: 1-OS-Page Branchless 64-Bit Ribbon (Exact-62) vs. Tide BFI5 v2 | P0 | wire-format, lookup, build, bench, parquet | done |
| [0009](0009-ribbon64-cold-madv-willneed.md) | Real-Corpus Re-Run: Single-Threaded POSIX_MADV_RANDOM + POSIX_MADV_WILLNEED Prefetch on Ribbon64 | P0 | io, lookup, bench, parquet | done |
| [0010](0010-entropy-blkbits-and-domain-fix.md) | Real-Corpus Re-Run: Entropy-Optimal Per-Group blk_bits Ribbon + Low-Cardinality domain Fix | P0 | wire-format, lookup, build, io, bench, parquet | done |
| [0011](0011-smash-early-abort-and-domain-parity.md) | Real-Corpus Re-Run: Smash-16 Cost-Weighted Ribbon + Early-Abort Reader + Domain Replay Parity | P0 | wire-format, lookup, build, io, bench, parquet | superseded |
| [0012](0012-exact-pages-interleaved-ribbon-l1-dedup.md) | Real-Corpus Re-Run: Exact Parquet Page Buckets + Band-Interleaved RIBBON1 + L1 Low-Cardinality Dedup | P0 | wire-format, lookup, build, io, bench, parquet | done |
| [0013](0013-unified-ranges-fp-tuning-sticky-cohorts.md) | Unified Range API, Cost-Weighted Fingerprints, and Sticky Cohort Interleaving | P0 | lookup, build, io, bench, parquet | done; two targets missed |
| [0014](0014-zero-overhead-refinement-and-cohort-tuning.md) | Zero-Overhead Equality Refinement & Wider Sticky Cohort Interleaving | P0 | lookup, build, bench, parquet | done |
| [0015](0015-128bit-ribbon-hot-in-r2.md) | 128-Bit Smash-32 Ribbon & Hot-in-RIBBON2 Channel Coding | P0 | wire-format, lookup, build, bench, parquet | done; storage caps missed |
| [0016](0016-scratch-reuse-block-backsub-tight-128.md) | Reusable Build Scratch, Block-Level Back-Sub, and Tight 128-Bit Ribbon | P0 | build, lookup, bench, parquet | done; host-specific timing gates missed |
| [0017](0017-proportional-stripe-interleaving-lazy-open.md) | 256-Stripe Proportional Interleaving, Lazy Column Open & Physical-Host Perf Audit | P0 | wire-format, lookup, build, bench, parquet | done; build and latency gates missed |
