"""Authoring utility: creates exact original-byte oracles and CF input locks."""

import argparse
import hashlib
import json
import struct
from collections import Counter
from pathlib import Path

import numpy as np
import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

NAMES = ["domain", "url_uri", "log_id", "device_id"]
PHYSICAL_NAMES = ["device_id", "log_id", "domain", "url_uri"]
SYNTHETIC_ROWS = [8192, 64, 64, 4096, 4096]
EXACT_BYTE_BUDGET = 1 << 20
EXACT_SERIALIZATION_OVERHEAD = 32 + 129 * 4 + 4096 * 2


def long_key(column, kind, ordinal, size):
    prefix = f"https://synthetic.invalid/column-{column}/{kind}/{ordinal:04d}/".encode()
    if len(prefix) > size:
        raise ValueError("synthetic key prefix exceeds requested size")
    return prefix.ljust(size, b"x")


def synthetic_groups(column):
    prefix = f"column-{column}/".encode()
    values = [b"", prefix + b"short", None,
              prefix + b"A-12345678", prefix + b"B-12345678"]
    values += [prefix + f"value-{i:08d}".encode() for i in range(5, 8192)]
    values[100:228] = [prefix + b"common"] * 128
    values[8190:] = [None, None]
    # All boundary values are distinct, with no duplicate after the final key:
    # the native length check precedes deduplication even for a repeated value.
    # Native EXST stores full bytes plus ULEB lengths and a sparse offset table.
    # Bound the serialized payload too, so native promotion can validate it.
    below = [long_key(column, "below", i, 254 if i < 3547 else 253)
             for i in range(4096)]
    above = [long_key(column, "above", i, 257 if i == 4095 else 256)
             for i in range(4096)]
    return [values, [long_key(column, "small", 0, 300)] * 64,
            [None] * 64, below, above]


def synthetic_assertions(stats, queries, physical_columns, rows):
    if rows != SYNTHETIC_ROWS or physical_columns != PHYSICAL_NAMES:
        raise ValueError("synthetic row-group or physical-column layout drift")
    encodings = [2, 1, 1, 1, 2]
    reasons = ["ndv_limit", "small_exact", "all_null_exact",
               "below_byte_budget", "above_byte_budget"]
    expected = []
    for entry in stats:
        group = entry["group"]
        ndv, size = entry["distinct_values"], entry["distinct_bytes"]
        valid = (
            (group == 0 and ndv > 4096 and size < EXACT_BYTE_BUDGET)
            or (group == 1 and ndv == 1 and entry["non_null_rows"] == 64)
            or (group == 2 and ndv == 0 and entry["non_null_rows"] == 0)
            or (group in (3, 4) and ndv == entry["non_null_rows"] == 4096
                and size == EXACT_BYTE_BUDGET +
                (-EXACT_SERIALIZATION_OVERHEAD - 1 if group == 3 else 1))
        )
        if not valid or entry["max_key_bytes"] > 512:
            raise ValueError("synthetic adaptive-boundary assertion failed")
        expected.append({**entry, "encoding": encodings[group],
                         "structure": "EXACT_SET" if encodings[group] == 1 else "SBBF",
                         "selection_reason": reasons[group]})
    positives = []
    for column in range(4):
        for kind, group, matches in (
            ("small_group_hit", 1, 64),
            ("byte_budget_below_hit", 3, 1),
            ("byte_budget_above_hit", 4, 1),
        ):
            query, = (q for q in queries if q["column"] == column and q["kind"] == kind)
            counts = [0] * len(rows)
            counts[group] = matches
            if query["group_matches"] != counts:
                raise ValueError("synthetic positive group assertion failed")
            positives.append({"column": column, "query": query["query"],
                              "group": group, "matches": matches})
    return {"physical_columns": physical_columns,
            "exact_byte_budget": EXACT_BYTE_BUDGET,
            "expected_bfi_structures": expected,
            "positive_group_matches": positives}

def sha(path):
    result = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(8 << 20), b""):
            result.update(chunk)
    return result.hexdigest()

