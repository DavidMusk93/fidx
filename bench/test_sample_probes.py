import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest

import pyarrow as pa
import pyarrow.parquet as pq


ROOT = Path(__file__).resolve().parent
SCRIPT = ROOT / "sample_probes.py"
NAMES = ("domain", "url_uri", "url_path", "client_real_ip")


def records(group):
    return (
        [(b"very-common", b"/fixture/very-common/path")] * 20
        + [(b"moderate", b"/fixture/moderate-common/path")] * 2
        + [
            (f"d{group}-{i}".encode() + b"\xff", b"/fixture/bytes/0123456789/" + bytes([255, i]))
            for i in range(42)
        ]
    )


def write_fixture(path, groups, binary=True):
    kind = pa.binary() if binary else pa.string()
    schema = pa.schema([(name, kind) for name in NAMES])
    with pq.ParquetWriter(path, schema, use_dictionary=True) as writer:
        for rows in groups:
            domains, uris = zip(*rows)
            columns = [domains, uris, (None,) * len(rows), (b"192.0.2.1",) * len(rows)]
            if not binary:
                columns = [tuple(x.decode() if x is not None else None for x in col)
                           for col in columns]
            writer.write_table(pa.Table.from_arrays(
                [pa.array(col, type=kind) for col in columns], schema=schema))


def key(query, name):
    if name in query:
        return query[name].encode("utf-8")
    return bytes.fromhex(query[name + "_hex"])


def oracle(path, queries):
    """Read every fixture row and independently evaluate the emitted byte predicates."""
    with pq.ParquetFile(path) as pf:
        groups = [
            list(zip(*(col.cast(pa.binary()).to_pylist()
                       for col in pf.read_row_group(g, columns=list(NAMES[:2])).columns)))
            for g in range(pf.num_row_groups)
        ]
    return groups, [
        [(g, r) for g, rows in enumerate(groups) for r, (domain, uri) in enumerate(rows)
         if domain == key(q, "domain") and uri is not None
         and (uri.startswith(key(q, "url_uri")) if q.get("uri_op") == "prefix"
              else uri == key(q, "url_uri"))]
        for q in queries
    ]


class ProbeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir=ROOT, prefix="fixture-")
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name)
        self.parquet = self.path / "input.parquet"

    def run_sampler(self, name="queries.json", *args, success=True):
        out = self.path / name
        result = subprocess.run(
            [sys.executable, "-B", str(SCRIPT), "--parquet", str(self.parquet),
             "--queries", str(out), *args],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(result.returncode == 0, success, result.stderr)
        self.assertEqual(result.stdout, "")
        return out, result

    def test_strata_bytes_and_guard(self):
        write_fixture(self.parquet, [records(g) for g in range(7)])
        before = hashlib.sha256(self.parquet.read_bytes()).digest()
        args = ("--batch-size", "11", "--max-positive-hits", "16")
        out, report = self.run_sampler("queries.json", *args)
        again, _ = self.run_sampler("repeat.json", *args)
        self.assertEqual(out.read_bytes(), again.read_bytes())
        self.assertEqual(stat.S_IMODE(out.stat().st_mode), 0o600)
        self.assertEqual(before, hashlib.sha256(self.parquet.read_bytes()).digest())
        self.run_sampler("queries.json", *args, success=False)
        self.assertEqual(out.read_bytes(), again.read_bytes())

        queries = json.loads(out.read_text())
        self.assertTrue(12 <= len(queries) <= 24)
        self.assertTrue(any("domain_hex" in q and "url_uri_hex" in q for q in queries))
        self.assertTrue(any("domain" in q and "url_uri" in q for q in queries))
        self.assertNotIn("moderate", report.stderr)
        self.assertNotIn("very-common", report.stderr)
        groups, hits = oracle(self.parquet, queries)
        if os.environ.get("FIDX_BENCH"):
            result = subprocess.run(
                [sys.executable, "-B", os.environ["FIDX_BENCH"], "oracle",
                 "--parquet", str(self.parquet), "--queries", str(out)],
                capture_output=True, text=True, check=True,
            )
            self.assertEqual(json.loads(result.stdout)["hits_per_query"], list(map(len, hits)))
        kinds = {q["probe_kind"] for q in queries}
        self.assertEqual(kinds, {
            "sparse_exact", "hot_exact", "absent_domain_candidate", "absent_uri_candidate",
            "cross_row_candidate", "compatible_prefix", "short_prefix",
        })
        sparse_groups = set()
        for q, matches in zip(queries, hits):
            kind = q["probe_kind"]
            d, u = key(q, "domain"), key(q, "url_uri")
            self.assertFalse("domain" in q and "domain_hex" in q)
            self.assertFalse("url_uri" in q and "url_uri_hex" in q)
            if kind == "sparse_exact":
                self.assertEqual(len(matches), 1)
                sparse_groups.add(matches[0][0])
            elif kind == "hot_exact":
                self.assertEqual(len(matches), 14)
            elif kind == "absent_domain_candidate":
                self.assertFalse(matches)
                self.assertTrue(any(u == uri for rows in groups for _, uri in rows))
                self.assertFalse(any(d == domain for rows in groups for domain, _ in rows))
            elif kind == "absent_uri_candidate":
                self.assertFalse(matches)
                self.assertTrue(any(d == domain and uri[:19] == u[:19]
                                    for rows in groups for domain, uri in rows))
                self.assertFalse(any(u == uri for rows in groups for _, uri in rows))
            elif kind == "cross_row_candidate":
                self.assertFalse(matches)
                self.assertTrue(any(d in {x[0] for x in rows} and u in {x[1] for x in rows}
                                    for rows in groups))
            else:
                self.assertTrue(0 < len(matches) <= 16)
                self.assertTrue(all(len(groups[g][r][1]) > len(u) for g, r in matches))
                self.assertEqual(len(u), 19 if kind == "compatible_prefix" else 8)
        self.assertGreaterEqual(len(sparse_groups), 4)

    def test_only_oracle_can_establish_absence(self):
        first, last = records(0), records(2)
        groups = [first, records(1), last]
        write_fixture(self.parquet, groups)
        out, _ = self.run_sampler("queries.json", "--max-groups", "2")
        queries = json.loads(out.read_text())
        target = next(q for q in queries if q["probe_kind"] == "cross_row_candidate")
        groups[1][0] = (key(target, "domain"), key(target, "url_uri"))
        write_fixture(self.parquet, groups)
        again, _ = self.run_sampler("repeat.json", "--max-groups", "2")
        self.assertEqual(out.read_bytes(), again.read_bytes())
        self.assertEqual(oracle(self.parquet, [target])[1], [[(1, 0)]])

    def test_text_degenerate_and_schema_validation(self):
        write_fixture(self.parquet, [[(b"ascii", b"/one"), (None, b"/other")]], binary=False)
        out, _ = self.run_sampler()
        queries = json.loads(out.read_text())
        self.assertTrue(all("domain" in q and "url_uri" in q for q in queries))
        self.assertTrue(any(matches for matches in oracle(self.parquet, queries)[1]))
        self.assertFalse(any(q["probe_kind"] == "compatible_prefix" for q in queries))

        pq.write_table(pa.table({"domain": [b"x"], "url_uri": [b"y"]}), self.parquet)
        invalid, result = self.run_sampler("invalid.json", success=False)
        self.assertFalse(invalid.exists())
        self.assertIn("url_path", result.stderr)

    def test_no_valid_pairs_does_not_write_queries(self):
        write_fixture(self.parquet, [[(b"only-domain", None), (None, b"only-uri")]])
        out, _ = self.run_sampler(success=False)
        self.assertFalse(out.exists())

    def test_common_domain_can_supply_a_bounded_hit(self):
        rows = [(b"common", b"/fixture/huge-result")] * 25 + [
            (b"common", f"/fixture/rare/{i:04d}/item".encode()) for i in range(20)
        ]
        write_fixture(self.parquet, [rows])
        out, _ = self.run_sampler("queries.json", "--max-positive-hits", "2")
        queries = json.loads(out.read_text())
        hot = [q for q in queries if q["probe_kind"] in ("hot_exact", "common_domain_exact")]
        self.assertEqual([q["probe_kind"] for q in hot], ["common_domain_exact"])
        self.assertEqual(len(oracle(self.parquet, hot)[1][0]), 1)

    def test_five_million_row_group(self):
        rows, block_rows = 5_000_000, 32768
        d = pa.array([f"d{i:05x}".encode() for i in range(block_rows)], type=pa.binary())
        u = pa.array([f"/scale-fixture/path/{i:05x}".encode() for i in range(block_rows)],
                     type=pa.binary())
        ip = pa.repeat(pa.scalar(b"192.0.2.1"), block_rows)
        whole, rem = divmod(rows, block_rows)
        table = pa.Table.from_arrays([
            pa.chunked_array([col] * whole + [col.slice(0, rem)]) for col in (d, u, u, ip)
        ], names=NAMES)
        pq.write_table(table, self.parquet, row_group_size=rows)
        meta = pq.read_metadata(self.parquet)
        self.assertEqual(meta.num_row_groups, 1)
        self.assertEqual(meta.row_group(0).num_rows, rows)
        out, report = self.run_sampler("queries.json", "--max-positive-hits", "200")
        stats = json.loads(report.stderr)
        self.assertEqual(stats["rows_sampled"], 2048)
        self.assertEqual(stats["queries"], 19)
        self.assertEqual(len(json.loads(out.read_text())), 19)


if __name__ == "__main__":
    unittest.main()
