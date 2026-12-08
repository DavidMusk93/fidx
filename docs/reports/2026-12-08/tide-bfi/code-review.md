---
doc_id: fidx-tide-bfi-review-2026-12-08
kind: reference
status: archived
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on:
  - fidx-tide-bfi-2026-12-08
supersedes: []
verified_by:
  - results.json
  - source-provenance.json
  - evidence.tar.gz
---

# Value

Make the actual Tide BFI3 comparison reproducible from the FIDX repository,
with raw measurements, exactness checks and provider identity attached.
Another agent can continue without the Flowkit harness.

# Root Cause

The earlier reports measured FIDX full-ID and tail-eight hashing with Arrow 20;
generic Parquet Bloom results did not supply an actual Tide denominator.
The Tide library requires its matching Arrow 8 fork. Reusing an older scan
time across these environments would confound the comparison.

```text
+------------------------------------------------------+
| Layer 1: [CF arms] --> [same ordered oracle]         |
+------------------------------------------------------+
                           |
                           v
+------------------------------------------------------+
| Layer 2: source, latency, reads and storage evidence |
+------------------------------------------------------+
```

# Fix

Add the BFI3 benchmark adapter and compile-time compatibility for the Tide
Arrow 8 fork. Reuse the existing exact native Parquet decoder, construct
BFI3 with original ID values, then recheck every selected group. Compile
full/tail workloads separately and share the same FIDX C library. Preserve
the common replay and transitive header hashes alongside the CF manifest.

# Boundary Cases

The adapter rejects non-ID terms, prefixes, conjunctions, invalid query
ordinals, incomplete BFI row-group coverage and a source/sidecar inode alias.
Synthetic fixtures check null, empty, short and repeated IDs, suffix-sharing
misses, small-group fallback and an all-null group. A missing candidate bitmap
falls back to the complete group set. A failed or incomplete BFI open aborts
this benchmark rather than reporting a successful measurement.

# Pitfalls or Review Notes

Manual source and evidence review checked selection scope, complete value
rechecking, digest/query ordinal preservation, timer boundaries, provider
compatibility and row/page versus row-group storage accounting.
The three `cpp-lint` blocking-I/O hints at BFI lines 64, 79 and 130 refer to
intentional synchronous index construction, magic inspection and candidate
chunk reads in a single-process benchmark. No service event loop is changed.
External Tide/Arrow API spellings and overrides remain intact.

The Arrow 8 recording overload accepts only sequential, unselected page
reads; it rejects a selection context rather than silently losing it.
BFI's bucket policy and sampled key distribution can produce expensive
false-positive groups. BFI is faster for sampled device suffix-sharing misses.
FIDX's six-column/page-map build and BFI's two-column build have different
scope. Cache eviction is advisory, the CPU host is shared, and local adapter
timings do not measure the complete production Tide planner.

Dedicated CE review/simplification skills are unavailable in this session;
manual diff review retained the shared decoder and found no need for another
abstraction. C++ lint is lexical and does not prove runtime correctness.

# Validation

Changed-line coverage: not applicable; no production line changed.
Only benchmark adapters and report evidence change. The earlier 94.9% library
implementation coverage is preserved as historical evidence.

The recorded CF campaign has 600 real and 208 synthetic exact row/count/digest
matches, with fresh scan/full/tail/BFI arms. Independent validation rechecks
all real scope signatures, pooled summaries, index hashes, unchanged non-ID
FIDX columns and the page-map bytes. Both CF build receipts and the run
receipt identify their actual artifacts. Source hashes match the files used
for those builds. Current Arrow 20 native CTest passes 5/5 and Python integration
passes 8/8. The three published Python preparation blocks and standalone
campaign also passed a separate 208-record synthetic reproduction smoke run.
These smoke records do not replace or extend the real timing corpus.
Both C++ adapter lint receipts
pass with the target clang-format configuration.

# Design Lesson

Compare selection mechanisms behind the same exact value decoder and matched
environment. Publish per-case costs and exceptions, then attach source
identity and portable instructions so later improvements have a defensible
baseline.
