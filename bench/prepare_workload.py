#!/usr/bin/env python3
"""Export private benchmark inputs from one flat Arrow/Parquet snapshot."""

import argparse
from collections import defaultdict
from contextlib import ExitStack
import json
import os
from pathlib import Path
import random
import struct

import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

from fidx_ffi import EQ, MIN_ROWS
from parquet_bench import PIPELINES, checked_fields, result_digest, sha256, snapshot

NAMES = list(PIPELINES)
# Start with URI (usually highly selective), then add domain, path and IP.
ORDERS = ((1,), (0, 1), (0, 1, 2), (0, 1, 2, 3))
ID_NAMES = ("log_id", "device_id")
ID_ORDERS = ((4,), (5,))


def write_array(file, array):
    if array.offset:
        array = pa.concat_arrays([array])
    width = 8 if pa.types.is_large_binary(array.type) else 4
    validity, offsets, values = array.buffers()
    offsets_size = (len(array) + 1) * width
    values_size = int.from_bytes(memoryview(offsets)[offsets_size - width:offsets_size], "little")
    valid_size = (len(array) + 7) // 8 if validity else 0
    file.write(struct.pack("<4I", len(array), width, values_size, valid_size))
    file.write(memoryview(offsets)[:offsets_size])
    if values_size:
        file.write(memoryview(values)[:values_size])
    if valid_size:
        file.write(memoryview(validity)[:valid_size])


