#!/usr/bin/env python3
"""Run batched and isolated native replay trials with exact oracle checks."""

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import platform
import resource
import statistics
import struct
import subprocess
import time


def snapshot(path):
    stat = path.stat()
    return [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns]


def provenance(replay, cpu):
    def capture(command):
        try:
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            return {"exit_code": result.returncode, "stdout": result.stdout, "stderr": result.stderr}
        except (OSError, subprocess.TimeoutExpired) as error:
            return {"unavailable": str(error)}

    root = Path(__file__).resolve().parents[1]
    cache = replay.parent / "CMakeCache.txt"
    build = {"cache_sha256": digest(cache) if cache.is_file() else None,
             "compiler_configuration": {}, "target_flags": {}}
    for file in sorted((replay.parent / "CMakeFiles").glob("*/CMake*Compiler.cmake")):
        build["compiler_configuration"][file.name] = file.read_text()
    for name in ("fidx-parquet-replay", "fidx"):
        flags = replay.parent / "CMakeFiles" / f"{name}.dir" / "flags.make"
        if flags.is_file():
            build["target_flags"][name] = flags.read_text()
    if not build["compiler_configuration"] or not build["target_flags"]:
        build["unavailable"] = "compiler identity or flags not found beside the executable"
    governor = Path(f"/sys/devices/system/cpu/cpu{cpu}/cpufreq/scaling_governor")
    return {
        "replay_sha256": digest(replay), "build": build,
        "source_commit": capture(["git", "-C", str(root), "rev-parse", "HEAD"]),
        "source_diff": capture(["git", "-C", str(root), "diff", "HEAD"]),
        "benchmark_source_sha256": {file.name: digest(file) for file in
                                   sorted(Path(__file__).parent.glob("*.py"))},
        "host": platform.uname()._asdict(), "cpu_topology": capture(["lscpu", "-J"]),
        "parent_affinity": sorted(os.sched_getaffinity(0)), "worker_affinity": [cpu],
        "numa_policy": capture(["numactl", "--show"]),
        "governor": governor.read_text().strip() if governor.is_file() else "unavailable",
    }


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            result.update(chunk)
    return result.hexdigest()


def json_lines(path):
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()]


def run(command, output, stem, cpu):
    stdout, stderr = output / f"{stem}.jsonl", output / f"{stem}.err"
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    began = time.monotonic()
    timed_out = False
    with stdout.open("x") as out, stderr.open("x") as err:
        try:
            result = subprocess.run(["taskset", "-c", str(cpu), *map(str, command)],
                                    stdout=out, stderr=err, timeout=3600)
        except subprocess.TimeoutExpired:
            timed_out = True
            result = None
            err.write("benchmark subprocess exceeded its 3600-second deadline\n")
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    receipt = {
        "stem": stem, "cpu": cpu, "exit_code": None if timed_out else result.returncode,
        "timed_out": timed_out,
        "wall_s": time.monotonic() - began,
        "user_cpu_s": after.ru_utime - before.ru_utime,
        "system_cpu_s": after.ru_stime - before.ru_stime,
    }
    with (output / "receipts.jsonl").open("a") as file:
        file.write(json.dumps(receipt) + "\n")
    if timed_out or result.returncode:
        raise RuntimeError(f"{stem} failed; inspect {stderr}")
    print(json.dumps(receipt), flush=True)
    return json_lines(stdout)


def load_cases(directory):
    manifest = json.loads((directory / "cases.json").read_text())
    cases = manifest["queries"]
    if not cases or [case["query"] for case in cases] != list(range(len(cases))):
        raise ValueError("case manifest has missing or unordered query ordinals")
    oracle = (directory / "oracle.rows").read_bytes()
    if len(oracle) % 12 or hashlib.sha256(oracle).hexdigest() != manifest["oracle_sha256"]:
        raise ValueError("case manifest disagrees with oracle identity")
    per_query = [hashlib.sha256() for _ in cases]
    counts = Counter()
    previous = None
    for query, group, row in struct.iter_unpack("<III", oracle):
        position = (query, group, row)
        if query >= len(cases) or (previous is not None and previous >= position):
            raise ValueError("invalid oracle row ordering")
        previous = position
        per_query[query].update(struct.pack("<III", query, group, row))
        counts[query] += 1
    for case, checksum in zip(cases, per_query):
        if case["matches"] != counts[case["query"]]:
            raise ValueError("case match count disagrees with oracle")
        case["result_digest"] = checksum.hexdigest()
    # One representative per predicate combination and hit/miss category.
    isolated = {}
    for case in cases:
        signature = (tuple(case["columns"]), case["kind"])
        isolated.setdefault(signature, case)
    return manifest, list(isolated.values())


def check_replay(rows, cases, selected, source, trial):
    expected = {(phase, cache) for phase in ("full_scan", "indexed")
                for cache in ("cold", "warm")}
    if len(rows) != 4 or {(row["phase"], row["cache"]) for row in rows} != expected:
        raise ValueError("replay did not produce the four scan/index cache records")
    matches = sum(case["matches"] for case in cases["queries"])
    checksum = cases["oracle_sha256"]
    if selected is not None:
        matches, checksum = selected["matches"], selected["result_digest"]
    for row in rows:
        if row["matches"] != matches or row["result_digest"] != checksum:
            raise ValueError("replay does not exactly match the source oracle")
        expected_count = len(cases["queries"]) if selected is None else 1
        if row["queries"] != expected_count:
            raise ValueError("replay did not execute the declared query count")
        expected_query = None if selected is None else selected["query"]
        if row["query"] != expected_query:
            raise ValueError("replay returned the wrong query ordinal")
        row.update(source=source, trial=trial, scope="batch" if selected is None else "isolated",
                   case=None if selected is None else selected)
    return rows


