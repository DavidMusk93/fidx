import copy
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

from run_real_bench import check_replay, load_cases, summarize


class RunRealBenchTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="fidx-runner-")
        self.addCleanup(self.scratch.cleanup)
        self.directory = Path(self.scratch.name)
        self.oracle = struct.pack("<III", 0, 0, 7)
        self.manifest = {"queries": [{"query": 0, "columns": ["log_id"],
                                     "kind": "exact_1_hit", "matches": 1}],
                         "oracle_sha256": hashlib.sha256(self.oracle).hexdigest()}
        self.save(self.oracle, self.manifest)

    def save(self, oracle, manifest):
        (self.directory / "oracle.rows").write_bytes(oracle)
        (self.directory / "cases.json").write_text(json.dumps(manifest))

    def test_oracle_identity_order_and_counts_fail_closed(self):
        manifest, representatives = load_cases(self.directory)
        self.assertEqual(len(representatives), 1)
        self.assertEqual(manifest["queries"][0]["result_digest"], self.manifest["oracle_sha256"])
        for oracle in (self.oracle[:-1], self.oracle + self.oracle):
            bad = copy.deepcopy(self.manifest)
            bad["oracle_sha256"] = hashlib.sha256(oracle).hexdigest()
            self.save(oracle, bad)
            with self.assertRaises(ValueError):
                load_cases(self.directory)
        bad = copy.deepcopy(self.manifest)
        bad["queries"][0]["matches"] = 2
        self.save(self.oracle, bad)
        with self.assertRaises(ValueError):
            load_cases(self.directory)

    def test_replay_requires_four_correct_arms_and_original_ordinal(self):
        manifest, selected = load_cases(self.directory)
        rows = [{"phase": phase, "cache": cache, "query": 0, "queries": 1,
                 "matches": 1, "result_digest": self.manifest["oracle_sha256"]}
                for phase in ("full_scan", "indexed") for cache in ("cold", "warm")]
        self.assertEqual(len(check_replay(copy.deepcopy(rows), manifest, selected[0], "01", 1)), 4)
        for field, value in (("matches", 0), ("result_digest", "wrong"), ("query", 1), ("queries", 0)):
            bad = copy.deepcopy(rows)
            bad[0][field] = value
            with self.assertRaises(ValueError):
                check_replay(bad, manifest, selected[0], "01", 1)
        for bad in (rows[:-1], [rows[0]] * 4):
            with self.assertRaises(ValueError):
                check_replay(bad, manifest, selected[0], "01", 1)
        stale = copy.deepcopy(manifest)
        stale["queries"].append({"query": 1, "columns": ["log_id"], "kind": "absent", "matches": 0})
        batch = copy.deepcopy(rows)
        for row in batch:
            row["query"] = None
        with self.assertRaisesRegex(ValueError, "query count"):
            check_replay(batch, stale, None, "01", 1)

    def test_statistics_pair_trials_before_computing_speedup(self):
        records = []
        for trial, (scan, indexed) in enumerate(zip((10, 20, 30), (1, 10, 5)), 1):
            for phase, elapsed in (("full_scan", scan), ("indexed", indexed)):
                records.append({
                    "source": "01", "case": {"columns": ["device_id"], "kind": "exact_1_hit"},
                    "cache": "warm", "phase": phase, "trial": trial, "elapsed_s": elapsed,
                    "parquet_bytes": 10, "decoded_rows": 20, "candidates": 1,
                    "empty_selections": 3, "fallback_groups": 0, "matches": 1,
                })
        summary, = summarize(list(reversed(records)))
        self.assertEqual((summary["scan_median_s"], summary["indexed_median_s"]), (20, 5))
        self.assertEqual((summary["paired_speedup_median"], summary["paired_speedup_min"],
                          summary["paired_speedup_max"]), (6, 2, 10))
        self.assertEqual(summary["empty_selections"], 3)
        with self.assertRaises(ValueError):
            summarize(records[:-1])


if __name__ == "__main__":
    unittest.main()
