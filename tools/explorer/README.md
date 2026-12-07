# FIDX Format Explorer

Serve the repository with `python3 -m http.server 8000` and open
`http://localhost:8000/tools/explorer/`. All decoding and tracing happens in
the browser. The site needs no npm install or build.

One real Parquet source has one sidecar containing its actual indexed
columns. The native benchmark uses `domain`, `url_uri`, `url_path`, and
`client_real_ip`. A sidecar stores hashes and candidate row IDs, not the
original column values. The inspector's column names describe index streams.

The earlier 241.77 MB size-test package included two additional aliases of
each of those four columns. Those aliases repeated the same data to test
large-file opening. They are not a production block or additional values.
Normal real-data examples contain four columns without `_copy` aliases.

The built-in sample uses synthetic keys. Its trace examples demonstrate an
inline match, a posting list, and a miss. Candidate rows always need the
original Parquet predicate check.

The block catalog is stored once per file. Its `FIDB` magic distinguishes a
multi-column sidecar from a standalone `FIDX` column. It locates the indexed
streams and optional Parquet page map, binds them to the same source snapshot,
and defines the scope of the file checksum. It is not a row-group wrapper.

New shared blocks store source identity and row counts once in the catalog.
V6 Bloom and bucket records use exactly 32 and 96 bytes. Unused bucket
slots remain hash-table capacity. Tiered buckets carry direct posting
references. Legacy occupancy stores or rebuilds ranks every 512 slots;
the explorer shows the checkpoint and bounded local popcount.

Row IDs start at zero in every row group. The inspector separates encoded
deltas from reconstructed matching rows. A first match can be greater than
zero; continuation frame bases stay relative to the same group.

Run `node tools/explorer/test_parser.mjs` to build a temporary C fixture
and verify native/JavaScript parity. The fixture and large-file test data
are testing resources; the browser does not require them at startup.
