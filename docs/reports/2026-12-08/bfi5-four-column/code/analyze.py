"""Independently verify successful CF records and aggregate paired trials."""

from collections import defaultdict
import hashlib
import json
import os
from pathlib import Path
import statistics
import sys
import tempfile


REAL_TRIALS = 3
SYNTHETIC_TRIALS = 1
FILTER_PHASES = {"scan": "full_scan", "fidx": "indexed", "bfi": "indexed"}
CACHES = ("cold", "warm")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def require_digest(value, label):
    if (not isinstance(value, str) or len(value) != 64
            or any(c not in "0123456789abcdef" for c in value)):
        raise ValueError("invalid SHA-256 for " + label)
    return value


def file_digest(path):
    result = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(8 << 20), b""):
            result.update(chunk)
    return result.hexdigest()


def mapped_receipt_path(value, container_root, local_root):
    if not isinstance(value, str):
        raise ValueError("missing receipt path")
    try:
        relative = Path(value).relative_to(container_root)
    except ValueError as error:
        raise ValueError("invalid receipt path") from error
    path = local_root / relative
    if ".." in relative.parts:
        raise ValueError("receipt path escapes mapped root")
    try:
        path.resolve().relative_to(local_root.resolve())
    except ValueError as error:
        raise ValueError("receipt path escapes mapped root") from error
    return path


def checked_artifact(output, artifacts, name):
    metadata = artifacts.get(name)
    if (not isinstance(metadata, dict) or type(metadata.get("bytes")) is not int
            or metadata["bytes"] < 0):
        raise ValueError("missing or invalid receipt artifact " + name)
    expected = require_digest(metadata.get("sha256"), name)
    data = (output / name).read_bytes()
    actual = sha256(data)
    if len(data) != metadata["bytes"] or actual != expected:
        raise ValueError("receipt artifact size/hash mismatch: " + name)
    return data, actual


def checked_inputs(input_root, input_files, manifests):
    if not isinstance(input_files, dict):
        raise ValueError("missing receipt input files")
    by_source = {}
    for manifest in manifests:
        source = manifest["id"]
        if (not isinstance(source, str) or not source.isascii() or not source.isdigit()
                or type(manifest["synthetic"]) is not bool
                or manifest["synthetic"] != (len(source) > 2)):
            raise ValueError("invalid manifest source identity")
        if source in by_source:
            raise ValueError("duplicate manifest source")
        by_source[source] = manifest
        names = ["cases.json", "workload.bin", "oracle.rows"]
        if manifest["synthetic"]:
            names.append("data.parquet")
        for name in names:
            if source + "/" + name not in input_files:
                raise ValueError("missing receipt input file: " + source + "/" + name)
    if "datasets.txt" not in input_files:
        raise ValueError("missing receipt input file: datasets.txt")
    if (len(by_source) != 5
            or sum(not m["synthetic"] for m in manifests) != 3):
        raise ValueError("manifest campaign requires three real and two synthetic sources")

    cases = {}
    for name, expected in input_files.items():
        relative = Path(name)
        path = input_root / relative
        if relative.is_absolute() or not relative.parts or ".." in relative.parts:
            raise ValueError("invalid receipt input file path")
        try:
            path.resolve().relative_to(input_root.resolve())
        except ValueError as error:
            raise ValueError("invalid receipt input file path") from error
        require_digest(expected, "input file")
        if name.endswith("/cases.json"):
            data = path.read_bytes()
            actual = sha256(data)
        else:
            actual = file_digest(path)
        if actual != expected:
            raise ValueError("receipt input file hash mismatch: " + name)
        if name.endswith("/cases.json"):
            cases[name] = json.loads(data)

    for source, manifest in by_source.items():
        if manifest != cases[source + "/cases.json"]:
            raise ValueError("manifest disagrees with receipt-bound cases: " + source)
        for field, name in (("workload_sha256", "workload.bin"),
                            ("oracle_sha256", "oracle.rows")):
            if manifest[field] != input_files[source + "/" + name]:
                raise ValueError("manifest input hash mismatch: " + source + "/" + name)
        if (len(manifest["row_group_rows"]) != manifest["row_groups"]
                or sum(manifest["row_group_rows"]) != manifest["rows"]):
            raise ValueError("manifest row-group coverage is inconsistent")
        for ordinal, query in enumerate(manifest["queries"]):
            if type(query["query"]) is not int or query["query"] != ordinal:
                raise ValueError("invalid manifest query ordinal")
            require_digest(query["result_digest"], "manifest query result")
    return by_source


def expected_identities(manifests):
    expected = set()
    for manifest in manifests:
        source = manifest["id"]
        trials = SYNTHETIC_TRIALS if manifest["synthetic"] else REAL_TRIALS
        for trial in range(trials):
            for arm in ("fidx", "bfi"):
                expected.add(("build", source, trial, arm, None, None))
            for query in [None] + list(range(len(manifest["queries"]))):
                for cache in CACHES:
                    for arm, phase in FILTER_PHASES.items():
                        expected.add((phase, source, trial, arm, query, cache))
    return expected


