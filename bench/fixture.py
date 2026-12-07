"""Generate a deterministic Parquet page-skipping and equality workload."""

import argparse
import inspect
import json
from pathlib import Path
import random
from typing import NotRequired, TypedDict


COLUMNS = ("domain", "url_uri", "url_path", "client_real_ip")
URI_PREFIX = "/api/v1/items/list/"
HOT_DOMAIN = "a-hot.shared.example.test"
HOT_URI = URI_PREFIX + "hot%2Fitem?variant=0"
HOT_IP = "192.0.2.10"
PAGE_BYTES = 8 * 1024
MAX_ROWS_PER_GROUP = 64 * 1024 * 1024

Row = tuple[str | None, str | None, str | None, str | None]


class Query(TypedDict):
    domain: str
    url_uri: str
    uri_op: NotRequired[str]


def _anchor(group: int, tag: str, name: str) -> Row:
    path = f"{URI_PREFIX}g{group:08x}/{name}%2F{tag}"
    return (
        f"m-03-{group:08x}-{name}-{tag}.example.test",
        path + "?variant=1",
        path,
        "192.0.2.11",
    )


def _record(group: int, row: int, count: int, rng: random.Random) -> Row:
    band = row * 8 // count
    domain = f"m-{band:02x}-{group:08x}-{row // 2:08x}.example.test"
    token = f"{group:08x}/{row:08x}-{rng.getrandbits(64):016x}"
    ip = f"2001:db8::{group >> 16:x}:{group & 0xffff:x}:{row >> 16:x}:{row & 0xffff:x}"

    if band in (2, 3):
        if row % 3 == 0:
            domain, uri, ip = HOT_DOMAIN, HOT_URI, HOT_IP
        else:
            uri = URI_PREFIX + token + "?variant=2"
    else:
        family = "0" if band < 2 else "z"
        uri = f"/{family}-assets/{band}/{token}%2Ficon?variant=3"

    path = uri.partition("?")[0]
    return (
        None if row % 97 == 3 else domain,
        None if row % 101 == 4 else uri,
        None if row % 101 == 4 or row % 103 == 5 else path,
        None if row % 107 == 6 else ip,
    )


def _group_rows(group: int, count: int, rng: random.Random) -> list[Row]:
    tag = f"{rng.getrandbits(64):016x}"
    anchors = [
        _anchor(group, tag, "first"),
        _anchor(group, tag, "second"),
        (HOT_DOMAIN, HOT_URI, HOT_URI.partition("?")[0], HOT_IP),
    ]
    return anchors[:count] + [_record(group, row, count, rng) for row in range(3, count)]


def _exact(domain: str, uri: str) -> Query:
    return {"domain": domain, "url_uri": uri}


def _sample_queries(records: list[Row], group: int) -> tuple[list[Query], Query]:
    domain, uri, _, _ = records[0]
    assert domain is not None and uri is not None
    exact = [
        _exact(domain, uri),
        _exact(domain, f"{URI_PREFIX}g{group:08x}/gap%2Fitem?variant=9"),
        _exact(f"m-03-gap-{group:08x}.example.test", uri),
    ]
    if len(records) > 1:
        second_uri = records[1][1]
        assert second_uri is not None
        exact.append(_exact(domain, second_uri))  # Both keys present; pair absent.
    for row in range(len(records) - 1, 2, -1):
        typical_domain, typical_uri, _, _ = records[row]
        if typical_domain is not None and typical_uri is not None:
            exact.append(_exact(typical_domain, typical_uri))
            break
    return exact, {"domain": domain, "url_uri": URI_PREFIX, "uri_op": "prefix"}


def _verify_layout(parquet: Path, groups: int, rows: int, pq) -> None:
    metadata = pq.read_metadata(parquet)
    if metadata.num_row_groups != groups:
        raise RuntimeError(f"expected {groups} row groups, found {metadata.num_row_groups}")
    for index in range(groups):
        group = metadata.row_group(index)
        if group.num_rows != rows:
            raise RuntimeError(f"row group {index}: expected {rows} rows, found {group.num_rows}")
        for column in range(group.num_columns):
            chunk = group.column(column)
            if not (chunk.has_offset_index and chunk.has_column_index):
                raise RuntimeError(
                    f"row group {index}, {chunk.path_in_schema}: missing OffsetIndex or ColumnIndex"
                )


def generate_fixture(parquet: Path, queries: Path, *, groups: int, rows: int, seed: int) -> None:
    """Write one row group of ``rows`` rows per group and a JSON query list."""
    if groups <= 0:
        raise ValueError("groups must be positive")
    if not 1 <= rows <= MAX_ROWS_PER_GROUP:
        raise ValueError(f"rows per group must be in [1, {MAX_ROWS_PER_GROUP}]")
    parquet, queries = Path(parquet), Path(queries)
    if parquet.resolve() == queries.resolve():
        raise ValueError("--parquet and --queries must name different files")
    try:
        import pyarrow as pa
        import pyarrow.parquet as pq
    except ImportError as exc:
        raise RuntimeError("install PyArrow with write_page_index support (tested: 25.0.1)") from exc
    if "write_page_index" not in inspect.signature(pq.ParquetWriter).parameters:
        raise RuntimeError(
            f"PyArrow {pa.__version__} cannot write page indexes; upgrade PyArrow (tested: 25.0.1)"
        )

    rng = random.Random(seed)
    sample_intervals = max(1, min(7, groups - 1))
    sample_groups = {i * (groups - 1) // sample_intervals for i in range(sample_intervals + 1)}
    exact: list[Query] = [_exact(HOT_DOMAIN, HOT_URI)] if rows >= 3 else []
    prefixes: list[Query] = []
    schema = pa.schema([(name, pa.string()) for name in COLUMNS])
    with pq.ParquetWriter(
        parquet,
        schema,
        compression="snappy",
        use_dictionary=False,
        write_statistics=True,
        write_page_index=True,
        data_page_size=PAGE_BYTES,
        write_batch_size=128,
    ) as writer:
        for group in range(groups):
            records = _group_rows(group, rows, rng)
            arrays = [pa.array(values, type=pa.string()) for values in zip(*records)]
            writer.write_table(pa.Table.from_arrays(arrays, schema=schema), row_group_size=rows)
            if group in sample_groups:
                point_queries, prefix = _sample_queries(records, group)
                exact.extend(point_queries)
                prefixes.append(prefix)

    _verify_layout(parquet, groups, rows, pq)
    queries.write_text(json.dumps(exact + prefixes, indent=2) + "\n", encoding="ascii")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--parquet", type=Path, required=True)
    parser.add_argument("--queries", type=Path, required=True)
    parser.add_argument("--groups", type=int, required=True)
    parser.add_argument("--rows", type=int, required=True, help="rows per row group")
    parser.add_argument("--seed", type=int, required=True)
    args = parser.parse_args()
    try:
        generate_fixture(args.parquet, args.queries, groups=args.groups, rows=args.rows, seed=args.seed)
    except (OSError, RuntimeError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
