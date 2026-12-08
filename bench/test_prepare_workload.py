import hashlib
from pathlib import Path
import struct
import tempfile
import unittest

import pyarrow as pa
import pyarrow.parquet as pq

from prepare_workload import make_workload


def read_workload(path):
    data = path.read_bytes()
    magic = data[:4]
    groups, count = struct.unpack_from("<II", data, 36)
    columns = 4
    position = 44
    if magic == b"FBW2":
        columns, = struct.unpack_from("<I", data, position)
        position += 4
    elif magic != b"FBW1":
        raise ValueError("unknown workload version")
    rows = struct.unpack_from(f"<{groups}I", data, position)
    position += 4 * groups
    queries = []
    for _ in range(count):
        hits, terms = struct.unpack_from("<II", data, position)
        position += 8
        query = []
        for _ in range(terms):
            column, predicate, size = struct.unpack_from("<III", data, position)
            position += 12
            query.append((column, predicate, data[position:position + size]))
            position += size
        queries.append((hits, query))
    if position != len(data):
        raise ValueError("trailing workload data")
    return columns, rows, queries


class PrepareWorkloadTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="fidx-prepare-")
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.names = ("domain", "url_uri", "url_path", "client_real_ip", "log_id", "device_id")
        self.values = [
            [b"domain-a" if i % 2 else b"domain-b" for i in range(4096)],
            [f"/unique/{i:08d}".encode() for i in range(4096)],
            [f"/path/{i:08d}".encode() for i in range(4096)],
            [b"10.0.0.1"] * 4096,
            [f"log-prefix-{i:08d}".encode() for i in range(4096)],
            [f"device-prefix-{i:08d}".encode() for i in range(4096)],
        ]
        # Exercise clamped tails, empty bytes, nulls, and distinct full values
        # with the same eight-byte suffix without treating them as equal.
        self.values[4][:5] = [b"", b"short", None, b"log-A-12345678", b"log-B-12345678"]
        self.values[5][:5] = [b"", b"tiny", None, b"device-A-87654321", b"device-B-87654321"]
        for column in (4, 5):
            for row in (*range(10, 15), *range(2050, 2055)):
                self.values[column][row] = f"id-ten-{column}-12345678".encode()
                self.values[1][row] = None

    def write_parquet(self, columns):
        path = self.root / f"input-{columns}.parquet"
        pq.write_table(pa.table(dict(zip(self.names[:columns], self.values[:columns]))),
                       path, row_group_size=2048)
        return path

    def assert_exact_oracle(self, output, columns):
        found_columns, rows, queries = read_workload(output / "workload.bin")
        self.assertEqual(found_columns, columns)
        oracle = bytearray()
        for q, (hits, terms) in enumerate(queries):
            expected = []
            for row in range(sum(rows)):
                if all(self.values[col][row] is not None and
                       self.values[col][row] == key for col, predicate, key in terms):
                    self.assertTrue(all(predicate == 1 for _, predicate, _ in terms))
                    expected.append(row)
            self.assertEqual(hits, len(expected), (q, [col for col, _, _ in terms]))
            for row in expected:
                oracle.extend(struct.pack("<III", q, row // 2048, row % 2048))
        self.assertEqual((output / "oracle.rows").read_bytes(), oracle)
        return queries

    def test_six_columns_and_suffix_alias_misses_keep_full_key_equality(self):
        parquet = self.write_parquet(6)
        output = self.root / "six"
        counts, digest, _ = make_workload(parquet, output, None, 2, False, with_ids=True)
        self.assertEqual(counts, [2048, 2048])
        self.assertEqual(digest, hashlib.sha256((output / "oracle.rows").read_bytes()).hexdigest())
        queries = self.assert_exact_oracle(output, 6)
        combinations = {tuple(col for col, _, _ in terms) for _, terms in queries}
        self.assertEqual(combinations, {(4,), (5,)})
        self.assertTrue(all(len(terms) == 1 for _, terms in queries))
        for column in (4, 5):
            self.assertTrue(any(hits == 10 and terms[0][0] == column
                                for hits, terms in queries))
            present_tails = {value[-8:] for value in self.values[column] if value is not None}
            self.assertTrue(any(
                hits == 0 and len(terms) == 1 and terms[0][0] == column
                and terms[0][2][-8:] in present_tails for hits, terms in queries
            ), column)

    def test_four_column_workloads_remain_compatible(self):
        parquet = self.write_parquet(4)
        output = self.root / "four"
        make_workload(parquet, output, None, 2, False)
        self.assertEqual((output / "workload.bin").read_bytes()[:4], b"FBW1")
        self.assert_exact_oracle(output, 4)

    def test_id_mode_rejects_missing_id_columns(self):
        parquet = self.write_parquet(4)
        with self.assertRaisesRegex(ValueError, "log_id"):
            make_workload(parquet, self.root / "missing", None, 2, False, with_ids=True)


if __name__ == "__main__":
    unittest.main()