def make_workload(parquet, output, expected_source, per_class, export_buffers, with_ids=False):
    names = NAMES + list(ID_NAMES) if with_ids else NAMES
    orders = ID_ORDERS if with_ids else ORDERS
    anchors = [1 if 1 in order else order[0] for order in orders]
    before = snapshot(parquet)
    source = sha256(parquet)
    if expected_source and expected_source != source:
        raise ValueError("Parquet snapshot differs from expected SHA-256")
    output.mkdir(mode=0o700)
    with ExitStack() as stack:
        pf = stack.enter_context(pq.ParquetFile(parquet))
        checked_fields(pf, names)
        counts = [pf.metadata.row_group(g).num_rows for g in range(pf.num_row_groups)]
        sample = next(pf.iter_batches(columns=names, batch_size=65536, use_threads=False))
        sample_order = random.Random(1729).sample(range(len(sample)), min(4096, len(sample)))
        picked = pc.take(sample, pa.array(sample_order)).columns
        keys = list(zip(*(column.cast(pa.binary()).to_pylist() for column in picked)))
        sample_keys = [{tuple(key[c] for c in order) for key in keys
                        if all(key[c] is not None for c in order)} for order in orders]
        # Positive candidates and deterministic absent keys use the same count pass.
        absent, aliases = {}, {}
        for i, order in enumerate(orders):
            if len(order) != 1:
                continue
            absent[i] = [(f"fidx-bench-absent-{j:04x}-{source[:16]}".encode(),)
                         for j in range(per_class)]
            if order[0] >= len(NAMES):
                # These full values are absent but intentionally hash the same
                # eight-byte suffix as sampled present values.
                witnesses = sorted(key[0] for key in sample_keys[i] if len(key[0]) >= 8)
                aliases[i] = [(b"fidx-bench-alias-" + key[-8:],)
                              for key in witnesses[:per_class]]
                sample_keys[i].update(aliases[i])
            sample_keys[i].update(absent[i])
        anchor_keys = defaultdict(set)
        for order, anchor, candidates in zip(orders, anchors, sample_keys):
            anchor_keys[anchor].update(key[order.index(anchor)] for key in candidates)
        anchor_sets = {column: pa.array(sorted(values), type=pa.binary())
                       for column, values in anchor_keys.items()}
        matches = [defaultdict(list) for _ in orders]
        seen = [defaultdict(int) for _ in orders]
        files = []
        if export_buffers:
            for name in names:
                file = stack.enter_context((output / f"{name}.buffers").open("xb"))
                file.write(b"FBB1")
                files.append(file)
        for g, count in enumerate(counts):
            start = 0
            for batch in pf.iter_batches(row_groups=[g], columns=names, batch_size=65536,
                                         use_threads=False):
                arrays = [batch[name].cast(
                    pa.large_binary() if pa.types.is_large_string(batch[name].type)
                    or pa.types.is_large_binary(batch[name].type) else pa.binary()) for name in names]
                if count >= MIN_ROWS:
                    for file, array in zip(files, arrays):
                        write_array(file, array)
                mask = None
                for column, value_set in anchor_sets.items():
                    selected = pc.fill_null(pc.is_in(arrays[column].cast(pa.binary()),
                                                     value_set=value_set), False)
                    mask = selected if mask is None else pc.or_(mask, selected)
                passing = pc.indices_nonzero(mask)
                if len(passing):
                    values = [pc.take(array, passing).to_pylist() for array in arrays]
                    for row, value in zip(passing.to_pylist(), zip(*values)):
                        for i, order in enumerate(orders):
                            key = tuple(value[c] for c in order)
                            if key in sample_keys[i]:
                                seen[i][key] += 1
                                # Keep positions only for the selective workload.
                                if seen[i][key] <= 11:
                                    matches[i][key].append((g, start + row))
                start += len(batch)
            if start != count:
                raise ValueError("row group changed while reading")
    if before != snapshot(parquet):
        raise ValueError("Parquet snapshot changed while exporting workload")
    queries, hits, cases = [], [], []

    def add(i, key, kind):
        queries.append(tuple(zip(orders[i], key)))
        hits.append(matches[i][key])
        cases.append({"query": len(queries) - 1, "kind": kind,
                      "columns": [names[c] for c in orders[i]],
                      "matches": len(matches[i][key])})

    for i, order in enumerate(orders):
        if len(order) != 1:
            continue
        for kind, candidates in (("absent", absent[i]), ("suffix_alias_absent", aliases.get(i, []))):
            for key in candidates:
                if seen[i][key]:
                    raise ValueError(f"generated {kind} key is present in corpus")
                add(i, key, kind)
        for wanted in (1, 10):
            candidates = sorted(key for key, n in seen[i].items() if n == wanted)
            for key in candidates[:per_class]:
                add(i, key, f"exact_{wanted}_hit")
    for i, order in enumerate(orders):
        if len(order) == 1:
            continue
        candidates = sorted((n, key) for key, n in seen[i].items() if 1 <= n <= 10)
        # Alternate from the least and most frequent available keys.
        for j in range(min(per_class, len(candidates))):
            add(i, candidates[j // 2 if j % 2 == 0 else -1 - j // 2][1], "and_positive")
    with (output / "workload.bin").open("xb") as file:
        file.write((b"FBW2" if with_ids else b"FBW1") + bytes.fromhex(source))
        file.write(struct.pack("<2I", len(counts), len(queries)))
        if with_ids:
            file.write(struct.pack("<I", len(names)))
        file.write(struct.pack(f"<{len(counts)}I", *counts))
        for terms, found in zip(queries, hits):
            file.write(struct.pack("<2I", len(found), len(terms)))
            for ordinal, key in terms:
                file.write(struct.pack("<3I", ordinal, EQ, len(key)))
                file.write(key)
    with (output / "oracle.rows").open("xb") as file:
        for q, rows in enumerate(hits):
            for g, row in rows:
                file.write(struct.pack("<3I", q, g, row))
    pipelines = dict(PIPELINES)
    if with_ids:
        pipelines.update(dict.fromkeys(ID_NAMES, "h(sub(r,-8,8))"))
    digest = result_digest(hits)
    (output / "cases.json").write_text(json.dumps({
        "columns": names, "pipelines": pipelines, "source_sha256": source,
        "rows": sum(counts), "row_groups": len(counts), "queries": cases,
        "oracle_sha256": digest,
    }, indent=2) + "\n")
    return counts, digest, [(len(t), len(r)) for t, r in zip(queries, hits)]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("parquet", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--expected-sha256")
    parser.add_argument("--per-class", type=int, default=8)
    parser.add_argument("--no-buffers", action="store_true")
    parser.add_argument("--with-ids", action="store_true",
                        help="build six indexes and benchmark only log_id/device_id point queries")
    args = parser.parse_args()
    if not 1 <= args.per_class <= 100:
        parser.error("--per-class must be between 1 and 100")
    os.umask(0o077)
    groups, digest, workload = make_workload(args.parquet, args.output, args.expected_sha256,
                                             args.per_class, not args.no_buffers, args.with_ids)
    print(f"rows={sum(groups)} groups={len(groups)} digest={digest} workload={workload}")
