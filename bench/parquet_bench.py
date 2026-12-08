#!/usr/bin/env python3
"""Build four sidecars; compare candidate readers against a full Parquet scan."""

import argparse
from collections import Counter, deque
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import re
import resource
from shutil import copyfile
import struct
import sys
from time import perf_counter_ns, process_time_ns, thread_time_ns

import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

from fidx_ffi import EQ, HASHES, MIN_ROWS, PREFIX, Fidx, Term
from bloom import build_row_group_blooms, hash64, load_row_group_blooms

PIPELINES = {
    "domain": "h(r)",
    "url_uri": "h(sub(r,0,19))",
    "url_path": "h(sub(r,0,19))",
    "client_real_ip": "h(sub(r,-8,8))",
}
QUERY_COLUMNS = ("domain", "url_uri")
MANIFEST = "build.json"
BLOCK = "index.fidb"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(4 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def snapshot(path):
    st = path.stat()
    return [st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns]


def checked_fields(pf, names=PIPELINES):
    for name in names:
        indices = pf.schema_arrow.get_all_field_indices(name)
        if len(indices) != 1 or pf.schema_arrow.field(indices[0]).type not in (
            pa.string(), pa.binary(), pa.large_string(), pa.large_binary(),
        ):
            raise ValueError(f"{name}: expected one flat string or binary column")


def group_batches(pf, group, column):
    return (batch.column(0) for batch in pf.iter_batches(
        row_groups=[group], columns=[column], batch_size=65536, use_threads=False))


def encode_parallel(api, writer, pf, counts, column, workers):
    # Cap the queue so Arrow arrays, encoded groups and scratch do not
    # accumulate across all row groups. ctypes releases the GIL inside C.
    pending = deque()
    with ThreadPoolExecutor(max_workers=workers) as pool:
        remaining = iter(enumerate(counts))

        def submit():
            entry = next(remaining, None)
            if entry is None:
                return
            group, rows = entry
            job = (pool.submit(api.encode_group, writer, group, tuple(group_batches(pf, group, column)))
                   if rows >= MIN_ROWS else None)
            pending.append((group, rows, job))

        try:
            for _ in range(min(workers, len(counts))):
                submit()
            while pending:
                group, rows, job = pending.popleft()
                if job is None:
                    api.check(api.writer_skip(writer), "skip short group")
                else:
                    built = job.result()
                    try:
                        api.check(api.writer_append_group(writer, built), "append group")
                    finally:
                        api.built_group_free(built)
                    yield group, rows
                submit()
        finally:
            for _, _, job in pending:
                if job is not None and not job.cancel():
                    error = job.exception()
                    if error is None:
                        api.built_group_free(job.result())


def group_stats(api, writer, group, rows):
    stats = api.writer_group_stats(writer)
    return {"group": group, "rows": rows, **{key: getattr(stats, key) for key, _ in stats._fields_}}


def build_fidx(args, api, source, counts, column, pipeline, stack, writers):
    filename = args.sidecar_dir / f"{column}.fidx"
    groups = []
    start_wall, start_cpu = perf_counter_ns(), process_time_ns()
    writer = api.writer(filename, source, column, pipeline, args.seed, counts, args.hash, args.layout)
    with ExitStack() as column_stack:
        column_stack.callback(api.writer_close, writer)
        c_wall = None if args.workers > 1 else 0
        with pq.ParquetFile(args.parquet) as pf:
            if args.workers > 1:
                groups = [group_stats(api, writer, group, rows) for group, rows in
                          encode_parallel(api, writer, pf, counts, column, args.workers)]
            for group, rows in (enumerate(counts) if args.workers == 1 else ()):
                t = perf_counter_ns()
                if rows < MIN_ROWS:
                    api.check(api.writer_skip(writer), "skip short group")
                    c_wall += perf_counter_ns() - t
                    continue
                api.check(api.writer_begin(writer), "begin group")
                c_wall += perf_counter_ns() - t
                for array in group_batches(pf, group, column):
                    t = perf_counter_ns()
                    api.add_array(writer, array)
                    c_wall += perf_counter_ns() - t
                t = perf_counter_ns()
                api.check(api.writer_end(writer), "encode group")
                c_wall += perf_counter_ns() - t
                groups.append(group_stats(api, writer, group, rows))
        if args.pack_block:
            stack.enter_context(column_stack.pop_all())
            writers.append(writer)
        else:
            t = perf_counter_ns()
            api.check(api.writer_commit(writer), "commit sidecar")
            if c_wall is not None:
                c_wall += perf_counter_ns() - t
    return {"wall_ns": perf_counter_ns() - start_wall, "cpu_ns": process_time_ns() - start_cpu,
            "c_ingest_and_write_wall_ns": c_wall,
            "bytes": None if args.pack_block else filename.stat().st_size,
            "pipeline": pipeline, "hash": args.hash, "groups": groups}


def build_columns_single_pass(args, api, source, counts, pipelines, stack, writers):
    names = list(pipelines)
    paths = {name: args.sidecar_dir / f"{name}.fidx" for name in names}
    columns = {name: {"pipeline": pipelines[name], "hash": args.hash, "groups": [],
                      "c_ingest_and_write_wall_ns": 0, "c_ingest_and_write_cpu_ns": 0}
               for name in names}
    handles = {}
    with ExitStack() as owned, pq.ParquetFile(args.parquet) as pf:
        for name in names:
            handles[name] = api.writer(paths[name], source, name, pipelines[name], args.seed,
                                       counts, args.hash, args.layout)
            owned.callback(api.writer_close, handles[name])

        def measure(name, operation, *parameters):
            wall, cpu = perf_counter_ns(), thread_time_ns()
            operation(*parameters)
            columns[name]["c_ingest_and_write_wall_ns"] += perf_counter_ns() - wall
            columns[name]["c_ingest_and_write_cpu_ns"] += thread_time_ns() - cpu

        def add_column(name, arrays):
            handle = handles[name]
            for array in arrays:
                api.add_array(handle, array)

        def transition(name, operation, action):
            def call():
                api.check(operation(handles[name]), action)
            measure(name, call)

        def encode_column(name, batches):
            transition(name, api.writer_begin, "begin group")
            measure(name, add_column, name, (batch[name] for batch in batches))
            transition(name, api.writer_end, "encode group")

        workers = min(args.workers, len(names))
        with ExitStack() as jobs:
            pool = jobs.enter_context(ThreadPoolExecutor(max_workers=workers)) if workers > 1 else None
            for group, rows in enumerate(counts):
                if rows < MIN_ROWS:
                    for name in names:
                        transition(name, api.writer_skip, "skip short group")
                    continue
                batches = pf.iter_batches(row_groups=[group], columns=names, batch_size=65536,
                                          use_threads=False)
                if pool:
                    # At most one row group's Arrow buffers and one job per column.
                    shared = tuple(batches)
                    tuple(pool.map(lambda name: encode_column(name, shared), names))
                    del shared
                else:
                    for name in names:
                        transition(name, api.writer_begin, "begin group")
                    for batch in batches:
                        for name in names:
                            measure(name, api.add_array, handles[name], batch[name])
                    for name in names:
                        transition(name, api.writer_end, "encode group")
                for name in names:
                    columns[name]["groups"].append(group_stats(api, handles[name], group, rows))
        if args.pack_block:
            stack.enter_context(owned.pop_all())
            writers.extend(handles.values())
        else:
            for name in names:
                transition(name, api.writer_commit, "commit sidecar")
        for name in names:
            columns[name]["bytes"] = None if args.pack_block else paths[name].stat().st_size
    return columns


def build(args):
    args.sidecar_dir.mkdir(parents=True, exist_ok=False)
    api = Fidx(args.library)
    if args.build_pass == "legacy" and args.workers > 1 and not api.build_group:
        raise ValueError("this library cannot build groups in parallel")
    if args.pack_block and not api.block_commit:
        raise ValueError("this library cannot publish FIDB")
    before = snapshot(args.parquet)
    source = sha256(args.parquet)
    with pq.ParquetFile(args.parquet) as pf:
        checked_fields(pf)
        counts = [pf.metadata.row_group(g).num_rows for g in range(pf.num_row_groups)]
    pipelines = PIPELINES.copy()
    for declaration in args.pipeline:
        column, sep, transform = declaration.partition("=")
        if column not in pipelines or not sep:
            raise ValueError("use --pipeline COLUMN=TRANSFORM for one of the four indexed columns")
        pipelines[column] = transform
    t, cpu = perf_counter_ns(), process_time_ns()
    with ExitStack() as stack:
        writers = []
        if args.build_pass == "single":
            columns = build_columns_single_pass(args, api, bytes.fromhex(source), counts,
                                                pipelines, stack, writers)
        else:
            columns = {column: build_fidx(args, api, bytes.fromhex(source), counts, column,
                                         pipeline, stack, writers)
                       for column, pipeline in pipelines.items()}
        block = None
        if args.pack_block:
            pack_start = perf_counter_ns()
            path = args.sidecar_dir / BLOCK
            api.publish_block(path, writers)
            block = {"file": BLOCK, "bytes": path.stat().st_size,
                     "wall_ns": perf_counter_ns() - pack_start}
            with path.open("rb") as file:
                file.seek(48)
                for _ in columns:
                    _, size, name_size = struct.unpack("<QQI", file.read(20))
                    columns[file.read(name_size).decode()]["bytes"] = size
    elapsed, cpu_elapsed = perf_counter_ns() - t, process_time_ns() - cpu
    input_bytes = args.parquet.stat().st_size
    bloom = args.sidecar_dir / "domain-uri.bloom"
    if args.reuse_bloom_from:
        baseline = json.loads((args.reuse_bloom_from / MANIFEST).read_text())
        old_bloom = args.reuse_bloom_from / bloom.name
        if (baseline["parquet_sha256"] != source or baseline["group_rows"] != counts
                or baseline["bloom"]["target_fpr"] != args.bloom_fpr
                or baseline["files"][bloom.name] != sha256(old_bloom)):
            raise ValueError("reused Bloom filters must describe this snapshot and target FPR")
        copyfile(old_bloom, bloom)
        bloom_stats = {**baseline["bloom"], "reused": True}
    else:
        t, cpu = perf_counter_ns(), process_time_ns()
        build_row_group_blooms(args.parquet, bloom, fpr=args.bloom_fpr)
        bloom_stats = {"wall_ns": perf_counter_ns() - t, "cpu_ns": process_time_ns() - cpu,
                       "bytes": bloom.stat().st_size, "target_fpr": args.bloom_fpr}
    if snapshot(args.parquet) != before:
        raise RuntimeError("Parquet snapshot changed during build")
    result = {
        "schema": 1, "parquet_sha256": source, "parquet_stat": before,
        "group_rows": counts, "seed": args.seed, "hash": args.hash, "layout": args.layout,
        "columns": columns, "bloom": bloom_stats, "block": block, "workers": args.workers,
        "fidx_build_wall_ns": elapsed, "fidx_build_cpu_ns": cpu_elapsed,
        "fidx_build_pass": args.build_pass, "parquet_input_bytes": input_bytes,
        "fidx_build_parquet_gb_s": input_bytes / elapsed,
        "files": {p.name: sha256(p) for p in sorted(args.sidecar_dir.iterdir())},
    }
    temp = args.sidecar_dir / "build.tmp"
    temp.write_text(json.dumps(result, indent=2) + "\n")
    temp.replace(args.sidecar_dir / MANIFEST)
    return result


def load_queries(path, expected_sha256=None):
    data = path.read_bytes()
    if expected_sha256 is not None and hashlib.sha256(data).hexdigest() != expected_sha256:
        raise ValueError("query list differs from the benchmark manifest")
    raw = json.loads(data)
    if not isinstance(raw, list) or not raw:
        raise ValueError("queries must be a nonempty JSON list")

    def term(query, name):
        binary = name + "_hex"
        if isinstance(query.get(name), str) and binary not in query:
            return query[name].encode()
        if isinstance(query.get(binary), str) and name not in query:
            return bytes.fromhex(query[binary])
        raise ValueError(f"each query requires exactly one of {name} or {binary}")

    queries = []
    for q in raw:
        if not isinstance(q, dict):
            raise ValueError("each query must be a JSON object")
        op = q.get("uri_op", "eq")
        if op not in ("eq", "prefix"):
            raise ValueError("uri_op must be eq or prefix")
        queries.append((term(q, "domain"), term(q, "url_uri"), op == "prefix"))
    return queries


def result_digest(hits):
    result = hashlib.sha256()
    for query_id, rows in enumerate(hits):
        for group, row in rows:
            result.update(struct.pack("<III", query_id, group, row))
    return result.hexdigest()


def full_scan(path, queries):
    """Independent oracle: Arrow reads complete row groups, with no slot/Bloom/page decisions."""
    out = [[] for _ in queries]
    exact, prefixes = {}, {}
    for i, (domain, uri, prefix) in enumerate(queries):
        if prefix:
            prefixes.setdefault(domain, []).append((uri, i))
        else:
            exact.setdefault((domain, uri), []).append(i)
    with pq.ParquetFile(path) as pf:
        for g in range(pf.num_row_groups):
            first = 0
            for batch in pf.iter_batches(row_groups=[g], columns=list(QUERY_COLUMNS),
                                         use_threads=False, batch_size=65536):
                domains, uris = (batch[name].cast(pa.binary()).to_pylist()
                                 for name in QUERY_COLUMNS)
                for row, (domain, uri) in enumerate(zip(domains, uris), first):
                    if domain is None or uri is None:
                        continue
                    for i in exact.get((domain, uri), ()):
                        out[i].append((g, row))
                    for prefix, i in prefixes.get(domain, ()):
                        if uri.startswith(prefix):
                            out[i].append((g, row))
                first += len(batch)
    return out


def proc_storage_read():
    try:
        with open("/proc/self/io") as file:
            return int(next(line.split()[1] for line in file if line.startswith("read_bytes:")))
    except (OSError, StopIteration):
        return None


def cpu_iowait():
    own = resource.getrusage(resource.RUSAGE_SELF)
    return own.ru_inblock


def verify_artifacts(args):
    manifest = json.loads((args.sidecar_dir / MANIFEST).read_text())
    if manifest["schema"] != 1 or snapshot(args.parquet) != manifest["parquet_stat"]:
        raise ValueError("Parquet changed since build or build manifest is unsupported")
    if args.expected_parquet_sha256 and manifest["parquet_sha256"] != args.expected_parquet_sha256:
        raise ValueError("built Parquet snapshot differs from the benchmark manifest")
    if args.verify_source and sha256(args.parquet) != manifest["parquet_sha256"]:
        raise ValueError("Parquet SHA-256 differs from the indexed snapshot")
    for name, digest in manifest["files"].items():
        if Path(name).name != name or sha256(args.sidecar_dir / name) != digest:
            raise ValueError(f"sidecar does not match build manifest: {name}")
    return manifest


def evict(paths):
    if not hasattr(os, "posix_fadvise"):
        raise RuntimeError("cold replay needs POSIX_FADV_DONTNEED")
    for path in paths:
        with path.open("rb", buffering=0) as file:
            os.posix_fadvise(file.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)


def nearest_rank(samples, q):
    return sorted(samples)[max(0, math.ceil(q * len(samples)) - 1)]


def load_page_directory(path, digest, source):
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest:
        raise ValueError("page directory SHA-256 differs from the trusted build digest")
    directory = json.loads(raw)
    if directory["version"] != 1 or directory["parquet_sha256"] != source:
        raise ValueError("page directory belongs to another Parquet snapshot")
    return directory["locations"], len(raw)


def replay(args, strategy, manifest, queries):
    from parquet_pages import ParquetPages

    def new_counter():
        return {"candidate_rows": 0, "groups_rejected": 0, "groups_selective": 0,
                "groups_fallback": 0, "matched_rows": 0}

    start_wall, start_cpu = perf_counter_ns(), process_time_ns()
    start_read, block_io = proc_storage_read(), cpu_iowait()
    latency, hits, probes = [], [], []
    with ExitStack() as stack:
        pages = ParquetPages(args.parquet)
        stack.callback(pages.close)
        directory_bytes = 0
        if args.derived_pages and strategy == "fidx":
            locations, directory_bytes = load_page_directory(
                args.derived_pages, args.derived_pages_sha256, manifest["parquet_sha256"],
            )
            pages.load_locations(locations, QUERY_COLUMNS)
        sidecar_bytes, sidecar_group_reads = 0, 0
        if strategy == "bloom":
            bloom_path = args.sidecar_dir / "domain-uri.bloom"
            blooms = load_row_group_blooms(bloom_path)
            if len(blooms) != len(manifest["group_rows"]):
                raise RuntimeError("Bloom row group count differs from Parquet")
            sidecar_bytes = bloom_path.stat().st_size
        else:
            api = Fidx(args.library)
            readers = []
            source = bytes.fromhex(manifest["parquet_sha256"])
            block = None
            if args.fidx_block_index and api.block_open:
                block = api.block(args.fidx_block_index, source)
                stack.callback(api.block_close, block)
            for column in QUERY_COLUMNS:
                index = args.fidx_block_index or args.sidecar_dir / f"{column}.fidx"
                r = api.member(block, column) if block else api.reader(index, source, column)
                stack.callback(api.reader_close, r)
                if args.fidx_cache_bytes is not None:
                    api.reader_set_cache_bytes(r, args.fidx_cache_bytes)
                readers.append(r)
            scratch = (api.scratch(stack, max(manifest["group_rows"], default=0), len(QUERY_COLUMNS))
                       if api.and_into else None)
        setup_wall = perf_counter_ns() - start_wall
        for query in queries:
            t = perf_counter_ns()
            counter, found = new_counter(), []
            domain_key, uri_key, prefix = query
            if strategy == "fidx":
                terms = [Term(readers[0], EQ, domain_key, len(domain_key)),
                         Term(readers[1], PREFIX if prefix else EQ, uri_key, len(uri_key))]
                if args.fidx_uri_first and not prefix:
                    terms.reverse()
                terms = (Term * len(terms))(*terms)
            else:
                domain_hash = hash64(domain_key)
                uri_hash = None if prefix else hash64(uri_key)
            for group, row_count in enumerate(manifest["group_rows"]):
                candidates = None
                if strategy == "fidx":
                    candidates = api.candidates(group, row_count, terms, scratch)
                elif not blooms[group]["domain"].may_contain_hash(domain_hash) or (
                    uri_hash is not None and not blooms[group]["url_uri"].may_contain_hash(uri_hash)
                ):
                    candidates = []
                if candidates == []:
                    counter["groups_rejected"] += 1
                    continue
                if candidates is None:
                    counter["groups_fallback"] += 1
                    counter["candidate_rows"] += row_count
                else:
                    counter["groups_selective"] += 1
                    counter["candidate_rows"] += len(candidates)
                domain, uri = (pages.read_array(group, column, candidates) for column in QUERY_COLUMNS)
                domain_matches = pc.equal(domain, pa.scalar(domain_key, pa.binary()))
                uri_matches = (pc.starts_with(uri, pattern=uri_key) if prefix
                               else pc.equal(uri, pa.scalar(uri_key, pa.binary())))
                indices = pc.indices_nonzero(pc.and_kleene(domain_matches, uri_matches)).to_pylist()
                found.extend((group, i if candidates is None else candidates[i]) for i in indices)
            counter["matched_rows"] = len(found)
            hits.append(found)
            probes.append(counter)
            latency.append(perf_counter_ns() - t)
        if strategy == "fidx":
            stats = [api.reader_io_stats(r) for r in readers]
            sidecar_bytes = sum(stat.bytes_read for stat in stats)
            sidecar_group_reads = sum(stat.group_reads for stat in stats)
        data_pages = pages.data_pages
        data_bytes = pages.data_bytes
        parquet_io_ns = round(pages.io_seconds * 1e9)
        parquet_decode_ns = round(pages.decode_seconds * 1e9)
        parquet_aux_bytes = pages.io_bytes - data_bytes
        parquet_breakdown = {
            "parquet_dictionary_pages": pages.dictionary_pages,
            "parquet_dictionary_bytes": pages.dictionary_bytes,
            "parquet_offset_index_bytes": pages.index_bytes,
            "parquet_footer_bytes": pages.metadata_bytes,
            "parquet_other_bytes": pages.other_bytes,
            "page_selective_column_reads": pages.indexed_reads,
            "page_fallback_column_reads": pages.fallback_reads,
            "page_full_column_reads": pages.full_reads,
        }
    read = proc_storage_read()
    summary = {
        **{key: sum(p[key] for p in probes) for key in new_counter()},
        "data_pages": data_pages, "data_bytes": data_bytes,
        "parquet_aux_bytes": parquet_aux_bytes, "parquet_io_ns": parquet_io_ns,
        "parquet_decode_wall_ns": parquet_decode_ns, **parquet_breakdown,
        "sidecar_logical_bytes": sidecar_bytes, "wall_ns": perf_counter_ns() - start_wall,
        "sidecar_group_reads": sidecar_group_reads,
        "page_directory_logical_bytes": directory_bytes,
        "fidx_cache_bytes": args.fidx_cache_bytes,
        "setup_wall_ns": setup_wall, "cpu_ns": process_time_ns() - start_cpu,
        "kernel_storage_read_bytes": None if start_read is None or read is None else read - start_read,
        "block_input_operations": cpu_iowait() - block_io,
        "query_latency_ms": {label: nearest_rank(latency, fraction) / 1e6
                             for label, fraction in (("p50", .5), ("p95", .95),
                                                     ("p99", .99), ("p999", .999))},
        "result_digest": result_digest(hits),
        "probes": probes,
    }
    return summary, hits, latency


def run(args):
    manifest = verify_artifacts(args)
    if args.fidx_block_index is None and manifest.get("block"):
        args.fidx_block_index = args.sidecar_dir / BLOCK
    queries = load_queries(args.queries, args.expected_query_sha256)
    if args.auto_bench and (args.strategy == "both" or args.cache == "both"):
        raise ValueError("--auto-bench needs one strategy and one cache mode")
    expected = full_scan(args.parquet, queries) if not args.auto_bench else None
    caches = ("cold", "warm") if args.cache == "both" else (args.cache,)
    strategies = ("bloom", "fidx") if args.strategy == "both" else (args.strategy,)
    evict_paths = [args.parquet, *(args.sidecar_dir / name for name in manifest["files"])]
    if args.derived_pages:
        evict_paths.append(args.derived_pages)
    if args.fidx_block_index:
        evict_paths.append(args.fidx_block_index)
    samples, latencies = [], []
    for cache in caches:
        for rep in range(args.repeats):
            order = strategies if rep % 2 == 0 else strategies[::-1]
            for strategy in order:
                if cache == "cold":
                    evict(evict_paths)
                else:
                    replay(args, strategy, manifest, queries)  # OS cache warmup, fresh handles.
                summary, hits, latency = replay(args, strategy, manifest, queries)
                if expected is not None and hits != expected:
                    raise RuntimeError(f"{strategy}/{cache}: row IDs differ from full Parquet scan")
                if samples and summary["result_digest"] != samples[0]["result_digest"]:
                    raise RuntimeError("result digest changed across arms or repeats")
                summary.update(strategy=strategy, cache=cache, repeat=rep)
                samples.append(summary)
                latencies.extend(latency)
    if snapshot(args.parquet) != manifest["parquet_stat"]:
        raise RuntimeError("Parquet snapshot changed during replay")
    if args.auto_bench:
        numeric = ("candidate_rows", "groups_rejected", "groups_selective", "groups_fallback",
                   "matched_rows", "data_pages", "data_bytes", "parquet_aux_bytes", "parquet_io_ns",
                   "parquet_decode_wall_ns", "parquet_dictionary_bytes", "parquet_offset_index_bytes",
                   "page_selective_column_reads", "page_fallback_column_reads", "page_full_column_reads",
                   "sidecar_logical_bytes", "sidecar_group_reads", "page_directory_logical_bytes",
                   "wall_ns", "cpu_ns", "kernel_storage_read_bytes", "setup_wall_ns")
        metadata = {key: sum(s[key] for s in samples) for key in numeric
                    if all(s[key] is not None for s in samples)}
        return {"schema_version": 1, "operations": len(queries) * len(samples), "errors": 0,
                "result_digest": samples[0]["result_digest"],
                "latency_ms": {label: nearest_rank(latencies, fraction) / 1e6
                               for label, fraction in (("p50", .5), ("p95", .95),
                                                       ("p99", .99), ("p999", .999))},
                "debug_task_ms": metadata["wall_ns"] / 1e6,
                "metadata": metadata}
    return {"queries": len(queries), "oracle_rows": sum(map(len, expected)),
            "oracle_digest": result_digest(expected), "samples": samples}


def oracle(args):
    before = snapshot(args.parquet)
    queries = load_queries(args.queries)
    hits = full_scan(args.parquet, queries)
    if snapshot(args.parquet) != before:
        raise RuntimeError("Parquet snapshot changed during oracle scan")
    return {"queries": len(queries), "oracle_rows": sum(map(len, hits)),
            "oracle_digest": result_digest(hits), "hits_per_query": list(map(len, hits))}


def pages(args):
    from parquet_pages import ParquetPages

    manifest = json.loads((args.sidecar_dir / MANIFEST).read_text())
    before = snapshot(args.parquet)
    if before != manifest["parquet_stat"] or manifest["schema"] != 1:
        raise ValueError("Parquet differs from the built snapshot")
    wall, cpu = perf_counter_ns(), process_time_ns()
    with ParquetPages(args.parquet) as reader:
        locations = reader.record_locations(QUERY_COLUMNS)
        profile = {"version": 1, "parquet_sha256": manifest["parquet_sha256"],
                   "locations": locations}
        payload = json.dumps(profile, separators=(",", ":")).encode()
        read = reader.io_bytes
    if snapshot(args.parquet) != before:
        raise ValueError("Parquet snapshot changed during page-directory build")
    with args.page_directory.open("xb") as output:
        output.write(payload)
    return {"pages": sum(map(len, locations.values())), "bytes": len(payload),
            "sha256": hashlib.sha256(payload).hexdigest(),
            "read_bytes": read, "wall_ns": perf_counter_ns() - wall,
            "cpu_ns": process_time_ns() - cpu}


def profile(args):
    """Compare slice aliasing on the first N rows per group, before hashing."""
    functions = {
        "full": lambda x: x,
        "first19": lambda x: x[:19],
        "last8": lambda x: x[-8:],
    }
    all_groups = []
    with pq.ParquetFile(args.parquet) as pf:
        checked_fields(pf)
        for group in range(pf.num_row_groups):
            batch = next(pf.iter_batches(batch_size=args.sample_rows, row_groups=[group],
                                         columns=list(PIPELINES), use_threads=False), None)
            if batch is None:
                continue
            columns = {}
            for name in PIPELINES:
                values = [v for v in batch[name].cast(pa.binary()).to_pylist() if v is not None]
                result = {}
                for label, fn in functions.items():
                    counts = Counter(map(fn, values))
                    result[label] = {"distinct": len(counts), "max_frequency": max(counts.values(), default=0),
                                     "over_3pct_rows": sum(c for c in counts.values() if c * 100 > len(batch) * 3)}
                columns[name] = {"non_null": len(values), "transforms": result}
            all_groups.append({"group": group, "sampled_rows": len(batch), "columns": columns})
    return {"sample_rows_per_group": args.sample_rows, "groups": all_groups}


def positive(raw):
    value = int(raw)
    if value < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    for name, fn in (("build", build), ("run", run), ("profile", profile), ("oracle", oracle),
                     ("pages", pages)):
        cmd = sub.add_parser(name)
        cmd.add_argument("--parquet", type=Path, required=True)
        if name in ("build", "run", "pages"):
            cmd.add_argument("--sidecar-dir", type=Path, required=True)
        if name in ("build", "run"):
            cmd.add_argument("--library", type=Path, required=True)
        cmd.add_argument("--output", type=Path)
        cmd.set_defaults(fn=fn)
        if name == "build":
            cmd.add_argument("--seed", type=lambda s: int(s, 0), default=1729)
            cmd.add_argument("--hash", choices=HASHES, default="fnv-mix")
            cmd.add_argument("--layout", choices=("v2", "v3", "v4"), default="v2")
            cmd.add_argument("--build-pass", choices=("single", "legacy"), default="single",
                             help="read indexed columns together (default) or scan per column")
            cmd.add_argument("--pipeline", action="append", default=[])
            cmd.add_argument("--bloom-fpr", type=float, default=.01)
            cmd.add_argument("--reuse-bloom-from", type=Path)
            cmd.add_argument("--workers", type=positive, default=1, help="parallel group builders")
            cmd.add_argument("--pack-block", action="store_true", help="publish one FIDB package")
        elif name == "run":
            cmd.add_argument("--queries", type=Path, required=True)
            cmd.add_argument("--strategy", choices=("bloom", "fidx", "both"), default="both")
            cmd.add_argument("--cache", choices=("cold", "warm", "both"), default="both")
            cmd.add_argument("--repeats", type=positive, default=3)
            cmd.add_argument("--auto-bench", action="store_true")
            cmd.add_argument("--verify-source", action="store_true")
            cmd.add_argument("--expected-parquet-sha256", help=argparse.SUPPRESS)
            cmd.add_argument("--expected-query-sha256", help=argparse.SUPPRESS)
            cmd.add_argument("--fidx-cache-bytes", type=int,
                             help="per-reader cache budget; zero retains only the last group")
            cmd.add_argument("--fidx-uri-first", action="store_true",
                             help="probe URI equality before domain to test term short-circuiting")
            cmd.add_argument("--fidx-block-index", type=Path,
                             help="open queried columns from one packed FIDB file")
            cmd.add_argument("--derived-pages", type=Path,
                             help="optional verified page directory for the FIDX arm")
            cmd.add_argument("--derived-pages-sha256",
                             help="trusted SHA-256 from the page directory build receipt")
        elif name == "profile":
            cmd.add_argument("--sample-rows", type=positive, default=65536)
        elif name == "pages":
            cmd.add_argument("--page-directory", type=Path, required=True)
        else:
            cmd.add_argument("--queries", type=Path, required=True)
    args = parser.parse_args()
    if args.action == "build" and not 0 <= args.seed < 1 << 64:
        parser.error("--seed must fit uint64")
    if args.action == "build" and args.layout == "v2" and (
        args.workers > 1 or args.pack_block or args.hash == "xxh3"
    ):
        parser.error("--workers > 1, --pack-block and XXH3 require --layout v3 or v4")
    if args.action == "run" and args.fidx_cache_bytes is not None and (
        not 0 <= args.fidx_cache_bytes <= sys.maxsize
    ):
        parser.error("--fidx-cache-bytes is out of range")
    if args.action == "run" and (
        bool(args.derived_pages) != bool(args.derived_pages_sha256)
        or (args.derived_pages_sha256 and not re.fullmatch("[0-9a-f]{64}", args.derived_pages_sha256))
    ):
        parser.error("--derived-pages requires its trusted lowercase --derived-pages-sha256")
    result = args.fn(args)
    output = json.dumps(result, indent=None if getattr(args, "auto_bench", False) else 2) + "\n"
    if args.output:
        args.output.write_text(output)
    else:
        sys.stdout.write(output)


if __name__ == "__main__":
    main()