def prepare(parquet, identifier, root, synthetic=False):
    directory = root / "input" / identifier
    directory.mkdir(parents=True, exist_ok=True)
    reader = pq.ParquetFile(parquet)
    rows = [reader.metadata.row_group(g).num_rows
            for g in range(reader.num_row_groups)]
    queries = []
    for column, name in enumerate(NAMES):
        counts = Counter()
        # Select query values from one RG; independently scan every RG below.
        counts.update(v.encode() if isinstance(v, str) else v
                      for v in reader.read_row_group(0, [name])
                      .column(0).to_pylist() if v is not None)
        if not counts:
            raise ValueError("requested column has no non-null values")
        unique = next((v for v, n in counts.items() if n == 1 and (v or not synthetic)),
                      next(iter(counts)))
        hot = counts.most_common(1)[0][0]
        miss = b"cf-fourcol-absent-20261208"
        while miss in counts:
            miss += b"x"
        chosen = [("sample_hit", unique), ("sample_hot", hot), ("miss", miss)]
        if synthetic:
            small_values = reader.read_row_group(1, [name]).column(0).to_pylist()
            small = next(v for v in small_values if v is not None)
            prefix = f"column-{column}/".encode()
            chosen += [
                ("empty", b""),
                ("shared_suffix_hit", prefix + b"A-12345678"),
                ("same_suffix_miss", prefix + b"C-12345678"),
                ("small_group_hit", small),
                ("long_uri_miss", long_key(column, "small", 1, 300)),
                ("byte_budget_below_hit", long_key(column, "below", 4095, 253)),
                ("byte_budget_below_miss", long_key(column, "below", 4096, 256)),
                ("byte_budget_above_hit", long_key(column, "above", 4095, 257)),
                ("byte_budget_above_miss", long_key(column, "above", 4096, 257)),
            ]
        for kind, value in chosen:
            queries.append({"column": column, "kind": kind, "key": value,
                            "matches": counts[value]})
        del counts
    parts = [[] for _ in queries]
    stats = []
    for group in range(reader.num_row_groups):
        table = reader.read_row_group(group, NAMES)
        if synthetic:
            for column in range(4):
                non_null = [v for v in table.column(column).to_pylist() if v is not None]
                distinct = set(non_null)
                stats.append({"column": column, "group": group,
                              "rows": rows[group], "non_null_rows": len(non_null),
                              "distinct_values": len(distinct),
                              "distinct_bytes": sum(map(len, distinct)),
                              "max_key_bytes": max(map(len, distinct), default=0)})
        for q, query in enumerate(queries):
            column = table.column(query["column"]).cast(pa.binary())
            selected = pc.indices_nonzero(pc.fill_null(
                pc.equal(column, pa.scalar(query["key"], type=pa.binary())), False))
            positions = selected.to_numpy()
            triples = np.empty((len(positions), 3), dtype="<u4")
            triples[:, 0], triples[:, 1], triples[:, 2] = q, group, positions
            parts[q].append(triples.tobytes())
    for q, query in enumerate(queries):
        query["group_matches"] = [len(part) // 12 for part in parts[q]]
        query["matches"] = sum(query["group_matches"])
        if query["kind"].endswith("miss") and query["matches"]:
            raise ValueError("selected miss exists in the complete source")
    with (directory / "oracle.rows").open("wb") as file:
        for group_parts in parts:
            for part in group_parts:
                file.write(part)
    with (directory / "workload.bin").open("wb") as file:
        file.write(b"FBW2" + bytes(32))
        file.write(struct.pack("<III", len(rows), len(queries), 4))
        file.write(struct.pack("<" + "I" * len(rows), *rows))
        for query in queries:
            key = query["key"]
            file.write(struct.pack("<IIIII", query["matches"], 1,
                                   query["column"], 1, len(key)))
            file.write(key)
    cases = []
    for ordinal, query in enumerate(queries):
        digest = hashlib.sha256()
        for part in parts[ordinal]:
            digest.update(part)
        case = {k: v for k, v in query.items() if k != "key"}
        case.update({"query": ordinal, "result_digest": digest.hexdigest()})
        cases.append(case)
    manifest = {"id": identifier, "synthetic": synthetic, "rows": sum(rows),
                "row_groups": len(rows), "row_group_rows": rows, "queries": cases,
                "source_logical_bytes": parquet.stat().st_size,
                "source_allocated_bytes": parquet.stat().st_blocks * 512,
                "four_chunk_bytes": sum(
                    reader.metadata.row_group(g).column(i).total_compressed_size
                    for g in range(len(rows))
                    for i in range(reader.metadata.num_columns)
                    if reader.metadata.schema.column(i).name in NAMES),
                "oracle_sha256": sha(directory / "oracle.rows"),
                "workload_sha256": sha(directory / "workload.bin")}
    if synthetic:
        manifest["synthetic_assertions"] = synthetic_assertions(
            stats, cases, reader.schema_arrow.names, rows)
    (directory / "cases.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--parquet-root", type=Path)
    parser.add_argument("--synthetic-only", action="store_true",
                        help="author only fixed fixtures 101/102; do not read real Parquet")
    options = parser.parse_args()
    if not options.synthetic_only and options.parquet_root is None:
        parser.error("--parquet-root is required unless --synthetic-only is selected")
    root = options.output.resolve()
    (root / "input").mkdir(parents=True, exist_ok=True)
    manifests, datasets = [], []
    if not options.synthetic_only:
        source = options.parquet_root.resolve()
        for identifier in ("01", "02", "03"):
            parquet, = source.glob("data" + identifier + "_*.parquet")
            manifests.append(prepare(parquet, identifier, root))
            datasets.append(f"{identifier} /dataset/data/{parquet.name} /work/input/{identifier}")
    groups = {name: synthetic_groups(column) for column, name in enumerate(NAMES)}
    for identifier, dictionary in (("101", False), ("102", True)):
        directory = root / "input" / identifier
        directory.mkdir(exist_ok=True)
        schema = pa.schema([(name, pa.binary()) for name in PHYSICAL_NAMES])
        parquet = directory / "data.parquet"
        with pq.ParquetWriter(parquet, schema, compression="zstd",
                              use_dictionary=dictionary, data_page_size=1024,
                              dictionary_pagesize_limit=2 << 20,
                              write_batch_size=128, data_page_version="2.0") as writer:
            for group in range(len(SYNTHETIC_ROWS)):
                table = pa.table({name: pa.array(groups[name][group], type=pa.binary())
                                  for name in PHYSICAL_NAMES})
                writer.write_table(table)
        manifests.append(prepare(parquet, identifier, root, True))
        datasets.append(
            f"{identifier} /work/input/{identifier}/data.parquet /work/input/{identifier}")
    (root / "input/datasets.txt").write_text("\n".join(datasets) + "\n")
    (root / "inputs.json").write_text(json.dumps(manifests, indent=2) + "\n")
    print(json.dumps({"datasets": len(manifests), "real_rows": sum(
        m["rows"] for m in manifests if not m["synthetic"])}))

if __name__ == "__main__":
    main()
