---
doc_id: fidx-benchmark-reports-2026-12-08
kind: reference
status: archived
authority: evidence
applies_to:
  - fidx-benchmarks
depends_on: []
supersedes: []
verified_by:
  - manifest.json
  - SHA256SUMS
---

# FIDX benchmark reports, 2026-12-08

This directory contains the measured reports, raw results, test evidence and
instructions needed to continue the work from a FIDX checkout. No Flowkit
harness is needed. The same bundle is retained in Flowkit at
`docs/reports/fidx/2026-12-08/`; its original `outputs/` reports also remain.

| Report | Source revision | Corpus and scope | Exact replay records |
| --- | --- | --- | ---: |
| [Current BFI5, four matched columns](bfi5-four-column/report.md) | CF `a308cb4604bd4b7e7c67848b4d48bb67eb5c51fa`; native FringeDB `40547f42` | 14,051,789 rows; four built columns; full-value `h(r)` | 1,312 |
| [Real baseline](real-baseline/report.md) | `bb9eb495d26b5b9ce750a6b86f3152133830a83d` | 14,132,412 rows; four columns; historical single predicates and conjunctions | 36 |
| [ID tail-eight](id-tail8/report.md) | `a18ba4a38746e454f316d98c96a6ebc74d3dca00` | 14,051,789 rows; 113 independent ID equality queries | 300 |
| [Full-ID versus tail-eight](id-hash-comparison/report.md) | Same ID revision and corpus | Same queries; only the two ID pipeline literals differ | 450, plus 192 synthetic |
| [FIDX versus actual Tide BFI3](tide-bfi/report.md) | FIDX benchmark adapter on this branch; Tide `40547f42b157158fbe78597a7c032623e292e0e5` | Same ID corpus and queries; fresh CF Arrow/Parquet 8 scan/full/tail/BFI arms | 600, plus 208 synthetic |
| [Two-column fairness and ID entropy](id-entropy-fairness/report.md) | ID-only benchmark adapter; same pinned Tide library | Both indexes build two columns; exact 98-chunk entropy/page census; fresh paired CF replay | 600, plus 208 synthetic |

The latest same-work comparison is [current BFI5 on four matched columns](bfi5-four-column/report.md). It uses the deployed BFI5 v2 implementation, four complete-value FIDX `h(r)` members and three paired generation/filter trials. The older reports remain historical evidence with their own corpus, query and coverage limits.

Its dedicated [BFI architecture](bfi5-four-column/architecture.md) and
[run details](bfi5-four-column/run-details.md) include native format and
fallback behavior, the exact trial matrix, failed controls, and standalone
sanitized [run evidence](bfi5-four-column/run-evidence/index.json).

On the controlled ID corpus, full hashing is 4.74x faster warm and 1.86x faster
cold for the measured one-hit log representatives. Device hit selections and
page reads are identical between pipelines. Full hashing rejects suffix-sharing
misses without Parquet data reads. Encoded tail-eight indexes are 0.021% larger
for log IDs and 0.068% larger for device IDs. These observations favor `h(r)` on
this corpus; the committed default at the measured revision still uses
`h(sub(r,-8,8))`. The experiment did not change that default.

Read [test details](test-details.md) for exact checks, coverage and sampling
limits, [reproduction](reproduce.md) to run from FIDX alone, and
[next iterations](next-iterations.md) for the continuation contract and actual
Tide BFI comparison. **For the historical ID-only workload, use the corrected two-column comparison:** full-ID FIDX
is 15.37x faster warm for sampled one-hit log representatives and 4.18x faster
for device representatives. Complete files use 215.817 MB for FIDX versus
70.255 MB for BFI. The historical six-column FIDX build is not an equal-work
storage/build baseline. BFI wins sampled device suffix-sharing misses.
Device entropy is lower (9.55 versus 18.11 bits within row groups); larger
pages and dictionary dependencies explain the measured device-hit work.
Read [fairness and entropy](id-entropy-fairness/report.md) and its
[reproduction guide](id-entropy-fairness/reproduce.md) before generalizing.
The private Tide SDK and corpus are required, but no Flowkit harness is needed.
The repository's generic Parquet split-block Bloom benchmark is a different
implementation.

Each report directory includes `results.json` and `evidence.tar.gz`. The ID
directory also exposes coverage, review and final test logs. Source hashes,
workload hashes, query ordinals and oracle digests are available without query
values. Private Parquet data, workload binaries, oracle row files and sidecars
are excluded; reproducing the exact corpus requires separately obtaining them.
Fresh local datasets can use the same preparation and replay path.

[manifest.json](manifest.json) identifies the original artifacts and measured
revisions. Results and evidence archives are copied byte for byte. The
full-versus-tail report's ASCII diagram was reformatted without changing its
measurements. The historical BFI reproduction guide also carries a frozen-source
warning; its original import hash remains in the manifest. Verify the bundle
with `sha256sum -c SHA256SUMS` from this
directory. FIDX and Flowkit copies use the same checksums.
