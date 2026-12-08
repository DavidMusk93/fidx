# Four-column FIDX and BFI5 comparison

This bounded offline plugin generates complete FIDX and BFI5 version 2 files
for `domain`, `url_uri` (logical `uri`), `log_id`, and `device_id`. All FIDX
pipelines are `h(r)`. It compares both readers with an independent exact-byte
Parquet row oracle. No production block is modified.

```text
+---------------------------------------------------------+
| Offline four-column comparison                          |
| +-----------------------------------------------------+ |
| | Original Parquet chunks: four logical columns       | |
| +-----------------------------------------------------+ |
|                            |                            |
|                            v                            |
| +-----------------------------------------------------+ |
| | Decode once per arm: nullable original strings      | |
| +-----------------------------------------------------+ |
|             |                             |             |
|             v                             v             |
| +-------------------------+ +-------------------------+ |
| | FIDX h(r)               | | BFI5 adaptive payloads  | |
| | Row/page candidates     | | Row-group candidates    | |
| +-------------------------+ +-------------------------+ |
|             |                             |             |
|             \--------------|--------------/             |
|                            v                            |
| +-----------------------------------------------------+ |
| | Exact byte recheck against independent row oracle   | |
| +-----------------------------------------------------+ |
+---------------------------------------------------------+
```

`parquet_support.h` is the shared implementation of the existing FIDX native
replay, included into one translation unit. Keeping the same decoder and
recheck prevents decoder differences from becoming an index result. Generation
materializes one column of one row group at a time for both arms, retaining
nulls separately from empty strings. BFI revisits this vector for SBBF insertion.

`replay.cc` uses the native FringeDB writer, HLL, payload encoders, and pruning
reader. Its small visitor adapter mirrors the deployed builder's exact-set
abandonment thresholds and HLL-based 9-bit SBBF geometry. It does not invoke
the Velox `SealedBatch` builder. Generation measurements describe this offline
path, including decoding, materialization, index construction, and file writing.
They do not measure live ingestion, asynchronous finalization, or fsync.

Four-column coverage is explicit: adaptive EXACT_SET/SBBF structures remain
enabled, while table auto-disable and the finalizer's 1% file budget are absent.
This provides a same-column storage comparison. Production policies may instead
write NOT_BUILT descriptors and fail open; that is a different coverage result.

The `campaign` executable owns subprocess execution. Python is used only for
fixture/oracle authoring, manifest generation, and independent result analysis.
The campaign pins CPU 8, alternates arm order, and requires three real files
and two synthetic fixtures. Three generation trials and three filtering trials
are retained for each real file. Each query runs with eviction advice followed
by a same-process warm repeat; these names do not establish physical disk
coldness. The kernel's actual read counters are retained.

Prepare an external task directory, mounted as `/work`, containing these source
files, a native CF executable, `environment.lock.json`, `tools.lock.json`,
`input/`, `provider/`, `source/`, and `bundle-current/`. Supply a content-bound
`plugin.json` through `manifest.py`; use the ordinary CF in-place interface:

```bash
cmake-foundation in-place build \
  --manifest /work/plugin.json --bundle /work/bundle-current \
  --headers /work/provider/include --source /work/source \
  --environment-lock /work/environment.lock.json \
  --tools-lock /work/tools.lock.json --jobs 2

cmake-foundation in-place run \
  --manifest /work/plugin.json --bundle /work/bundle-current \
  --headers /work/provider/include --source /work/source \
  --environment-lock /work/environment.lock.json \
  --build-receipt /work/build.json --input /work/input
```

The manifest selects both `replay` and `campaign`; the build receipt must contain
both executables. The latter launches the sibling replay through the declared
bundle loader, using `argv[0]` to find it. An explicitly invoked ELF loader
changes `/proc/self/exe`, so that path is not the executable identity.

The provider exports matching Arrow/Parquet 8 headers and DSOs, fmt 9,
OpenSSL 1.1, FIDX's native static archive, and FringeDB's native common archive.
For this campaign, FringeDB is pinned to
`40547f42b157158fbe78597a7c032623e292e0e5`. Extract only
`bfi5_writer.cc.o` from its matching `libfringedb_v2.a` into
`libbfi5_writer.a`; CF's archive inclusion must not pull the unrelated V2 graph.
Use matching header anchors and the complete hermetic DSO closure. The manifest
binds every static archive hash and symbol. Never substitute host libraries.