def verify_records(records, by_source):
    expected = expected_identities(by_source.values())
    seen = set()
    builds, filters = defaultdict(dict), defaultdict(dict)
    for item in records:
        source, arm, trial = item.get("source"), item.get("arm"), item.get("trial")
        row = item.get("record")
        if (not isinstance(source, str) or source not in by_source
                or not isinstance(arm, str) or type(trial) is not int
                or not isinstance(row, dict)
                or item.get("synthetic") is not by_source[source]["synthetic"]):
            raise ValueError("unexpected campaign record identity")
        phase, query, cache = row.get("phase"), row.get("query"), row.get("cache")
        if (not isinstance(phase, str)
                or (query is not None and type(query) is not int)
                or (cache is not None and not isinstance(cache, str))
                or (phase != "build" and "query" not in row)):
            raise ValueError("unexpected campaign record identity")
        identity = (phase, source, trial, arm, query, cache)
        if identity not in expected:
            raise ValueError("unexpected campaign record identity")
        if identity in seen:
            raise ValueError("duplicate campaign record identity")
        seen.add(identity)
        manifest = by_source[source]
        if phase == "build":
            if row["columns"] != 4 or row["groups"] != manifest["row_groups"]:
                raise ValueError("incomplete generation coverage")
            if row["parquet_bytes"] != manifest["four_chunk_bytes"]:
                raise ValueError("generation did not read exactly the same four chunks")
            assertions = manifest.get("synthetic_assertions")
            if arm == "bfi" and assertions:
                adaptive = row.get("adaptive_groups", [])
                expected_groups = [
                    {key: group[key] for key in ("column", "group", "encoding")}
                    for group in assertions["expected_bfi_structures"]
                ]
                key = lambda group: (group["column"], group["group"])
                if sorted(adaptive, key=key) != sorted(expected_groups, key=key):
                    raise ValueError("native adaptive payload selection disagrees with fixture")
                # BFI5 finalization chooses one encoding for the whole column.
                # Any abandoned RG causes exact RG values to be converted to SBBF.
                structures = row["structures"]
                if (len(structures) != 4
                        or {s["ordinal"] for s in structures} != set(range(4))
                        or any(s["structure"] != 2 for s in structures)):
                    raise ValueError("native column finalization disagrees with fixture")
            builds[source, trial][arm] = row
        else:
            if arm == "bfi" and row["fallback_groups"]:
                raise ValueError("built four-column BFI5 unexpectedly failed open")
            oracle = (manifest["oracle_sha256"] if query is None
                      else manifest["queries"][query]["result_digest"])
            if row["result_digest"] != oracle:
                raise ValueError("result digest disagrees with independent row oracle")
            filters[source, trial, query, cache][arm] = row
    if seen != expected:
        raise ValueError(f"missing campaign record identities: {len(expected - seen)}")
    return builds, filters


