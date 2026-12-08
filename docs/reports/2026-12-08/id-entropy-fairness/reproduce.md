---
doc_id: fidx-id-entropy-fairness-reproduction-2026-12-08
kind: runbook
status: archived
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on:
  - fidx-id-entropy-fairness-2026-12-08
supersedes: []
verified_by:
  - results.json
  - evidence.tar.gz
---

# Reproduce the two-column comparison and entropy census

Use the private corpus and matching CF/Tide artifacts listed in the
[original CF reproduction guide](../tide-bfi/reproduce.md). Its compiler,
static-provider, loader and exact-oracle requirements still apply.
The new evidence archive contains the measured ID-only replay sources;
use these frozen sources to reproduce this experiment.

Create an absolute scratch directory, extract `evidence.tar.gz` there,
and populate `native`, `provider/include`, `provider/lib`, `bundle/lib`
and `source` with the matching private providers. Copy the archived
`reproduction` files to the scratch root. Keep `bench/workload.c` and
the core library at the recorded base revision, and build the two workload
libraries with the two original ID literals versus `h(r)` exactly as in
the original guide. Update link-input hashes if rebuilding those archives.

Use the original guide's `fidx_cf` shell function with your absolute
scratch and dataset paths. It avoids the historical machine-path wrappers.
Build full and tail manifests with `--environment` and `--tools`.
For configuration, start from this report's `results.json` configuration,
remove `script_sha256`, set an allowed CPU, recreate or copy the private
synthetic fixture files, and run archived `configure.py` after both fresh
build receipts exist. Run full with `--environment-lock`,
`--build-receipt` and `--input`; the run receipt names the actual output
directory. Successful real and synthetic replay emits 600 and 208 records.

The new `FIDX_ID_COLUMNS_ONLY` definition in the frozen BFI translation
unit selects logical columns 4 and 5 for the included FIDX builder.
The standard native replay retains its ordinary all-column build.
Every FIDX build checks the actual opened file's member count.
Check all real and synthetic build records say `columns: 2`.

For the entropy census, use Python with PyArrow 20 and provide the preserved
dataset mount containing `data` and the three `point-*` directories:

```sh
export FIDX_DATASET=/absolute/private/preserved-id-corpus
export FIDX_HISTORY=/absolute/path/to/original/tide-bfi-report
export FIDX_PYTHON=/absolute/path/to/pyarrow20-venv/bin/python
"$FIDX_PYTHON" entropy.py > entropy.log 2>&1
```

`entropy.py` uses one row group at a time, includes empty non-null strings,
and exports only counts, lengths and entropy. Its full-value query counts
must reproduce the original workload's expected counts.

Build archived `pages.cc` with a matching Arrow 20 SDK, C++17, OpenSSL,
the pinned FIDX library and workload object. It includes the frozen common
replay source and records every actual page. Its interface is
`pages PARQUET WORKLOAD_DIR`; save one JSONL output as `pages-01.jsonl`,
`pages-02.jsonl` and `pages-03.jsonl`. Use a provider-compatible loader
when necessary.

The independent validator accepts the relocated dataset and historical
report via the two environment variables above. Put `run-campaign.json`
and both build receipts in the scratch root, with CF outputs mapped
under `state/workspaces/in-place`, then run:

```sh
python3 verify.py > verification.log 2>&1
```

Use Python 3.7 for bit-exact recomputation of the original campaign's
floating-point summaries; a newer Python can change summation rounding.
The measured scripts ran with the CF wrapper's Python 3.7.
Entropy itself used Python 3.13 and PyArrow 20.

The validator checks actual FIDX member names, sparse PMAP directories,
full/tail ID payload equality to history, byte-identical BFI3 files,
all oracle scopes and every deterministic historical candidate/read
counter. It reconciles all chunk page bytes and maps each representative's
exact positions to the required pages and dictionaries. This corpus has
full-hash representative candidates equal to exact matches; that equality
is checked before using the oracle as a page-work model.

`verified-results.json` is the validator output. Its raw CF result hash
must match `run-campaign.json`. A new corpus, provider, query mix or format
requires a new report; original payload/history equality checks intentionally
fail when those identities change.

`prepare.py` and `run_cf.sh` preserve the original machine paths as run
evidence; do not execute them on a relocated host. The explicit setup above
and the original guide's `fidx_cf` function replace those wrappers.
The private `source/` mount must retain the CF source identity from its
lock, even though the timed executable sources come from `/work`.
