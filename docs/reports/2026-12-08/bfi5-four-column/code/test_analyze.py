"""Key-free receipt, coverage and publication regressions for the analyzer."""

import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ANALYZER_PATH = Path(__file__).with_name("analyze.py")
CONTAINER_STATE = Path("/opt/cmake-foundation/state/workspaces/in-place")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def load_analyzer():
    spec = importlib.util.spec_from_file_location("four_column_analyzer", ANALYZER_PATH)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class CampaignFixture:
    def __init__(self, root, query_counts=(12, 12, 12, 24, 24)):
        self.root = root
        self.output = root / "state/workspaces/in-place/fixture/runs/run-test"
        self.output.mkdir(parents=True)
        self.receipt_path = root / "run.json"
        self.manifests = []
        self.records = []
        self.receipt = {
            "kind": "in-place-run",
            "status": "passed",
            "input": "/work/input",
            "output": str(CONTAINER_STATE / "fixture/runs/run-test"),
            "plan_sha256": digest(b"fixture plan"),
            "build_sha256": digest(b"fixture build"),
            "steps": [
                {"udf": "replay", "status": "passed"},
                {"udf": "campaign", "status": "passed"},
            ],
            "input_files": {},
            "artifacts": {},
        }
        datasets = []
        for source, count in zip(("01", "02", "03", "101", "102"), query_counts):
            synthetic = len(source) > 2
            directory = root / "input" / source
            directory.mkdir(parents=True)
            # Opaque test bytes, not workload keys or original-row oracles.
            workload = ("fixture workload " + source).encode()
            oracle = ("fixture oracle " + source).encode()
            (directory / "workload.bin").write_bytes(workload)
            (directory / "oracle.rows").write_bytes(oracle)
            if synthetic:
                (directory / "data.parquet").write_bytes(b"fixture parquet")
            manifest = {
                "id": source,
                "synthetic": synthetic,
                "rows": 10,
                "row_groups": 2,
                "row_group_rows": [6, 4],
                "four_chunk_bytes": 100,
                "workload_sha256": digest(workload),
                "oracle_sha256": digest(oracle),
                "queries": [
                    {
                        "query": query,
                        "column": query % 4,
                        "kind": "fixture",
                        "matches": int(source) + query,
                        "result_digest": digest(f"{source}/{query}".encode()),
                    }
                    for query in range(count)
                ],
            }
            self.manifests.append(manifest)
            write_json(directory / "cases.json", manifest)
            datasets.append(
                f"{source} /dataset/{source}.parquet /work/input/{source}"
            )
            for trial in range(1 if synthetic else 3):
                for arm in ("fidx", "bfi"):
                    self.records.append({
                        "source": source,
                        "synthetic": synthetic,
                        "trial": trial,
                        "arm": arm,
                        "record": {
                            "phase": "build",
                            "columns": 4,
                            "groups": 2,
                            "parquet_bytes": 100,
                            "elapsed_s": 2 if arm == "fidx" else 1,
                            "decode_materialize_s": 0.5,
                            "sidecar_file_bytes": 50,
                            "structures": {"exact": 2},
                        },
                    })
                for query in [None] + list(range(count)):
                    for cache in ("cold", "warm"):
                        for arm in ("scan", "fidx", "bfi"):
                            self.records.append({
                                "source": source,
                                "synthetic": synthetic,
                                "trial": trial,
                                "arm": arm,
                                "record": {
                                    "phase": "full_scan" if arm == "scan" else "indexed",
                                    "query": query,
                                    "cache": cache,
                                    "result_digest": (
                                        manifest["oracle_sha256"] if query is None
                                        else manifest["queries"][query]["result_digest"]
                                    ),
                                    "elapsed_s": 2 if arm == "fidx" else 1,
                                    "parquet_bytes": 100,
                                    "decoded_rows": 10,
                                    "candidates": 10,
                                    "fallback_groups": 0,
                                },
                            })
        (root / "input/datasets.txt").write_text(
            "\n".join(datasets) + "\n", encoding="utf-8"
        )
        write_json(root / "inputs.json", self.manifests)
        self.lock_inputs()
        self.verification = {
            "schema": 1,
            "datasets": 5,
            "cpu": 8,
            "real_generation_trials": 3,
            "real_filter_trials": 3,
            "exact_rows_verified": True,
        }
        self.save_verification()
        self.save_records()
    def lock_inputs(self):
        self.receipt["input_files"] = {
            str(path.relative_to(self.root / "input")): digest(path.read_bytes())
            for path in (self.root / "input").rglob("*") if path.is_file()
        }

    def lock_artifact(self, name):
        raw = (self.output / name).read_bytes()
        self.receipt["artifacts"][name] = {"bytes": len(raw), "sha256": digest(raw)}
        self.save_receipt()

    def save_receipt(self):
        write_json(self.receipt_path, self.receipt)

    def save_records(self):
        raw = "".join(json.dumps(row) + "\n" for row in self.records).encode()
        (self.output / "campaign.jsonl").write_bytes(raw)
        self.lock_artifact("campaign.jsonl")

    def save_verification(self):
        write_json(self.output / "verification.json", self.verification)
        self.lock_artifact("verification.json")

    def cli(self):
        return subprocess.run(
            [sys.executable, "-B", str(ANALYZER_PATH), str(self.receipt_path)],
            capture_output=True, text=True, check=False,
        )


class AnalyzerTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="analyzer-test-")
        self.addCleanup(self.scratch.cleanup)
        self.fixture = CampaignFixture(Path(self.scratch.name))

    def analyze(self):
        return load_analyzer().analyze(self.fixture.receipt_path)

    def assert_rejected(self, message):
        with self.assertRaisesRegex(ValueError, message):
            self.analyze()

    def test_cli_rejects_failed_receipt_with_complete_records(self):
        self.fixture.receipt["status"] = "failed"
        self.fixture.save_receipt()
        completed = self.fixture.cli()
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("passed in-place-run receipt", completed.stderr)
        self.assertFalse((self.fixture.root / "results.json").exists())

    def test_cli_rejects_tampered_artifact(self):
        path = self.fixture.output / "campaign.jsonl"
        path.write_bytes(path.read_bytes().replace(b'"elapsed_s": 2', b'"elapsed_s": 3', 1))
        completed = self.fixture.cli()
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("campaign.jsonl", completed.stderr)

    def test_cli_rejects_duplicate_synthetic_sources_preserving_count(self):
        replacements = [
            copy.deepcopy(item) for item in self.fixture.records
            if item["source"] == "101"
        ]
        self.fixture.records = [
            item for item in self.fixture.records if item["source"] != "102"
        ] + replacements
        self.fixture.save_records()
        self.assertEqual(len(self.fixture.records), 1024)
        completed = self.fixture.cli()
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("duplicate campaign record identity", completed.stderr)

    def test_cli_rejects_unexpected_phase(self):
        self.fixture.records[2]["record"]["phase"] = "unexpected"
        self.fixture.save_records()
        completed = self.fixture.cli()
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("unexpected campaign record identity", completed.stderr)

    def test_passed_receipt_is_importable_and_carries_binding(self):
        result = self.analyze()
        self.assertEqual(result["records_verified"], 1024)
        self.assertTrue(result["exact_row_oracles"])
        for field in ("plan_sha256", "build_sha256", "input_files"):
            self.assertEqual(result[field], self.fixture.receipt[field])
        self.assertEqual(
            result["receipt_sha256"], digest(self.fixture.receipt_path.read_bytes())
        )
        self.assertEqual(
            result["record_sha256"],
            self.fixture.receipt["artifacts"]["campaign.jsonl"]["sha256"],
        )
        self.assertEqual(
            result["verification_sha256"],
            self.fixture.receipt["artifacts"]["verification.json"]["sha256"],
        )
        self.assertFalse((self.fixture.root / "results.json").exists())

    def test_cli_preserves_success_output_and_publishes_result(self):
        completed = self.fixture.cli()
        self.assertEqual(completed.returncode, 0, completed.stderr)
        summary = json.loads(completed.stdout)
        self.assertEqual(summary, {
            "records_verified": 1024,
            "output": str(self.fixture.output),
            "real_rows": 30,
        })
        result = json.loads((self.fixture.root / "results.json").read_bytes())
        self.assertEqual(result, self.analyze())

    def test_rejected_evidence_does_not_replace_previous_cli_result(self):
        path = self.fixture.root / "results.json"
        previous = b'{"previous": true}\n'
        path.write_bytes(previous)
        self.fixture.receipt["status"] = "failed"
        self.fixture.save_receipt()
        self.assertNotEqual(self.fixture.cli().returncode, 0)
        self.assertEqual(path.read_bytes(), previous)
        self.assertEqual(list(path.parent.glob(".results.json.*")), [])

    def test_failed_receipt_is_rejected_before_artifact_or_input_reads(self):
        analyzer = load_analyzer()
        self.fixture.receipt["status"] = "failed"
        self.fixture.save_receipt()
        with mock.patch.object(analyzer, "checked_artifact") as artifact, \
                mock.patch.object(analyzer, "checked_inputs") as inputs:
            with self.assertRaisesRegex(ValueError, "passed in-place-run receipt"):
                analyzer.analyze(self.fixture.receipt_path)
        artifact.assert_not_called()
        inputs.assert_not_called()

    def test_kind_and_status_are_exact(self):
        for field, values in (
            ("kind", (None, "run", "in-place-build")),
            ("status", (None, "Passed", "pending", "failed", True)),
        ):
            original = self.fixture.receipt[field]
            for value in values:
                with self.subTest(field=field, value=value):
                    self.fixture.receipt[field] = value
                    self.fixture.save_receipt()
                    self.assert_rejected("passed in-place-run receipt")
            self.fixture.receipt[field] = original

    def test_expected_steps_must_be_unique_and_passed(self):
        original = copy.deepcopy(self.fixture.receipt["steps"])
        for steps in (
            original[:1],
            [original[1], original[0]],
            [original[0], original[0]],
            original + [original[1]],
            [{"udf": "replay", "status": "failed"}, original[1]],
            [original[0], {"udf": "campaign", "status": "pending"}],
            [original[0], {"udf": "campaign"}],
        ):
            with self.subTest(steps=steps):
                self.fixture.receipt["steps"] = steps
                self.fixture.save_receipt()
                self.assert_rejected("passed replay/campaign steps")

    def test_build_and_plan_digest_are_required(self):
        for field in ("plan_sha256", "build_sha256"):
            original = self.fixture.receipt[field]
            for value in (None, "", "not-a-sha256"):
                with self.subTest(field=field, value=value):
                    self.fixture.receipt[field] = value
                    self.fixture.save_receipt()
                    self.assert_rejected(field)
            self.fixture.receipt[field] = original

    def test_verification_artifact_tampering_is_rejected(self):
        path = self.fixture.output / "verification.json"
        path.write_bytes(path.read_bytes() + b" ")
        self.assert_rejected("verification.json")

    def test_artifact_hash_and_size_are_both_required(self):
        for name in ("campaign.jsonl", "verification.json"):
            original = self.fixture.receipt["artifacts"][name]
            for replacement in (
                {"bytes": original["bytes"] + 1, "sha256": original["sha256"]},
                {"bytes": original["bytes"], "sha256": "0" * 64},
                {"sha256": original["sha256"]},
                {"bytes": original["bytes"]},
                None,
            ):
                with self.subTest(name=name, replacement=replacement):
                    self.fixture.receipt["artifacts"][name] = replacement
                    self.fixture.save_receipt()
                    self.assert_rejected(name)
            self.fixture.receipt["artifacts"][name] = original

    def test_verification_claims_must_match_campaign_contract(self):
        for field, value in (
            ("schema", 2), ("schema", True), ("datasets", 4), ("cpu", 9),
            ("real_generation_trials", 1), ("real_filter_trials", 1),
            ("exact_rows_verified", False), ("exact_rows_verified", 1),
        ):
            with self.subTest(field=field, value=value):
                original = self.fixture.verification[field]
                self.fixture.verification[field] = value
                self.fixture.save_verification()
                self.assert_rejected("verification contract")
                self.fixture.verification[field] = original

    def test_input_file_drift_is_rejected_without_parsing_opaque_bytes(self):
        for name in (
            "01/cases.json", "01/workload.bin", "01/oracle.rows",
            "101/data.parquet", "datasets.txt",
        ):
            with self.subTest(name=name):
                path = self.fixture.root / "input" / name
                original = path.read_bytes()
                path.write_bytes(original + b"tampered")
                self.assert_rejected("input file hash mismatch")
                path.write_bytes(original)

    def test_required_input_lock_cannot_be_omitted(self):
        for name in ("01/cases.json", "01/workload.bin", "01/oracle.rows"):
            with self.subTest(name=name):
                original = self.fixture.receipt["input_files"].pop(name)
                self.fixture.save_receipt()
                self.assert_rejected("missing receipt input file")
                self.fixture.receipt["input_files"][name] = original

    def test_manifest_must_equal_receipt_bound_cases(self):
        self.fixture.manifests[0]["queries"][0]["matches"] += 1
        write_json(self.fixture.root / "inputs.json", self.fixture.manifests)
        self.assert_rejected("manifest disagrees with receipt-bound cases")

    def test_manifest_workload_and_oracle_hashes_must_match_receipt(self):
        manifest = self.fixture.manifests[0]
        for field in ("workload_sha256", "oracle_sha256"):
            with self.subTest(field=field):
                original = manifest[field]
                manifest[field] = "0" * 64
                write_json(self.fixture.root / "inputs.json", self.fixture.manifests)
                write_json(self.fixture.root / "input/01/cases.json", manifest)
                self.fixture.lock_inputs()
                self.fixture.save_receipt()
                self.assert_rejected("manifest input hash mismatch")
                manifest[field] = original

    def test_duplicate_manifest_sources_are_rejected(self):
        self.fixture.manifests[-1] = copy.deepcopy(self.fixture.manifests[-2])
        write_json(self.fixture.root / "inputs.json", self.fixture.manifests)
        self.assert_rejected("duplicate manifest source")

    def test_manifest_query_ordinals_are_exact(self):
        manifest = self.fixture.manifests[0]
        manifest["queries"][1]["query"] = 0
        write_json(self.fixture.root / "inputs.json", self.fixture.manifests)
        write_json(self.fixture.root / "input/01/cases.json", manifest)
        self.fixture.lock_inputs()
        self.fixture.save_receipt()
        self.assert_rejected("manifest query ordinal")

    def test_duplicate_synthetic_query_preserving_count_is_rejected(self):
        original_count = len(self.fixture.records)
        replacements = {
            (item["arm"], item["record"]["cache"]): copy.deepcopy(item)
            for item in self.fixture.records
            if item["source"] == "101" and item["record"].get("query") == 0
        }
        for index, item in enumerate(self.fixture.records):
            if item["source"] == "101" and item["record"].get("query") == 1:
                self.fixture.records[index] = replacements[
                    item["arm"], item["record"]["cache"]
                ]
        self.fixture.save_records()
        self.assertEqual(len(self.fixture.records), original_count)
        self.assert_rejected("duplicate campaign record identity")

    def test_missing_paired_query_cache_trial_and_arm_are_rejected(self):
        original = self.fixture.records
        predicates = (
            lambda item: item["source"] == "102" and item["record"].get("query") == 1,
            lambda item: item["source"] == "101" and item["record"].get("cache") == "warm",
            lambda item: item["source"] == "01" and item["trial"] == 2,
            lambda item: item["source"] == "102" and item["arm"] == "bfi",
        )
        for index, predicate in enumerate(predicates):
            with self.subTest(case=index):
                self.fixture.records = [item for item in original if not predicate(item)]
                self.fixture.save_records()
                self.assert_rejected("missing campaign record identities")

    def test_unexpected_source_arm_query_cache_and_trial_are_rejected(self):
        original = copy.deepcopy(self.fixture.records)
        index = next(
            i for i, item in enumerate(original)
            if item["source"] == "101" and item["record"].get("query") == 0
        )
        for target, field, value in (
            ("item", "source", "999"), ("item", "arm", "other"),
            ("item", "trial", 1), ("item", "trial", True),
            ("record", "query", 24), ("record", "query", -1),
            ("record", "query", True), ("record", "cache", "hot"),
            ("record", "phase", "indexed"),
        ):
            with self.subTest(target=target, field=field, value=value):
                self.fixture.records = copy.deepcopy(original)
                item = self.fixture.records[index]
                (item if target == "item" else item["record"])[field] = value
                self.fixture.save_records()
                self.assert_rejected("unexpected campaign record identity")

    def test_build_query_and_cache_are_not_filter_identities(self):
        for field, value in (("query", 0), ("cache", "cold")):
            with self.subTest(field=field):
                self.fixture.records[0]["record"][field] = value
                self.fixture.save_records()
                self.assert_rejected("unexpected campaign record identity")
                self.fixture.records[0]["record"].pop(field)

    def test_missing_record_identity_fields_are_rejected(self):
        original = copy.deepcopy(self.fixture.records)
        for target, field in (
            ("item", "source"), ("item", "arm"), ("item", "trial"),
            ("item", "synthetic"), ("record", "phase"),
            ("record", "query"), ("record", "cache"),
        ):
            with self.subTest(target=target, field=field):
                self.fixture.records = copy.deepcopy(original)
                item = self.fixture.records[2]
                (item if target == "item" else item["record"]).pop(field)
                self.fixture.save_records()
                self.assert_rejected("unexpected campaign record identity")

    def test_record_synthetic_flag_must_match_manifest(self):
        self.fixture.records[0]["synthetic"] = True
        self.fixture.save_records()
        self.assert_rejected("unexpected campaign record identity")

    def test_generation_and_oracle_checks_are_preserved(self):
        original = copy.deepcopy(self.fixture.records)
        for field, value, message in (
            ("columns", 3, "generation coverage"),
            ("groups", 1, "generation coverage"),
            ("parquet_bytes", 99, "same four chunks"),
        ):
            with self.subTest(field=field):
                self.fixture.records = copy.deepcopy(original)
                self.fixture.records[0]["record"][field] = value
                self.fixture.save_records()
                self.assert_rejected(message)
        self.fixture.records = copy.deepcopy(original)
        self.fixture.records[2]["record"]["result_digest"] = "0" * 64
        self.fixture.save_records()
        self.assert_rejected("independent row oracle")

    def test_bfi_fallback_is_rejected_for_synthetic_sources_too(self):
        item = next(
            item for item in self.fixture.records
            if item["source"] == "101" and item["arm"] == "bfi"
            and item["record"]["phase"] == "indexed"
        )
        item["record"]["fallback_groups"] = 1
        self.fixture.save_records()
        self.assert_rejected("unexpectedly failed open")

    def test_matrix_uses_each_manifest_query_count_and_synthetic_trial_count(self):
        self.fixture = CampaignFixture(self.fixture.root / "variable", (1, 2, 3, 2, 4))
        result = self.analyze()
        expected = sum(
            (1 if m["synthetic"] else 3) * (2 + 6 * (len(m["queries"]) + 1))
            for m in self.fixture.manifests
        )
        self.assertNotEqual(expected, 1024)
        self.assertEqual(result["records_verified"], expected)
        summaries = {(row["query"], row["cache"]): row for row in result["filtering"]}
        self.assertEqual(len(summaries), 8)
        self.assertEqual(
            summaries[2, "cold"]["case"]["sources"],
            [{"source": "03", **self.fixture.manifests[2]["queries"][2]}],
        )
        self.assertEqual(summaries[2, "cold"]["counts"]["scan"]["decoded_rows"], 10)

    def test_aggregate_case_contains_all_source_matches_and_digests(self):
        summary = next(
            row for row in self.analyze()["filtering"]
            if row["query"] == 0 and row["cache"] == "cold"
        )
        real = self.fixture.manifests[:3]
        self.assertEqual(summary["case"]["sources"], [
            {"source": m["id"], **m["queries"][0]} for m in real
        ])
        self.assertEqual(
            summary["case"]["matches"], sum(m["queries"][0]["matches"] for m in real)
        )
        self.assertNotIn("result_digest", summary["case"])

    def test_artifact_hashes_describe_the_single_parsed_byte_snapshots(self):
        analyzer = load_analyzer()
        original_read = Path.read_bytes
        reads = []

        def read(path):
            reads.append(path)
            return original_read(path)

        with mock.patch.object(Path, "read_bytes", read):
            result = analyzer.analyze(self.fixture.receipt_path)
        for name, field in (
            ("campaign.jsonl", "record_sha256"),
            ("verification.json", "verification_sha256"),
        ):
            path = self.fixture.output / name
            self.assertEqual(reads.count(path), 1)
            self.assertEqual(result[field], digest(original_read(path)))

    def test_receipt_paths_cannot_escape_their_mapped_roots(self):
        for field, value in (
            ("input", "/work/../outside"),
            ("output", str(CONTAINER_STATE / "../outside")),
        ):
            with self.subTest(field=field):
                original = self.fixture.receipt[field]
                self.fixture.receipt[field] = value
                self.fixture.save_receipt()
                self.assert_rejected("receipt path")
                self.fixture.receipt[field] = original
        self.fixture.receipt["input_files"]["../outside"] = digest(b"outside")
        self.fixture.save_receipt()
        self.assert_rejected("input file path")


class AtomicResultTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="analyzer-atomic-")
        self.addCleanup(self.scratch.cleanup)
        self.path = Path(self.scratch.name) / "results.json"
        self.previous = b'{"previous": true}\n'
        self.path.write_bytes(self.previous)
        self.analyzer = load_analyzer()

    def assert_previous_preserved(self):
        self.assertEqual(self.path.read_bytes(), self.previous)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])

    def test_serialization_failure_preserves_previous_result(self):
        with self.assertRaises(TypeError):
            self.analyzer.write_results_atomic(self.path, {"invalid": {1}})
        self.assert_previous_preserved()

    def test_temporary_file_creation_failure_preserves_previous_result(self):
        with mock.patch.object(
            self.analyzer.tempfile, "NamedTemporaryFile", side_effect=OSError("open failed")
        ):
            with self.assertRaisesRegex(OSError, "open failed"):
                self.analyzer.write_results_atomic(self.path, {"new": True})
        self.assert_previous_preserved()

    def test_partial_write_and_close_failures_preserve_previous_result(self):
        create = tempfile.NamedTemporaryFile
        for failure in ("write", "short write", "close"):
            with self.subTest(failure=failure):
                def failing_file(*args, **kwargs):
                    raw = create(*args, **kwargs)

                    class File:
                        name = raw.name

                        def __enter__(self):
                            return self

                        def write(self, data):
                            if failure in ("write", "short write"):
                                raw.write(data[:1])
                                if failure == "write":
                                    raise OSError("write failed")
                                return 1
                            return raw.write(data)

                        def __exit__(self, exc_type, exc, traceback):
                            raw.close()
                            if failure == "close" and exc_type is None:
                                raise OSError("close failed")

                    return File()

                with mock.patch.object(
                    self.analyzer.tempfile, "NamedTemporaryFile", side_effect=failing_file
                ):
                    with self.assertRaises(OSError):
                        self.analyzer.write_results_atomic(self.path, {"new": True})
                self.assert_previous_preserved()

    def test_replace_failure_preserves_previous_result(self):
        with mock.patch.object(
            self.analyzer.os, "replace", side_effect=OSError("replace failed")
        ):
            with self.assertRaisesRegex(OSError, "replace failed"):
                self.analyzer.write_results_atomic(self.path, {"new": True})
        self.assert_previous_preserved()

    def test_only_complete_closed_same_directory_file_is_published(self):
        create = tempfile.NamedTemporaryFile
        replace = os.replace
        result = {"new": True}
        files = []

        def create_file(*args, **kwargs):
            self.assertFalse(kwargs["delete"])
            file = create(*args, **kwargs)
            files.append(file)
            return file

        def publish(source, destination):
            source = Path(source)
            self.assertEqual(source.parent, self.path.parent)
            self.assertNotEqual(source, self.path)
            self.assertEqual(self.path.read_bytes(), self.previous)
            self.assertEqual(json.loads(source.read_bytes()), result)
            self.assertTrue(files[0].closed)
            replace(source, destination)

        with mock.patch.object(self.analyzer.os, "replace", side_effect=publish) as call, \
                mock.patch.object(
                    self.analyzer.tempfile, "NamedTemporaryFile", side_effect=create_file
                ):
            self.analyzer.write_results_atomic(self.path, result)
        call.assert_called_once()
        self.assertEqual(json.loads(self.path.read_bytes()), result)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])


