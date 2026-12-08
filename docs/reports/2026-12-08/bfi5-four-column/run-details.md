---
doc_id: fidx-bfi5-run-details-2026-12-08
kind: reference
status: archived
authority: evidence
applies_to:
  - four-column-fidx-bfi5-comparison
depends_on: []
supersedes: []
verified_by:
  - run-evidence/run-accepted.json
  - run-evidence/verification.json
  - run-evidence/campaign.jsonl
  - run-evidence/checks-final.json
  - run-evidence/evidence-manifest.json
---

# Four-column BFI5 run details

The accepted campaign verified **1,312 records** from three authentic Parquet
files and two synthetic controls. All indexed arms match an independent
original-byte row oracle. The [report](report.md) contains the performance
tables; [architecture](architecture.md) explains the candidate and encoding
paths; [reproduction](reproduce.md) gives the locked build/run recipe.

## Exact revision and execution identity

| Identity | Recorded value |
| --- | --- |
| Measurement date | 2026-12-08 |
| CF source | `a308cb4604bd4b7e7c67848b4d48bb67eb5c51fa` |
| CF MR | [!124](https://code.byted.org/sunmingqiang/cmake-foundation/merge_requests/124), merged |
| CF resulting target | `072b2461d24a0c036a5e6f6011d6f4da5e5fc662` |
| Native FringeDB | `40547f42b157158fbe78597a7c032623e292e0e5` |
| Tide package observed | `1.1.0.8194` |
| Native replay dependencies | Matching Tide Arrow/Parquet 8, fmt 9, OpenSSL 1.1, FIDX and BFI5 static archives |
| Authoring dependencies | Python 3.12.15, uv 0.13.3, PyArrow 20.0.0, NumPy 2.2.6 |
| Execution | CF in-place, Release/GCC 8, hermetic loader and DSO closure; CPU 8 affinity |
| Container allowance | Two CPUs, 8 GiB, network disabled; shared host |
| Native build receipt duration | 16.426208838 s |
| Accepted CF run receipt duration | 812.019317127 s |
| Accepted steps | Replay smoke: 0.837211802 s; campaign: 807.689080869 s |

CF setup, smoke work, subprocess overhead and verification make the overall
run duration different from the sum of benchmark timers.
The exact [build](run-evidence/build-final.json) and
[run](run-evidence/run-accepted.json) receipts include commands, loader/provider
hashes, input locks, step status, artifact hashes and sizes. These are historical
measurement receipts, not a claim that a later FIDX documentation commit was
used by the earlier CF run.

## Corpus and trial matrix

All members are `domain`, physical `url_uri` (logical `uri`), `log_id` and
`device_id`; every FIDX pipeline is full-value `h(r)`.

| Source | Rows | Row groups | Equality queries | Trials |
| --- | ---: | ---: | ---: | ---: |
| `01` | 4,500,000 | 15 | 12 | 3 |
| `02` | 4,707,060 | 17 | 12 | 3 |
| `03` | 4,844,729 | 17 | 12 | 3 |
| `101`, plain synthetic | 16,512 | 5 | 48 | 1 |
| `102`, dictionary synthetic | 16,512 | 5 | 48 | 1 |

The real files retain original selected compressed chunk bytes at their
offsets and preserve the complete schema. They are sparse six-column
projections; both arms build only the same four members. Compressed indexed
chunks total 2,765,414,661 bytes. Complete-file storage includes format metadata,
padding and checksums; FIDX also includes its page map.

For each real file and column, authoring selects an observed value, a frequent
value from the first row group, and a verified absent value. These are 36
file-local representatives, not global uniqueness or latency percentiles.
Synthetic row-group sizes are `8192, 64, 64, 4096, 4096`. They cover
small-group fallback, null/empty distinctions, shuffled physical ordinals,
distinct column domains, and the encoded exact-size boundary.

| Records | Formula | Count |
| --- | --- | ---: |
| Real generation | 3 sources × 3 trials × 2 builders | 18 |
| Real filtering | 3 sources × 3 trials × (batch + 12 isolated queries) × 3 arms × 2 cache modes | 702 |
| Synthetic generation | 2 sources × 1 trial × 2 builders | 4 |
| Synthetic filtering | 2 sources × 1 trial × (batch + 48 isolated queries) × 3 arms × 2 cache modes | 588 |
| Accepted total | All four rows above | 1,312 |

Trials use zero-based ordinals. Build order alternates FIDX/BFI,
BFI/FIDX, FIDX/BFI. Filtering order alternates scan/FIDX/BFI,
BFI/FIDX/scan, scan/FIDX/BFI. Each arm invocation emits an eviction-advised
cold sample followed by a same-process warm reopen. Eviction advice is not
proof of physical storage coldness. Generation input cache state is not
normalized; repeated builds overwrite earlier sidecars, and final files are
independently replayed.

## Records and acceptance

The standalone [campaign.jsonl](run-evidence/campaign.jsonl) is byte-identical
to the sanitized archive member. Each line is an envelope with `source`,
`trial`, `arm`, `mode`, `query`, `synthetic` and nested `record`. A null
query means a batch; an integer means the original workload ordinal.

Build records retain elapsed time, compressed reads, decode/materialization
time, encoding time, complete sidecar length, and group/column counts.
BFI records additionally expose version, final `structures` and pre-finalizer
`adaptive_groups`. Filtering records retain cache mode, lookup/recheck time,
footer/data bytes, kernel read delta, candidates, decoded rows, fallback
groups and exact result digest. Native BFI read counters remain under
`read_stats`.

[`analyze.py`](code/analyze.py) rejects incomplete or duplicate
source/trial/arm/query/cache identities. It checks receipt success, all
required input hashes, artifact byte lengths and hashes, source manifests,
row-group coverage, exact digests, four built members and synthetic adaptive
and final structure assertions. The native
[verification marker](run-evidence/verification.json) is published only after
the campaign journal closes successfully.

Generation aggregates by summing sources within each paired trial and then
taking medians; BFI/FIDX ratios are 0.9432, 1.0090 and 0.9701. Filtering tables
divide separately pooled medians; paired ratios remain in
[results.json](results.json). The three generation ratios straddle one, so the
small median difference does not establish a general generation winner.

## Retained failed controls and review

The [negative-control log](run-evidence/run-v2.log) records the exact-size
failure: distinct bytes fit below 1 MiB, but EXST encoded overhead exceeds
the native promotion bound. The finalizer emits NOT_BUILT and the forced
four-column coverage assertion rejects that run. It contributes no accepted
timing samples.

The archive retains `inputs-oversized.json`, `inputs-initial.json`,
`results-initial.json` and `run-final-v2.err` for the failed or superseded
controls. Earlier setup attempts also remain documented in the frozen source
and review evidence. Their results are separate from the accepted matrix.
The corrected fixture uses 1,039,835 distinct bytes plus 8,740 encoded
overhead bytes, totaling `1 MiB - 1`; its above-budget neighbor uses
`1 MiB + 1` distinct bytes.

Seven review personas and independent validation retained eleven actionable
findings, all applied. The archive preserves `review.json`, `validator.json`,
the review narrative, and committed-source lint receipts. The timeout
proposal was rejected because CF owns deadlines and descendant cleanup; an
unsupported concurrent-journal claim was also rejected.

## Tests, coverage and CI

| Check | Historical accepted evidence |
| --- | --- |
| Python authoring/analyzer tests | 44 passed; [complete log](run-evidence/tests-safe.log) |
| Native campaign failure/publication tests | 27 passed, recorded in archive and frozen test source |
| Added executable lines | 1,565 / 1,696, or 92.3%; [coverage.json](coverage.json) |
| CF development oracle | 483 tests, 91% coverage; [development log](run-evidence/dev-check-final.log) |
| jparser | Both tested modes pass in the development oracle |
| CF pipeline | Native, development, in-place, frontend and jitkit jobs pass |
| Codebase checks | Nine terminal checks, succeeded or neutral; [exact-source checks](run-evidence/checks-final.json) |
| CF merge readback | [Merged source/target proof](run-evidence/merge-proof.json) |

Coverage is a separate O0 control; dependency/test lines are excluded,
campaign main is excluded under the test macro, and subprocess Python CLI
lines are not traced. Green tests do not establish complete path coverage.
The source snapshot retains all 15 frozen files and their original hashes.

## Evidence integrity and reproduction limits

[run-evidence/index.json](run-evidence/index.json) binds every standalone
receipt to the unchanged [evidence archive](evidence.tar.gz).
Its [evidence manifest](run-evidence/evidence-manifest.json) records original
and published hashes; sanitized copies can have different hashes from private
original receipts. Both [bundle checksums](SHA256SUMS) and the parent manifest
include the added pages and exposed evidence.

From this directory:

```bash
sha256sum -c SHA256SUMS
tar -tzf evidence.tar.gz
```

Follow the [reproduction guide](reproduce.md) and
[source README](code/README.md) to obtain private SDK/corpus artifacts and
rebuild the native pair. The offline schema reconstruction, forced coverage,
shared host, cache advice, representative selection and ordinary file-write
timer remain material limits. Host/process identifiers and literal Parquet
values remain in authorized private storage.
