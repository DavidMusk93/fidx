# FIDX

FIDX is a C11 library that locates candidate rows inside immutable Parquet
row groups. It writes an approximate index alongside Parquet and stores no
original key bytes. The reader can use the candidates to skip data pages,
then evaluates the original predicate on the surviving rows.

An index can contain one column or all indexed columns in one block package.
The reader checks the expected snapshot identity and column, validates
postings, and does not narrow a query when it cannot obtain a safe list.
See the [wire format](docs/format.md).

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
still needs the original predicate. Start with full-key XXH64 for equality
and measure aliasing before selecting shorter transforms.

The [synthetic benchmark instructions](docs/benchmark.md) compare full scan
parity, Parquet page reads, and candidate lookup strategies on generated data.
