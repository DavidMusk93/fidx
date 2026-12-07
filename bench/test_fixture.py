import collections
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import pyarrow as pa
import pyarrow.parquet as pq

from fixture import URI_PREFIX, generate_fixture


class FixtureTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="fidx-test-fixture-")
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)

    def generate(self, name, *, groups=4, rows=2048, seed=29):
        parquet = self.root / f"{name}.parquet"
        queries = self.root / f"{name}.json"
        generate_fixture(parquet, queries, groups=groups, rows=rows, seed=seed)
        return parquet, queries

    def test_deterministic_and_seeded(self):
        first = self.generate("first")
        again = self.generate("again")
        other = self.generate("other", seed=30)
        for a, b, c in zip(first, again, other):
            self.assertEqual(a.read_bytes(), b.read_bytes())
            self.assertNotEqual(a.read_bytes(), c.read_bytes())

    def test_physical_indexes_and_distributions(self):
        parquet, _ = self.generate("data")
        with pq.ParquetFile(parquet) as source:
            self.assertEqual(source.num_row_groups, 4)
            self.assertEqual(
                source.schema_arrow,
                pa.schema([(name, pa.string()) for name in (
                    "domain", "url_uri", "url_path", "client_real_ip"
                )]),
            )
            for group in range(source.num_row_groups):
                meta = source.metadata.row_group(group)
                self.assertEqual(meta.num_rows, 2048)
                for column in range(meta.num_columns):
                    chunk = meta.column(column)
                    self.assertEqual(chunk.physical_type, "BYTE_ARRAY")
                    self.assertTrue(chunk.has_offset_index)
                    self.assertTrue(chunk.has_column_index)
                    self.assertGreater(chunk.statistics.null_count, 0)
            rows = source.read().to_pylist()

        uris = [row["url_uri"] for row in rows if row["url_uri"] is not None]
        skew = [uri for uri in uris if uri.startswith(URI_PREFIX)]
        self.assertEqual(len(URI_PREFIX.encode("ascii")), 19)
        self.assertGreater(len(skew), len(rows) * 0.20)
        self.assertGreater(len(set(skew)), len(rows) * 0.10)
        self.assertGreater(max(collections.Counter(uris).values()), len(rows) * 0.05)
        self.assertGreater(len(set(uris)), len(rows) * 0.80)
        self.assertGreater(len({row["domain"] for row in rows}), len(rows) * 0.40)
        self.assertGreater(len({row["client_real_ip"] for row in rows}), len(rows) * 0.80)
        for row in rows:
            if row["url_path"] is not None:
                self.assertEqual(row["url_path"], row["url_uri"].split("?", 1)[0])

    def test_queries_cover_exact_positive_negative_and_prefix(self):
        parquet, queries_path = self.generate("query")
        queries = json.loads(queries_path.read_bytes())
        with pq.ParquetFile(parquet) as source:
            group_pairs = [
                list(zip(*(col.to_pylist() for col in source.read_row_group(
                    group, columns=["domain", "url_uri"]
                ).columns)))
                for group in range(source.num_row_groups)
            ]
        pairs = [pair for group in group_pairs for pair in group]
        domains, uris = map(set, zip(*pairs))
        exact_hits = exact_misses = cross_pair_misses = 0
        uri_misses_inside_minmax = domain_misses_inside_minmax = 0
        seen_prefix = False
        for query in queries:
            expected_keys = {"domain", "url_uri"}
            domain, uri = (query[name].encode("ascii") for name in ("domain", "url_uri"))
            self.assertTrue(domain and uri)
            key = (query["domain"], query["url_uri"])
            if query.get("uri_op") == "prefix":
                seen_prefix = True
                self.assertEqual(set(query), expected_keys | {"uri_op"})
                self.assertNotIn(key[1], uris)
                self.assertTrue(any(
                    d == key[0] and u is not None and u.startswith(key[1])
                    for d, u in pairs
                ))
                continue
            self.assertFalse(seen_prefix)
            self.assertEqual(set(query), expected_keys)
            if key in pairs:
                exact_hits += 1
                continue
            exact_misses += 1
            for group in group_pairs:
                ds = {d for d, _ in group if d is not None}
                us = {u for _, u in group if u is not None}
                cross_pair_misses += key[0] in ds and key[1] in us
                uri_misses_inside_minmax += (
                    key[0] in ds and key[1] not in uris and min(us) < key[1] < max(us)
                )
                domain_misses_inside_minmax += (
                    key[1] in us and key[0] not in domains and min(ds) < key[0] < max(ds)
                )
        self.assertTrue(seen_prefix)
        self.assertGreaterEqual(exact_hits, 5)
        self.assertGreaterEqual(exact_misses, 5)
        self.assertGreater(cross_pair_misses, 0)
        self.assertGreater(uri_misses_inside_minmax, 0)
        self.assertGreater(domain_misses_inside_minmax, 0)

    def test_cli_and_tiny_groups(self):
        parquet = self.root / "tiny.parquet"
        queries = self.root / "tiny.json"
        command = [
            sys.executable, "-B", str(Path(__file__).with_name("fixture.py")),
            "--parquet", str(parquet), "--queries", str(queries), "--groups", "2",
            "--rows", "1", "--seed", "0",
        ]
        subprocess.run(command, check=True)
        with pq.ParquetFile(parquet) as source:
            self.assertEqual(source.num_row_groups, 2)
            self.assertEqual(source.metadata.num_rows, 2)
            self.assertTrue(source.metadata.row_group(0).column(1).has_offset_index)
        self.assertTrue(json.loads(queries.read_bytes()))
        result = subprocess.run(command + ["--rows", "0"], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("rows per group", result.stderr)

    def test_unsupported_page_index_writer_fails_before_writing(self):
        with patch.object(pq, "ParquetWriter", lambda path, schema: None):
            with self.assertRaisesRegex(RuntimeError, "cannot write page indexes"):
                self.generate("unsupported")
        self.assertFalse((self.root / "unsupported.parquet").exists())


if __name__ == "__main__":
    unittest.main()
