"""Native replay integration tests; set FIDX_REPLAY to the built executable."""

import hashlib
from contextlib import redirect_stdout
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import pyarrow as pa
import pyarrow.parquet as pq

from run_real_bench import load_cases, main as run_benchmark


@unittest.skipUnless(os.environ.get("FIDX_REPLAY"), "set FIDX_REPLAY to run native integration")
class ParquetReplayTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="fidx-replay-")
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.replay = os.environ["FIDX_REPLAY"]
        self.names = ["domain", "url_uri", "url_path", "client_real_ip", "log_id", "device_id"]
        self.values = [
            [b"domain"] * 2112,
            [f"/uri/{i:08d}".encode() for i in range(2112)],
            [b"/path"] * 2112,
            [b"10.0.0.1"] * 2112,
            [f"log-{i:08d}".encode() for i in range(2112)],
            [f"device-{i:08d}".encode() for i in range(2112)],
        ]
        for column in (4, 5):
            self.values[column][:5] = [b"", b"short", None, b"A-12345678", b"B-12345678"]
            self.values[column][100:228] = [b"common"] * 128

    def run_replay(self, mode, parquet, workload, sidecar, *extra, accepted=True):
        result = subprocess.run(
            [self.replay, mode, str(parquet), str(workload), "--sidecar", str(sidecar), *extra],
            capture_output=True, text=True,
        )
        if not accepted:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        return [json.loads(line) for line in result.stdout.splitlines()]

    def fixture(self, columns, dictionary):
        directory = self.root / f"input-{columns}-{dictionary}"
        directory.mkdir()
        parquet = directory / "data.parquet"
        pq.write_table(
            pa.table({name: pa.array(values, type=pa.binary())
                      for name, values in zip(self.names[:columns], self.values[:columns])}),
            parquet, row_group_size=2048, data_page_size=1024,
            write_batch_size=128, use_dictionary=dictionary,
            compression="zstd", data_page_version="2.0", write_page_checksum=True,
        )
        queries = []
        if columns == 4:
            queries = [[(1, 1, self.values[1][3])],
                       [(0, 1, b"domain"), (1, 1, self.values[1][2050])]]
        if columns == 6:
            for column in (4, 5):
                queries.extend([[(column, 1, key)] for key in
                                (b"", b"short", b"A-12345678", b"absent-12345678",
                                 b"common", self.values[column][2050])])
                queries.append([(column, 2, b"A-")])
        oracle = bytearray()
        cases = []
        with (directory / "workload.bin").open("wb") as file:
            file.write((b"FBW2" if columns == 6 else b"FBW1") +
                       hashlib.sha256(parquet.read_bytes()).digest())
            file.write(struct.pack("<II", 2, len(queries)))
            if columns == 6:
                file.write(struct.pack("<I", columns))
            file.write(struct.pack("<II", 2048, 64))
            for query, terms in enumerate(queries):
                positions = [
                    row for row in range(2112)
                    if all(self.values[column][row] is not None and
                           (self.values[column][row] == key if predicate == 1 else
                            self.values[column][row].startswith(key))
                           for column, predicate, key in terms)
                ]
                file.write(struct.pack("<II", len(positions), len(terms)))
                for column, predicate, key in terms:
                    file.write(struct.pack("<III", column, predicate, len(key)))
                    file.write(key)
                for row in positions:
                    oracle.extend(struct.pack("<III", query, row // 2048, row % 2048))
                cases.append({"query": query, "kind": f"fixture_{query}",
                              "columns": [self.names[column] for column, _, _ in terms],
                              "matches": len(positions)})
        (directory / "oracle.rows").write_bytes(oracle)
        (directory / "cases.json").write_text(json.dumps({
            "queries": cases, "oracle_sha256": hashlib.sha256(oracle).hexdigest(),
            "source_sha256": hashlib.sha256(parquet.read_bytes()).hexdigest(),
        }))
        return parquet, directory

    def test_legacy_and_six_columns_with_nullable_dictionary_and_plain_pages(self):
        for columns, dictionary in ((4, True), (6, True), (6, False)):
            with self.subTest(columns=columns, dictionary=dictionary):
                parquet, workload = self.fixture(columns, dictionary)
                sidecar = workload / "index.fidx"
                build, = self.run_replay("build", parquet, workload, sidecar)
                self.assertEqual(build["columns"], columns)
                batch = self.run_replay("both", parquet, workload, sidecar)
                self.assertEqual(len(batch), 4)
                manifest, isolated = load_cases(workload)
                self.assertTrue(isolated)
                for row in batch:
                    self.assertEqual(row["result_digest"], manifest["oracle_sha256"])
                for case in manifest["queries"]:
                    records = self.run_replay("both", parquet, workload, sidecar,
                                              "--query", str(case["query"]))
                    self.assertEqual(len(records), 4)
                    for row in records:
                        self.assertEqual(row["matches"], case["matches"])
                        self.assertEqual(row["result_digest"], case["result_digest"])
                    indexed = [row for row in records if row["phase"] == "indexed"]
                    self.assertTrue(all(row["fallback_groups"] >= 1 for row in indexed))
                if columns == 6:
                    # The equal suffix returns candidates but the absent full
                    # value must be rejected by both dictionary and plain rechecks.
                    alias = self.run_replay("indexed", parquet, workload, sidecar, "--query", "3")
                    self.assertEqual(len(alias), 2)
                    self.assertEqual({row["cache"] for row in alias}, {"cold", "warm"})
                    self.assertTrue(all(row["matches"] == 0 and row["candidates"] >= 2
                                        for row in alias))
                    self.assertTrue(all(row["sidecar_bytes"] is None for row in alias))
                    if dictionary:
                        self.assertTrue(all(row["decoded_rows"] == 0 for row in alias))
                    else:
                        self.assertTrue(all(row["decoded_rows"] >= 64 for row in alias))
                    for row in batch:
                        if row["phase"] == "full_scan":
                            self.assertEqual(row["decoded_rows"], 2112 * 2)
                self.run_replay("indexed", parquet, workload, sidecar,
                                "--query", str(len(manifest["queries"])), accepted=False)
                with sidecar.open("r+b") as file:
                    file.truncate(16)
                self.run_replay("indexed", parquet, workload, sidecar, accepted=False)

    def test_runner_checks_real_subprocess_records(self):
        parquet, workload = self.fixture(6, True)
        output = self.root / "runner"
        cpu = min(os.sched_getaffinity(0))
        argv = ["run_real_bench.py", "--replay", self.replay,
                "--dataset", str(parquet), str(workload),
                "--output", str(output), "--cpu", str(cpu), "--trials", "1"]
        with patch("sys.argv", argv), redirect_stdout(io.StringIO()):
            run_benchmark()
        report = json.loads((output / "results.json").read_text())
        self.assertEqual(len(report["replay_records"]), 4 * 15)
        self.assertTrue(all(row["trials"] == 1 for row in report["summaries"]))


if __name__ == "__main__":
    unittest.main()
