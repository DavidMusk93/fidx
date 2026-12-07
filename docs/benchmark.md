# Reproduce a Parquet replay

Use Python 3.11+, PyArrow from `bench/requirements.txt`, and either the system
`libxxhash` or the Python `xxhash` package for the Bloom baseline. Create a
new output directory for each run.

```sh
python -m pip install -r bench/requirements.txt xxhash
work=$(mktemp -d)
lib="$PWD/build/libfidx.so"
python bench/fixture.py --parquet "$work/data.parquet" --queries "$work/queries.json" \
  --groups 8 --rows 65536 --seed 1729
python bench/parquet_bench.py build --parquet "$work/data.parquet" \
  --sidecar-dir "$work/index" --library "$lib" --hash xxh64
python bench/parquet_bench.py run --parquet "$work/data.parquet" \
  --sidecar-dir "$work/index" --library "$lib" --queries "$work/queries.json" \
  --repeats 3 --output "$work/replay.json"
python -m unittest discover -s bench -p 'test_*.py'
```

The harness evaluates the original predicate and compares ordered row
positions against an independent Parquet scan. It counts data pages and
logical bytes separately from OS storage reads. Cold runs give the OS a
file eviction hint; warm runs prime the OS cache before opening fresh
reader handles. These are local benchmark protocols.

For a parallel v3 build, add `--layout v3 --hash xxh3 --workers 4 --pack-block`.
The `run` command opens the resulting FIDB automatically. Omit
`--pack-block` for individual column files. `fidx_build_parquet_gb_s` uses
the input Parquet file size and wall time from reading the indexed columns
through publishing the index. It excludes snapshot hashing, Bloom build and
artifact hashing. Use `--reuse-bloom-from` with a prior build on the same
snapshot when comparing index builders.

Measure worker counts on the same machine with the same input and hash, one
build at a time. Use one core for the serial control and put all worker cores
in the process's CPU affinity. Compare `columns.*.cpu_ns` as well as throughput:
the worker queue, extra buffers and scheduling can cost more on small inputs.
The default is one worker.

For a byte comparison on two architectures, use the same seed and an empty
output directory with `fidx-dst 1592594996 OUT_DIR` on each. Compare the
`arch-*` column files and `arch.fidb` with `cmp` or SHA-256. Build again with
`-DCMAKE_C_FLAGS=-DFIDX_SCALAR_CRC` to check the scalar checksum path even
on CPUs with checksum instructions.

Use `--pipeline 'url_uri=h(r)' --pipeline 'url_path=h(r)'
--pipeline 'client_real_ip=h(r)'` on the build command to compare full
hashing with the example slices. The `profile` command reports distinctness
and frequencies without emitting original keys. The `pages` command can
derive a separate page directory for a sealed flat-column snapshot;
pass its recorded digest to `run --derived-pages-sha256` when using it.

The optional `-DFIDX_MICRO=ON` target compares modulo, bitmap/rank and
offset-checkpoint strategies. The optional `-DFIDX_ROARING_REAL=ON` target
requires CRoaring 4.3.12; it compares membership and rank on verified
column index files supplied by the caller. Neither target changes how the
production library is linked.