class AdaptiveSelectionTest(unittest.TestCase):
    def test_builder_and_finalized_column_choices_are_both_required(self):
        with tempfile.TemporaryDirectory() as directory:
            fixture = CampaignFixture(Path(directory), (1, 1, 1, 1, 1))
            analyzer = load_analyzer()
            expected = [{"column": c, "group": g, "encoding": e}
                        for c in range(4) for g, e in enumerate((1, 2))]
            manifests = {m["id"]: m for m in fixture.manifests}
            for source in ("101", "102"):
                manifests[source]["synthetic_assertions"] = {
                    "expected_bfi_structures": expected}
            builds = [r["record"] for r in fixture.records
                      if r["source"] in ("101", "102") and r["arm"] == "bfi"
                      and r["record"]["phase"] == "build"]
            for build in builds:
                build["adaptive_groups"] = copy.deepcopy(expected)
                build["structures"] = [{"ordinal": c, "structure": 2} for c in range(4)]
            analyzer.verify_records(fixture.records, manifests)
            builds[0]["adaptive_groups"][0]["encoding"] = 2
            with self.assertRaisesRegex(ValueError, "adaptive payload"):
                analyzer.verify_records(fixture.records, manifests)
            builds[0]["adaptive_groups"] = copy.deepcopy(expected)
            builds[0]["structures"][0]["structure"] = 1
            with self.assertRaisesRegex(ValueError, "column finalization"):
                analyzer.verify_records(fixture.records, manifests)


if __name__ == "__main__":
    unittest.main()