def summarize(records):
    groups = {}
    for row in records:
        case = row["case"]
        label = "batch" if case is None else (
            " AND ".join(case["columns"]) + " / " + case["kind"])
        key = (row["source"], label, row["cache"])
        groups.setdefault(key, {"full_scan": [], "indexed": []})[row["phase"]].append(row)
    summaries = []
    for (source, label, cache), arms in groups.items():
        scan = sorted(arms["full_scan"], key=lambda row: row["trial"])
        index = sorted(arms["indexed"], key=lambda row: row["trial"])
        if [row["trial"] for row in scan] != [row["trial"] for row in index]:
            raise ValueError("unpaired scan/index trials")
        speeds = [a["elapsed_s"] / b["elapsed_s"] for a, b in zip(scan, index)]
        summaries.append({
            "source": source, "case": label, "cache": cache, "trials": len(scan),
            "scan_median_s": statistics.median(row["elapsed_s"] for row in scan),
            "indexed_median_s": statistics.median(row["elapsed_s"] for row in index),
            "paired_speedup_median": statistics.median(speeds),
            "paired_speedup_min": min(speeds), "paired_speedup_max": max(speeds),
            "scan_parquet_bytes": scan[0]["parquet_bytes"],
            "indexed_parquet_bytes": index[0]["parquet_bytes"],
            "scan_decoded_rows": scan[0]["decoded_rows"],
            "indexed_decoded_rows": index[0]["decoded_rows"],
            "indexed_candidates": index[0]["candidates"],
            "empty_selections": index[0]["empty_selections"],
            "fallback_groups": index[0]["fallback_groups"],
            "matches": index[0]["matches"],
        })
    return summaries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--replay", type=Path, required=True)
    parser.add_argument("--dataset", nargs=2, action="append", required=True,
                        metavar=("PARQUET", "WORKLOAD_DIR"))
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cpu", type=int, required=True)
    parser.add_argument("--trials", type=int, default=3)
    parser.add_argument("--batch-only", action="store_true")
    args = parser.parse_args()
    args.replay = args.replay.resolve(strict=True)
    if args.trials < 1 or args.cpu not in os.sched_getaffinity(0):
        parser.error("trials must be positive and CPU must belong to current affinity")
    os.umask(0o077)
    args.output.mkdir(mode=0o700)
    environment = provenance(args.replay, args.cpu)
    datasets, builds, records = [], [], []
    for number, (parquet, directory) in enumerate(args.dataset, 1):
        source = f"{number:02d}"
        parquet, directory = Path(parquet), Path(directory)
        manifest, isolated = load_cases(directory)
        source_snapshot = snapshot(parquet)
        source_digest = digest(parquet)
        with (directory / "workload.bin").open("rb") as file:
            header = file.read(36)
        if (header[:4] not in (b"FBW1", b"FBW2") or len(header) != 36 or
                source_digest != manifest["source_sha256"] or
                header[4:].hex() != source_digest or snapshot(parquet) != source_snapshot):
            raise ValueError("Parquet, workload and manifest source identities disagree")
        sidecar = args.output / f"index-{source}.fidx"
        builds.extend(dict(row, source=source) for row in run(
            [args.replay, "build", parquet, directory, "--sidecar", sidecar],
            args.output, f"build-{source}", args.cpu))
        parquet_stat = parquet.stat()
        datasets.append({
            "source": source, "parquet": str(parquet), "workload": str(directory),
            "logical_bytes": parquet_stat.st_size,
            "allocated_bytes": parquet_stat.st_blocks * 512,
            "workload_sha256": digest(directory / "workload.bin"),
            "manifest": manifest, "isolated_cases": [] if args.batch_only else isolated,
            "source_snapshot": source_snapshot,
        })
    for trial in range(1, args.trials + 1):
        order = datasets if trial % 2 else list(reversed(datasets))
        for dataset in order:
            source = dataset["source"]
            command = [args.replay, "both", dataset["parquet"], dataset["workload"],
                       "--sidecar", args.output / f"index-{source}.fidx"]
            selections = [None, *dataset["isolated_cases"]]
            for selected in selections:
                suffix = "batch" if selected is None else f"q{selected['query']:04d}"
                rows = run(command + ([] if selected is None else ["--query", selected["query"]]),
                           args.output, f"trial-{trial}-{source}-{suffix}", args.cpu)
                records.extend(check_replay(rows, dataset["manifest"], selected, source, trial))
                if snapshot(Path(dataset["parquet"])) != dataset["source_snapshot"]:
                    raise ValueError("Parquet snapshot changed during benchmark")
    result = {
        "schema": "fidx-real-benchmark/v2", "cpu": args.cpu, "trials": args.trials,
        "replay_sha256": digest(args.replay), "datasets": datasets, "builds": builds,
        "provenance": environment,
        "replay_records": records, "summaries": summarize(records),
    }
    if digest(args.replay) != environment["replay_sha256"]:
        raise ValueError("replay executable changed during benchmark")
    (args.output / "results.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"PASS: {len(records)} replay records with exact oracle parity", flush=True)


if __name__ == "__main__":
    main()
