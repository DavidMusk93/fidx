"""Synthetic-only authoring regressions; use TMPDIR for external scratch."""

import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import pyarrow.parquet as pq

NAMES = ["domain", "url_uri", "log_id", "device_id"]
ROWS = [8192, 64, 64, 4096, 4096]
BUDGET = 1 << 20
EXACT_OVERHEAD = 32 + 129 * 4 + 4096 * 2
AUTHOR = Path(__file__).with_name("prepare_inputs.py")


def workload(path):
    data = path.read_bytes()
    if data[:36] != b"FBW2" + bytes(32):
        raise ValueError("unexpected workload header")
    groups, count, columns = struct.unpack_from("<III", data, 36)
    rows = list(struct.unpack_from(f"<{groups}I", data, 48))
    offset = 48 + groups * 4
    queries = []
    for _ in range(count):
        hits, terms, column, predicate, size = struct.unpack_from("<IIIII", data, offset)
        offset += 20
        queries.append((hits, terms, column, predicate, data[offset:offset + size]))
        offset += size
    if offset != len(data) or columns != 4:
        raise ValueError("unexpected workload layout")
    return rows, queries


def adaptive_encoding(values, byte_gate=True, ndv_limit=4096):
    """Independent ordered simulation of the native pre-dedup byte gate."""
    exact, size = set(), 0
    for value in values:
        if value is None:
            continue
        if byte_gate and len(value) > BUDGET - size:
            return 2
        if value not in exact:
            exact.add(value)
            size += len(value)
        if len(exact) > ndv_limit:
            return 2
    return 1


class PrepareInputsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="fourcol-authoring-")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.root = Path(cls.scratch.name)
        result = subprocess.run(
            [sys.executable, "-B", str(AUTHOR), "--synthetic-only",
             "--parquet-root", str(cls.root / "not-authorized"),
             "--output", str(cls.root / "fixtures")],
            capture_output=True, text=True, check=False,
        )
        if result.returncode:
            raise AssertionError(f"synthetic author failed: {result.stderr}")
        cls.output = cls.root / "fixtures"
        cls.manifests = json.loads((cls.output / "inputs.json").read_text())

    def test_synthetic_only_ids_and_key_free_manifests(self):
        self.assertEqual([m["id"] for m in self.manifests], ["101", "102"])
        datasets = (self.output / "input/datasets.txt").read_text().splitlines()
        self.assertEqual([line.split()[0] for line in datasets], ["101", "102"])
        for manifest in self.manifests:
            self.assertTrue(manifest["synthetic"])
            self.assertEqual(manifest["row_group_rows"], ROWS)
            self.assertEqual(manifest["rows"], sum(ROWS))
            self.assertEqual(manifest["row_groups"], len(ROWS))
            directory = self.output / "input" / manifest["id"]
            self.assertEqual(
                manifest, json.loads((directory / "cases.json").read_text())
            )
            for case in manifest["queries"]:
                self.assertNotIn("key", case)
                self.assertIn("group_matches", case)
            for name in ("workload", "oracle"):
                path = directory / ("workload.bin" if name == "workload" else "oracle.rows")
                self.assertEqual(
                    manifest[name + "_sha256"], hashlib.sha256(path.read_bytes()).hexdigest()
                )

    def test_physical_order_and_column_domains(self):
        for manifest in self.manifests:
            reader = pq.ParquetFile(self.output / "input" / manifest["id"] / "data.parquet")
            self.assertNotEqual(reader.schema_arrow.names, NAMES)
            self.assertEqual(set(reader.schema_arrow.names), set(NAMES))
            self.assertEqual(
                manifest["synthetic_assertions"]["physical_columns"], reader.schema_arrow.names
            )
            domains = []
            for name in NAMES:
                values = reader.read(columns=[name]).column(0).to_pylist()
                domains.append({value for value in values if value not in (None, b"")})
            for left in range(4):
                for right in range(left + 1, 4):
                    self.assertFalse(domains[left] & domains[right])

    def test_exact_byte_boundary_and_structure_assertions(self):
        for manifest in self.manifests:
            reader = pq.ParquetFile(self.output / "input" / manifest["id"] / "data.parquet")
            assertions = manifest["synthetic_assertions"]
            self.assertEqual(assertions["exact_byte_budget"], BUDGET)
            expected = assertions["expected_bfi_structures"]
            self.assertEqual(len(expected), 4 * len(ROWS))
            for entry in expected:
                column, group = entry["column"], entry["group"]
                values = reader.read_row_group(group, columns=[NAMES[column]]).column(0).to_pylist()
                distinct = {value for value in values if value is not None}
                self.assertEqual(entry["distinct_values"], len(distinct))
                self.assertEqual(entry["distinct_bytes"], sum(map(len, distinct)))
                self.assertEqual(entry["encoding"], [2, 1, 1, 1, 2][group])
                self.assertEqual(adaptive_encoding(values), entry["encoding"])
                if group in (3, 4):
                    self.assertEqual(len(values), 4096)
                    self.assertEqual(len(distinct), 4096)
                    self.assertEqual(
                        entry["distinct_bytes"],
                        BUDGET + (-EXACT_OVERHEAD - 1 if group == 3 else 1)
                    )
                    self.assertLessEqual(max(map(len, distinct)), 512)
                    self.assertEqual(adaptive_encoding(values, byte_gate=False), 1)
                    if group == 3:
                        self.assertEqual(entry["distinct_bytes"] + EXACT_OVERHEAD, BUDGET - 1)
                        self.assertEqual(adaptive_encoding(values + [values[-1]]), 1)
                        self.assertEqual(adaptive_encoding(values, ndv_limit=4095), 2)

    def test_queries_and_independent_complete_row_oracle(self):
        for manifest in self.manifests:
            directory = self.output / "input" / manifest["id"]
            rows, queries = workload(directory / "workload.bin")
            self.assertEqual(rows, ROWS)
            self.assertEqual(len(queries), len(manifest["queries"]))
            reader = pq.ParquetFile(directory / "data.parquet")
            groups = [
                {name: reader.read_row_group(g, [name]).column(0).to_pylist() for name in NAMES}
                for g in range(len(ROWS))
            ]
            oracle = list(struct.iter_unpack("<III", (directory / "oracle.rows").read_bytes()))
            expected = []
            for ordinal, (hits, terms, column, predicate, key) in enumerate(queries):
                case = manifest["queries"][ordinal]
                self.assertEqual((terms, column, predicate), (1, case["column"], 1))
                self.assertLessEqual(len(key), 512)
                matches = [
                    (ordinal, g, row)
                    for g, values in enumerate(groups)
                    for row, value in enumerate(values[NAMES[column]])
                    if value is not None and value == key
                ]
                self.assertEqual(hits, len(matches))
                self.assertEqual(case["matches"], hits)
                self.assertEqual(
                    case["group_matches"],
                    [sum(g == item[1] for item in matches) for g in range(len(ROWS))],
                )
                raw = b"".join(struct.pack("<III", *item) for item in matches)
                self.assertEqual(case["result_digest"], hashlib.sha256(raw).hexdigest())
                if case["kind"].endswith("miss"):
                    self.assertEqual(hits, 0)
                expected.extend(matches)
            self.assertEqual(oracle, expected)
            positives = manifest["synthetic_assertions"]["positive_group_matches"]
            for column in range(4):
                kinds = {case["kind"]: case for case in manifest["queries"]
                         if case["column"] == column}
                for kind, group, count in (
                    ("small_group_hit", 1, 64),
                    ("byte_budget_below_hit", 3, 1),
                    ("byte_budget_above_hit", 4, 1),
                ):
                    self.assertEqual(kinds[kind]["group_matches"][group], count)
                    self.assertIn(
                        {"column": column, "query": kinds[kind]["query"],
                         "group": group, "matches": count}, positives
                    )
                self.assertEqual(kinds["empty"]["group_matches"], [1, 0, 0, 0, 0])
                self.assertEqual(kinds["shared_suffix_hit"]["matches"], 1)
                self.assertGreater(kinds["sample_hot"]["matches"], 1)
                self.assertTrue(all(value is None for value in groups[2][NAMES[column]]))
                self.assertTrue(all(count == 0 for count in
                                    kinds["long_uri_miss"]["group_matches"]))

    def test_plain_and_dictionary_encodings(self):
        for manifest in self.manifests:
            reader = pq.ParquetFile(self.output / "input" / manifest["id"] / "data.parquet")
            for g in (0, 1, 3, 4):
                for column in range(4):
                    encodings = reader.metadata.row_group(g).column(column).encodings
                    self.assertEqual(
                        "RLE_DICTIONARY" in encodings, manifest["id"] == "102"
                    )

    def test_full_prepare_still_requires_authorized_root(self):
        result = subprocess.run(
            [sys.executable, "-B", str(AUTHOR), "--output", str(self.root / "invalid")],
            capture_output=True, text=True, check=False,
            env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"},
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--parquet-root", result.stderr)
        self.assertFalse((self.root / "invalid").exists())


if __name__ == "__main__":
    unittest.main()
