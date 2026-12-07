# FIDX

FIDX is a C11 library that locates candidate rows inside immutable Parquet
row groups. It writes an approximate index alongside Parquet and stores no
original key bytes. The reader can use the candidates to skip data pages,
then evaluates the original predicate on the surviving rows.

An index can contain one column or all indexed columns in one block package.
The reader checks the expected snapshot identity and column, validates
postings, and does not narrow a query when it cannot obtain a safe list.
See the wire formats for [v1/v2](docs/format.md), [v3/v4](docs/format-v3.md)
and [v6/v7](docs/format-v6.md).

The [Format Explorer](tools/explorer/) opens local `.fidx` files, visualizes
their byte layout, and traces equality or eligible prefix lookups through
the index to an embedded Parquet page map. It supports standalone FIDX v1–v6,
shared FIDX v7 and legacy FIDB v1–v5. Load the built-in C-generated demo or choose your own file;
file bytes and query keys stay in your browser.

Serve the repository locally with `python3 -m http.server 8000`, then open
`http://localhost:8000/tools/explorer/`. The directory contains static HTML,
CSS, and ES modules and can be hosted directly on GitHub Pages. There is no
npm install or build step. Large files use bounded `Blob.slice` reads;
whole-file CRC32C verification is an optional separate action.

Trace results are candidate rows, and READ/SKIPPED ranges describe a page
plan without opening Parquet. PMAP v1 records column slots rather than
names: the explorer recognizes the native benchmark's four-column order
and single-column maps, and lets you select a slot for other maps.
All-group totals cover every group; detailed views show the first sixteen.
Row, frame, and page previews are bounded and label their full counts.

`node tools/explorer/test_parser.mjs` builds a temporary C oracle and checks
JavaScript parity. CTest runs the same test when Node 20 or later is present.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Use `-DCMAKE_C_COMPILER="$(command -v zig);cc"` for a Zig/LLVM build.
For Fil-C, use `-DCMAKE_C_COMPILER="$FIL_ROOT/bin/filcc"` and set
`-DCMAKE_C_COMPILER_ARG1="--filc-resource-dir=$FIL_ROOT"` for installations
that need an explicit resource directory. The default CTest cases exercise
four deterministic seeds. The production library has no third-party
dependencies.

To write a column member, call `fidx_writer_open_hash` with the sealed
Parquet block's 32-byte identity, column name, transform, and row-group
sizes. Feed values in physical row order; nulls consume a row position
but do not get a slot. For lookup, open the file against the same block
identity and exact column name. `fidx_and` combines usable lists; an
empty result rules out the group. On an unavailable result or a failed
open, use the normal Parquet read path. See [the public API](include/fidx.h)
for buffer ownership and error handling.

Open a packed file with `fidx_block_open` and share its mapping across
column readers. Keep the opened inode immutable and replace it atomically
when publishing a new index. For v3/v4, reserve `fidx_scratch` once and use
`fidx_lookup_into` or `fidx_and_into` to reuse the result memory. To test
one predicate across groups, prepare its hash once with `fidx_key_prepare`
and call `fidx_probe_groups`. Storage adapters can supply a mapped view or
batch range reads through `fidx_block_open_io`.

New writers use v2 and choose the smaller occupancy encoding per row group:
raw bitmap with rank checkpoints, or portable Roaring. To produce a v1 file,
call `fidx_writer_set_bitmap_mode` with `FIDX_BITMAP_RAW` before adding any
groups. Call `fidx_writer_use_v4` to pack filters and directory buckets
into CRC32C pages, or `fidx_writer_use_v3` for the previous tiered format.
Readers accept FIDX v1–v7 and legacy FIDB v1–v5. `FIDX_HASH_XXH3_64` selects v3 when opening
the writer; call `fidx_writer_use_v4` to override it. The tiered checksum
uses CPU instructions on supported x86-64 and AArch64 CPUs and
produces the same bytes on the scalar path.

For parallel v3/v4 builds, give each worker a group and its Arrow binary
batches via `fidx_build_group`. Append the results with
`fidx_writer_append_group` in physical group order. Call
`fidx_block_commit` with the completed column writers to publish one
block file without publishing individual sidecars. With
`fidx_writer_use_v6`, the block uses FIDX v7: one shared header and contiguous
column payloads. Explicit older writer modes retain their legacy FIDB layout.

To choose a key transform for your data, call `fidx_profile_pipelines`
with row byte views and the candidate DSLs supported by your queries. It
reports transform entropy, residual entropy, and candidate bucket sizes
before and after hashing. Its suggestion minimizes the mean equality bucket
size, then bytes hashed. Profile full groups for actual slot counts and
validate on held-out groups. Observed sample counts are not extrapolated.
If you link the static archive manually and use this API, add `-lm`.

When all desired column members have been written, package them without
rewriting their postings:

```sh
python bench/pack_block.py --source-sha256 "$PARQUET_SHA256" \
  --output block.fidx domain.fidx url_uri.fidx url_path.fidx client_real_ip.fidx
```

Give each column reader the same `block.fidx` path and its own column name.
The API also reads standalone column files.

Values use their original bytes. Equality is bytewise; a prefix is eligible
only when it covers the complete nonnegative slice used by the index.
Collisions and lossy transforms can add candidates, so every retained row
still needs the original predicate. Start with full-key hashing for equality
and measure aliasing before selecting shorter transforms.

The [synthetic benchmark instructions](docs/benchmark.md) compare full scan
parity, Parquet page reads, and candidate lookup strategies on generated data.

Architectural proposals, performance RFCs, and production findings live in
[feedback/](feedback/README.md). Contributors and coding agents can submit new
items using [feedback/TEMPLATE.md](feedback/TEMPLATE.md) and execute open items
against their recorded verification gates.