def analyze(receipt_path):
    """Return verified results without publishing or dispatching a campaign."""
    receipt_path = Path(receipt_path).resolve()
    root = receipt_path.parent
    receipt_bytes = receipt_path.read_bytes()
    receipt = json.loads(receipt_bytes)
    if receipt.get("kind") != "in-place-run" or receipt.get("status") != "passed":
        raise ValueError("analysis requires a passed in-place-run receipt")
    steps = receipt.get("steps")
    if (not isinstance(steps, list) or len(steps) != 2
            or any(not isinstance(step, dict) for step in steps)
            or [step.get("udf") for step in steps] != ["replay", "campaign"]
            or any(step.get("status") != "passed" for step in steps)):
        raise ValueError("analysis requires passed replay/campaign steps")
    for field in ("plan_sha256", "build_sha256"):
        require_digest(receipt.get(field), field)
    output = mapped_receipt_path(
        receipt.get("output"), "/opt/cmake-foundation/state/workspaces/in-place",
        root / "state/workspaces/in-place",
    )
    input_root = mapped_receipt_path(receipt.get("input"), "/work", root)
    artifacts = receipt.get("artifacts")
    if not isinstance(artifacts, dict):
        raise ValueError("missing receipt artifacts")
    # Parse and report the same bytes whose receipt binding was checked.
    campaign_bytes, campaign_sha256 = checked_artifact(output, artifacts, "campaign.jsonl")
    verification_bytes, verification_sha256 = checked_artifact(
        output, artifacts, "verification.json"
    )
    verification = json.loads(verification_bytes)
    contract = {
        "schema": 1, "datasets": 5, "cpu": 8,
        "real_generation_trials": REAL_TRIALS,
        "real_filter_trials": REAL_TRIALS, "exact_rows_verified": True,
    }
    if (not isinstance(verification, dict)
            or any(type(verification.get(k)) is not type(v) or verification[k] != v
                   for k, v in contract.items())):
        raise ValueError("verification contract disagrees with expected campaign")
    inputs_bytes = (root / "inputs.json").read_bytes()
    manifests = json.loads(inputs_bytes)
    if not isinstance(manifests, list):
        raise ValueError("input manifests must be a list")
    by_source = checked_inputs(input_root, receipt.get("input_files"), manifests)
    records = [json.loads(line) for line in campaign_bytes.splitlines()]
    builds, filters = verify_records(records, by_source)
    real = [m for m in manifests if not m["synthetic"]]
    generation = []
    storage = []
    for manifest in real:
        source = manifest["id"]
        pairs = [builds[source, t] for t in range(REAL_TRIALS)]
        generation.append({
            "source": source,
            "fidx_median_s": statistics.median(p["fidx"]["elapsed_s"] for p in pairs),
            "bfi_median_s": statistics.median(p["bfi"]["elapsed_s"] for p in pairs),
            "bfi_over_fidx_paired": [
                p["bfi"]["elapsed_s"] / p["fidx"]["elapsed_s"] for p in pairs
            ],
            "four_chunk_bytes": manifest["four_chunk_bytes"],
            "fidx_decode_median_s": statistics.median(
                p["fidx"]["decode_materialize_s"] for p in pairs
            ),
            "bfi_decode_median_s": statistics.median(
                p["bfi"]["decode_materialize_s"] for p in pairs
            ),
        })
        pair = pairs[-1]
        storage.append({
            "source": source, "rows": manifest["rows"],
            "row_groups": manifest["row_groups"],
            "fidx_bytes": pair["fidx"]["sidecar_file_bytes"],
            "bfi_bytes": pair["bfi"]["sidecar_file_bytes"],
            "bfi_structures": pair["bfi"]["structures"],
        })
    summaries = []
    query_count = max(len(m["queries"]) for m in real)
    for query in [None] + list(range(query_count)):
        sources = [m for m in real if query is None or query < len(m["queries"])]
        case = None
        if query is not None:
            case = {
                "query": query,
                "matches": sum(m["queries"][query]["matches"] for m in sources),
                "sources": [{"source": m["id"], **m["queries"][query]} for m in sources],
            }
        for cache in CACHES:
            totals = []
            for trial in range(REAL_TRIALS):
                total = {}
                for arm in FILTER_PHASES:
                    rows = [filters[m["id"], trial, query, cache][arm] for m in sources]
                    total[arm] = {
                        "elapsed_s": sum(r["elapsed_s"] for r in rows),
                        "parquet_bytes": sum(r["parquet_bytes"] for r in rows),
                        "decoded_rows": sum(r["decoded_rows"] for r in rows),
                        "candidates": sum(r["candidates"] for r in rows),
                        "fallback_groups": sum(r["fallback_groups"] for r in rows),
                    }
                totals.append(total)
            summaries.append({
                "query": query, "case": case, "cache": cache,
                "sources": [m["id"] for m in sources],
                "median_s": {
                    arm: statistics.median(t[arm]["elapsed_s"] for t in totals)
                    for arm in FILTER_PHASES
                },
                "bfi_over_fidx_paired": [
                    t["bfi"]["elapsed_s"] / t["fidx"]["elapsed_s"] for t in totals
                ],
                "counts": {
                    arm: {key: value for key, value in totals[0][arm].items()
                          if key != "elapsed_s"} for arm in FILTER_PHASES
                },
            })
    return {
        "schema": 1, "real_rows": sum(m["rows"] for m in real),
        "real_row_groups": sum(m["row_groups"] for m in real),
        "records_verified": len(records), "generation": generation,
        "storage": storage, "filtering": summaries,
        "record_sha256": campaign_sha256,
        "verification_sha256": verification_sha256,
        "receipt_sha256": sha256(receipt_bytes), "inputs_sha256": sha256(inputs_bytes),
        "plan_sha256": receipt["plan_sha256"], "build_sha256": receipt["build_sha256"],
        "input_files": receipt["input_files"], "run_output": str(output),
        "exact_row_oracles": True, "paired_generation_trials": REAL_TRIALS,
        "paired_filter_trials": REAL_TRIALS,
    }


def write_results_atomic(path, result):
    """Publish a complete result, preserving the previous file on failure."""
    path = Path(path)
    data = (json.dumps(result, indent=2, allow_nan=False) + "\n").encode("utf-8")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", dir=path.parent, prefix="." + path.name + ".", delete=False
        ) as file:
            temporary = Path(file.name)
            if file.write(data) != len(data):
                raise OSError("short write of analyzed results")
        os.replace(temporary, path)
    finally:
        if temporary is not None:
            try:
                temporary.unlink()
            except FileNotFoundError:
                pass


def main():
    if len(sys.argv) != 2:
        raise ValueError("usage: analyze.py RECEIPT")
    receipt_path = Path(sys.argv[1]).resolve()
    result = analyze(receipt_path)
    write_results_atomic(receipt_path.parent / "results.json", result)
    print(json.dumps({
        "records_verified": result["records_verified"], "output": result["run_output"],
        "real_rows": result["real_rows"],
    }))


if __name__ == "__main__":
    main()
