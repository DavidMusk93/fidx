#!/usr/bin/env python3
"""Generate, validate, or explicitly run a local Flowkit v1 bloom/fidx comparison."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


OWNED_FLAGS = (
    "--parquet", "--sidecar-dir", "--queries", "--library", "--strategy",
    "--cache", "--repeats", "--auto-bench", "--output",
    "--expected-parquet-sha256", "--expected-query-sha256", "--derived-pages", "--derived-pages-sha256",
    "--fidx-uri-first",
)
SCRATCH_CLI = Path(__file__).resolve().parent / "auto-bench-target/release/auto-bench"


def file_path(path: Path) -> Path:
    path = path.resolve(strict=True)
    if not path.is_file():
        raise ValueError(f"not a file: {path}")
    return path


def executable(command: str) -> Path:
    found = shutil.which(command)
    if found is None:
        raise ValueError(f"executable not found: {command}")
    # Preserve a virtualenv's argv[0] even when its python is a symlink.
    return Path(os.path.abspath(found))


def sha256_file(path: Path) -> str:
    with path.open("rb") as data:
        return hashlib.file_digest(data, "sha256").hexdigest()


def sidecar_identity(root: Path) -> dict:
    entries = []
    for path in sorted(root.rglob("*")):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise ValueError(f"sidecar tree contains a symlink or special file: {path}")
        if path.is_file():
            entries.append([path.relative_to(root).as_posix(), sha256_file(path)])
    encoded = json.dumps(entries, separators=(",", ":"), ensure_ascii=True).encode("ascii")
    return {
        "path": str(root),
        "files": len(entries),
        "tree_sha256": hashlib.sha256(encoded).hexdigest(),
    }


def read_affinity() -> str:
    with Path("/proc/self/status").open(encoding="ascii") as status:
        for line in status:
            key, _, value = line.partition(":")
            if key == "Cpus_allowed_list":
                return value.strip()
    raise ValueError("cannot read Cpus_allowed_list from /proc/self/status")


def make_manifest(args: argparse.Namespace) -> dict:
    if not re.fullmatch("[0-9a-fA-F]{64}", args.expected_result_digest):
        raise ValueError("--expected-result-digest must be a 64-character hex digest")
    if args.sample_interval_ms >= args.timeout_ms:
        raise ValueError("--sample-interval-ms must be smaller than --timeout-ms")
    for token in args.bench_arg:
        option = token.partition("=")[0]
        if option.startswith("--") and any(flag.startswith(option) for flag in OWNED_FLAGS):
            raise ValueError(f"--bench-arg cannot override or abbreviate an owned flag: {token}")

    repo = args.repo.resolve(strict=True)
    sidecar_dir = args.sidecar_dir.resolve(strict=True)
    if not repo.is_dir() or not sidecar_dir.is_dir():
        raise ValueError("--repo and --sidecar-dir must be directories")
    script = file_path(repo / args.bench_script)
    parquet = file_path(args.parquet)
    queries = file_path(args.queries)
    library = file_path(args.library)
    python = executable(args.python)
    arms = [("bloom", "bloom", sidecar_dir)]
    if args.fidx_arm:
        for entry in args.fidx_arm:
            arm, sep, path = entry.partition("=")
            if not sep or not re.fullmatch(r"[a-z0-9][a-z0-9_-]*", arm) or any(
                arm == present[0] for present in arms
            ):
                raise ValueError(f"expected unique lowercase --fidx-arm ID=DIRECTORY: {entry}")
            arm_root = Path(path).resolve(strict=True)
            if not arm_root.is_dir():
                raise ValueError(f"not a sidecar directory: {arm_root}")
            arms.append((arm, "fidx", arm_root))
    else:
        arms.append(("fidx", "fidx", sidecar_dir))
    if args.only_fidx:
        arms = arms[1:]
        if len(arms) < 2:
            raise ValueError("--only-fidx requires at least two --fidx-arm entries")
    directories = {}
    for entry in args.fidx_arm_pages:
        arm, sep, path = entry.partition("=")
        if not sep or arm in directories or not any(a[0] == arm and a[1] == "fidx" for a in arms):
            raise ValueError(f"expected an existing unique FIDX arm in --fidx-arm-pages ID=FILE: {entry}")
        directories[arm] = file_path(Path(path))
    libraries = {}
    for entry in args.fidx_arm_library:
        arm, sep, path = entry.partition("=")
        if not sep or arm in libraries or not any(a[0] == arm and a[1] == "fidx" for a in arms):
            raise ValueError(f"expected an existing unique FIDX arm in --fidx-arm-library ID=FILE: {entry}")
        libraries[arm] = file_path(Path(path))
    uri_first = set(args.fidx_arm_uri_first)
    if len(uri_first) != len(args.fidx_arm_uri_first) or not uri_first <= {
        arm for arm, strategy, _ in arms if strategy == "fidx"
    }:
        raise ValueError("--fidx-arm-uri-first requires unique FIDX arm IDs")
    payload = {
        "cache": args.cache,
        "repeats_per_process": args.repeats,
        "parquet": {"path": str(parquet), "sha256": sha256_file(parquet)},
        "queries": {"path": str(queries), "sha256": sha256_file(queries)},
        "sidecars": {str(root): sidecar_identity(root) for root in dict.fromkeys(a[2] for a in arms)},
        "page_directories": {arm: str(path) for arm, path in directories.items()},
        "uri_first_arms": sorted(uri_first),
    }

    artifact_paths = [script]
    if script.name == "parquet_bench.py":
        artifact_paths.extend(
            file_path(script.with_name(name))
            for name in ("bloom.py", "fidx_ffi.py", "parquet_pages.py")
        )
    artifact_paths.extend(map(file_path, args.runtime_artifact))
    artifacts = [
        {"path": str(path), "sha256": sha256_file(path)}
        for path in dict.fromkeys(artifact_paths)
    ]
    python_sha256 = sha256_file(python)
    library_artifacts = {path: {"path": str(path), "sha256": sha256_file(path)}
                         for path in dict.fromkeys([library, *libraries.values()])}
    candidates = []
    for arm, strategy, root in arms:
        arm_library = libraries.get(arm, library)
        directory = directories.get(arm)
        directory_args = []
        arm_artifacts = [*artifacts]
        if arm_library not in artifact_paths:
            arm_artifacts.append(library_artifacts[arm_library])
        if directory:
            page_sha = sha256_file(directory)
            directory_args = ["--derived-pages", str(directory), "--derived-pages-sha256", page_sha]
            if directory not in artifact_paths and directory != arm_library:
                arm_artifacts.append({"path": str(directory), "sha256": page_sha})
        candidates.append({
            "id": arm,
            "name": arm,
            "kind": "python_parquet_bench",
            "revision": args.revision,
            "runtime": args.runtime,
            "executable_sha256": python_sha256,
            "runtime_artifacts": arm_artifacts,
            "argv": [
                str(python), str(script), "run",
                "--parquet", str(parquet), "--sidecar-dir", str(root),
                "--queries", str(queries), "--library", str(arm_library),
                "--strategy", strategy, "--cache", args.cache,
                "--repeats", str(args.repeats), "--auto-bench",
                "--expected-parquet-sha256", payload["parquet"]["sha256"],
                "--expected-query-sha256", payload["queries"]["sha256"],
                *directory_args,
                *(["--fidx-uri-first"] if arm in uri_first else []),
                *args.bench_arg,
            ],
            "env": {},
            "cwd": str(repo),
        })

    return {
        "schema_version": 1,
        "benchmark_id": args.benchmark_id or f"fidx-parquet-{args.cache}",
        "template": False,
        "objective": f"Compare {', '.join(a[0] for a in arms)} under the same {args.cache} cache policy.",
        "workload": {
            "name": f"parquet query replay ({args.cache})",
            "unit": "queries",
            "expected_operations": args.expected_operations,
            "expected_result_digest": args.expected_result_digest,
            "payload_distribution": json.dumps(payload, sort_keys=True),
            "concurrency": args.concurrency,
            "connections": 0,
            "tls": False,
            "max_errors": 0,
            "max_p99_ms": args.max_p99_ms,
            "required_metrics": [],
            "required_metadata": args.required_metadata,
            "in_process": True,
        },
        "environment": {
            "hostname": Path("/etc/hostname").read_text(encoding="utf-8").strip(),
            "cpu_affinity": read_affinity(),
            "numa_policy": args.numa_policy,
            "notes": ["Affinity and NUMA are inherited; the runner does not pin CPUs."],
        },
        "execution": {
            "warmup_runs": args.warmups if args.warmups is not None else int(args.cache == "warm"),
            "measurement_runs": args.runs,
            "timeout_ms": args.timeout_ms,
            "sample_interval_ms": args.sample_interval_ms,
            "max_output_bytes": 1 << 20,
            "max_relative_mad": args.max_relative_mad,
        },
        "scoring": {
            "performance_weight": 1.0,
            "efficiency_weight": 0.0,
            "cpu_second_price": 0.0,
            # Current v1 ranking still requires positive efficiency even at weight zero.
            # RSS-time is positive whenever the process passes the resource sampling gate.
            "memory_gib_second_price": 1.0,
            "read_gib_price": 0.0,
            "write_gib_price": 0.0,
            "minimum_score_margin_percent": args.min_margin_percent,
        },
        "alerts": {
            "average_cpu_cores": 2.0,
            "peak_rss_bytes": 16 << 30,
            "total_io_bytes": 20 << 30,
        },
        "candidates": candidates,
    }


def integer_at_least(minimum: int):
    def parse(value: str) -> int:
        result = int(value)
        if result < minimum:
            raise argparse.ArgumentTypeError(f"must be at least {minimum}")
        return result

    return parse


def arguments() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    generate = commands.add_parser("generate", help="hash inputs and write a new v1 manifest")
    generate.add_argument("--repo", required=True, type=Path)
    generate.add_argument("--bench-script", type=Path, default=Path("bench/parquet_bench.py"))
    generate.add_argument("--python", default=sys.executable)
    for flag in ("parquet", "sidecar-dir", "queries", "library", "output"):
        generate.add_argument(f"--{flag}", required=True, type=Path)
    generate.add_argument("--runtime-artifact", action="append", type=Path, default=[])
    generate.add_argument("--bench-arg", action="append", default=[], metavar="TOKEN")
    generate.add_argument("--fidx-arm", action="append", default=[], metavar="ID=DIRECTORY",
                          help="compare one or more FIDX builds on the same input")
    generate.add_argument("--fidx-arm-pages", action="append", default=[], metavar="ID=FILE",
                          help="enable the generated page directory for one FIDX arm")
    generate.add_argument("--fidx-arm-library", action="append", default=[], metavar="ID=FILE",
                          help="override libfidx for one arm without changing the workload")
    generate.add_argument("--fidx-arm-uri-first", action="append", default=[], metavar="ID",
                          help="probe URI equality first for this FIDX arm")
    generate.add_argument("--only-fidx", action="store_true")
    generate.add_argument("--revision", required=True)
    generate.add_argument("--runtime", required=True)
    generate.add_argument("--expected-operations", required=True, type=integer_at_least(1))
    generate.add_argument("--expected-result-digest", required=True)
    generate.add_argument("--cache", required=True, choices=("warm", "cold"))
    generate.add_argument("--repeats", type=integer_at_least(1), default=1)
    generate.add_argument("--runs", type=integer_at_least(3), default=3)
    generate.add_argument("--warmups", type=integer_at_least(0))
    generate.add_argument("--timeout-ms", type=integer_at_least(1), default=300_000)
    generate.add_argument("--sample-interval-ms", type=integer_at_least(1), default=20)
    generate.add_argument("--max-relative-mad", type=float, default=0.05)
    generate.add_argument("--min-margin-percent", type=float, default=1.0)
    generate.add_argument("--max-p99-ms", type=float)
    generate.add_argument("--required-metadata", action="append", default=[])
    generate.add_argument("--concurrency", type=integer_at_least(1), default=1)
    generate.add_argument("--numa-policy", default="inherited")
    generate.add_argument("--benchmark-id")

    for name in ("validate", "run"):
        command = commands.add_parser(name, help=f"call the official auto-bench {name} command")
        command.add_argument("--manifest", required=True, type=Path)
        command.add_argument("--auto-bench-bin", help="override AUTO_BENCH_BIN and local discovery")
        if name == "run":
            command.add_argument("--output-dir", required=True, type=Path, help="new directory")
    return parser


def main() -> int:
    parser = arguments()
    args = parser.parse_args()
    try:
        if args.command == "generate":
            content = json.dumps(make_manifest(args), indent=2, allow_nan=False) + "\n"
            with args.output.open("x", encoding="utf-8") as output:
                output.write(content)
            return 0

        default_cli = str(SCRATCH_CLI) if SCRATCH_CLI.is_file() else "auto-bench"
        cli = executable(args.auto_bench_bin or os.environ.get("AUTO_BENCH_BIN") or default_cli)
        manifest = file_path(args.manifest)
        validate = [str(cli), "validate", "--manifest", str(manifest)]
        if args.command == "validate":
            return subprocess.run(validate).returncode

        validation = subprocess.run(validate, stdout=subprocess.DEVNULL)
        if validation.returncode:
            return validation.returncode
        # The official CLI accepts templates for validation only.
        if json.loads(manifest.read_text(encoding="utf-8"))["template"]:
            raise ValueError("refusing to run a validation-only template")
        args.output_dir.mkdir(mode=0o700)
        out = args.output_dir.resolve(strict=True)
        return subprocess.run([
            str(cli), "run", "--manifest", str(manifest),
            "--receipt", str(out / "receipt.json"),
            "--report", str(out / "report.md"),
            "--run-log", str(out / "runs.ndjson"),
        ]).returncode
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
