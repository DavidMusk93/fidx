"""Author a content-bound CF in-place manifest using native SDK artifacts."""
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def anchor(name, needle):
    output = subprocess.check_output(
        ["nm", "--defined-only", str(ROOT / "provider/lib" / name)], text=True)
    matches = [line.split()[-1] for line in output.splitlines()
               if len(line.split()) == 3 and line.split()[1] == "T" and needle in line]
    if not matches:
        raise ValueError("missing archive anchor " + needle)
    return matches[0]

manifest = {
    "schema": 1, "kind": "in-place-test", "name": "four-column-fidx-bfi5",
    "link_inputs": [
        {"path": "/work/provider/lib/" + name,
         "sha256": sha(ROOT / "provider/lib" / name),
         "symbols": [anchor(name, symbol)]}
        for name, symbol in (
            ("libbfi5_writer.a", "BuildBfi5File"),
            ("libfringedb_common.a", "ReadForPruning"),
            ("libfmt.a", "vformat"),
            ("libfidx.a", "fidx_lookup_into"))],
    "libraries": [
        {"path": "libparquet.so.800", "symbols": ["parquet::ParquetFileReader::OpenFile("]},
        {"path": "libarrow.so.800", "symbols": ["arrow::io::ReadableFile::Open("]},
        {"path": "libpthread.so.0", "role": "runtime", "symbols": ["pthread_create"]},
        {"path": "libcrypto.so.1.1", "symbols": ["EVP_DigestInit_ex"]},
        {"path": "libglog.so.0", "symbols": ["google::LogMessage::LogMessage("]}],
    "headers": [
        {"path": "fringedb/detail/block_filter_index.h",
         "source": "fringedb/src/fringedb/detail/block_filter_index.h",
         "contains": "ReadForPruning"},
        {"path": "fringedb/v2/storage/bfi5_writer.h",
         "source": "fringedb/src/fringedb/v2/storage/bfi5_writer.h",
         "contains": "BuildBfi5File"},
        {"path": "parquet/file_reader.h", "source": "provider-headers/parquet/file_reader.h",
         "contains": "OpenFile"}],
    "udfs": {
        "workload": {"kind": "library", "sources": ["workload.cc", "workload.h"],
                     "depends_on": []},
        "replay": {"kind": "executable",
                   "sources": ["replay.cc", "parquet_replay.cc", "fidx.h"],
                   "depends_on": ["workload"]},
        "campaign": {"kind": "executable", "sources": ["campaign.cc"],
                     "depends_on": ["workload"]}},
    "steps": [
        {"udf": "replay", "arguments": [
            "build", "{input}/101/data.parquet", "{input}/101",
            "--sidecar", "{output}/contract.fidx"],
         "timeout_seconds": 60, "outputs": ["contract.fidx"]},
        {"udf": "campaign", "depends_on": ["replay"],
         "arguments": ["{input}", "{output}"],
         "timeout_seconds": 3600, "outputs": ["campaign.jsonl", "verification.json"]}]}
# Included implementation is a tracked source but must not define main twice.
manifest["udfs"]["replay"]["sources"] = ["replay.cc", "parquet_support.h", "fidx.h"]
(ROOT / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n")
print(json.dumps({"manifest_sha256": sha(ROOT / "plugin.json")}))