`prepare_inputs.py` selects an observed value, a first-row-group frequent value,
and an absent value per column, then scans all row groups to establish exact
positions. Values selected from the first group need not be globally unique or
globally most frequent. The miss must be verified absent in the complete file
by its zero-row oracle. Synthetic fixtures additionally exercise empty strings,
nulls, shared suffixes, long URIs, dictionary/plain pages, adaptive mixed groups,
and FIDX's small-group fallback. Every nonempty synthetic value belongs to only
one logical column; the physical order is `device_id`, `log_id`, `domain`,
`url_uri`, so assuming logical ordinals are physical ordinals breaks positive
lookups. Empty bytes remain distinct from null.

Both fixed campaign IDs (`101` plain, `102` dictionary) have row-group sizes
`8192, 64, 64, 4096, 4096`. Each column has a positive lookup for the non-null
64-row group, including all 64 exact oracle rows. The two final groups have
4,096 distinct long URI keys. The below-budget group contains 1,039,835 distinct
bytes; including EXST's 8,740-byte serialization overhead, its payload is exactly
`1 MiB - 1`. The above-budget group has `1 MiB + 1` distinct bytes.
Their keys are at most 257 bytes, below both 512
bytes and this revision's `BW_MAX_KEY` (1 MiB). Present queries select the final
key in each boundary group; paired misses are absent from the complete file.
The native value-length gate runs before deduplication. An earlier fixture with
`1 MiB - 1` distinct bytes produced an oversized EXST payload: native finalization
could not promote it and emitted NOT_BUILT columns. That retained failed control
is separate from the forced four-column campaign. This safe below-budget fixture
keeps the encoded payload within the native promotion bound.

Key-free `synthetic_assertions.expected_bfi_structures` records the expected
builder payload per logical column and row group: `SBBF, EXACT_SET, EXACT_SET, EXACT_SET,
SBBF` (encodings `2, 1, 1, 1, 2`), plus observed distinct counts/bytes and physical
column order. `positive_group_matches` asserts the small-group and boundary
hits; every query includes complete-file `group_matches` and a row digest.
Native generation emits `adaptive_groups` for these selections. BFI5 then chooses
one encoding for a complete column: if any group needs SBBF, it converts that
column's exact groups to SBBF too. All four synthetic columns therefore have
final descriptor structure `2`. The analyzer checks both the builder choices
and finalized descriptors, and all readers must return
the oracle rows in both per-query and batched replay for both fixtures. This
detects byte-gate removal, early abandonment, false-negative small exact sets,
and lost FIDX fallback matches.

The dedicated `pyproject.toml` and `uv.lock` in this plugin pin PyArrow `20.0.0`
and NumPy `2.2.6` in the `authoring` dependency group for Python 3.12. They do not
modify or rebuild the core CF environment. Use the Python and uv binaries from
the content-bound tools object (`uv 0.13.3`, Python `3.12.15` for this campaign),
and keep the environment and cache outside the checkout:

```bash
export PYTHON=/path/to/locked-tools/venv/bin/python
export UV=/path/to/locked-tools/bin/uv
export AUTHORING=/path/to/cf/plugins/in-place/four-column-index
export UV_PROJECT_ENVIRONMENT=/authorized/authoring-venv
export UV_CACHE_DIR=/authorized/uv-cache
export UV_PYTHON_DOWNLOADS=never

"$UV" sync --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON"
"$UV" run --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON" \
  python -B "$AUTHORING/prepare_inputs.py" --parquet-root /authorized/parquet --output /work
"$UV" run --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON" \
  python -B /work/manifest.py
"$UV" run --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON" \
  python -B /work/analyze.py /work/run.json
```

For targeted authoring checks without accessing real data, use a separate output
directory. `--synthetic-only` emits only IDs `101/102`, so that directory is not
a complete five-dataset native campaign input. The host still needs full prepare
above before campaign acceptance:

```bash
"$UV" run --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON" \
  python -B "$AUTHORING/prepare_inputs.py" --synthetic-only --output /authorized/synthetic-check
export TMPDIR=/authorized/fixture-test-scratch
mkdir -p "$TMPDIR"
"$UV" run --project "$AUTHORING" --frozen --only-group authoring --python "$PYTHON" \
  python -B -m unittest discover -s "$AUTHORING" -p test_prepare_inputs.py -v
```

Publish only source and key-free summaries. Keep Parquet, literal values,
workload binaries, row oracles, sidecars, executables, and the DSO bundle in
authorized artifact storage. Full sidecar bytes include all four members,
descriptors, checksums, padding, and FIDX's page map.
