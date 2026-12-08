---
doc_id: fidx-tide-bfi-reproduction-2026-12-08
kind: runbook
status: archived
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on:
  - fidx-tide-bfi-2026-12-08
supersedes: []
verified_by:
  - results.json
  - evidence.tar.gz
---

# Reproduce the CF Tide BFI3 comparison

The historical comparison built six FIDX members. Later benchmark code builds
only the two ID members in the BFI adapter. For exact historical reproduction,
use the frozen replay sources in this directory's archive rather than the
current checkout's replay sources. For the corrected two-column experiment,
follow [its reproduction guide](../id-entropy-fairness/reproduce.md).

The replay and archived campaign require no Flowkit module. The CF in-place
lane builds two executables per variant: `bfi_replay` and a small
`cf_campaign` wrapper that starts `/work/campaign.py`. The full executable
also supplies the fresh scan and BFI arms; the tail executable supplies the
tail-eight arm.

Exact corpus reproduction requires the three private Parquet files and
`point-01`/`point-02`/`point-03` workload directories. Compare their hashes
with [results.json](results.json). The public archive contains no original
keys, Parquet bytes, workload binaries, Tide source or SDK libraries.
Without these inputs, use a newly prepared corpus and publish new results.

## Required CF and Tide artifacts

Use Linux x86-64, Docker, Python with PyArrow 20 for fixture preparation,
and a CPU allowed by the container's affinity. The recorded run used CPU 8.
Provide these private artifacts from a CF installation:

| Artifact | Recorded identity or contract |
| --- | --- |
| CF native CLI | SHA-256 `bdb89ada1033e469c93721c57533530507cabb42223766b2755b6d1139ca2b37` |
| CF development image | `hub.byted.org/sunmingqiang/cmake-foundation-dev@sha256:744bdf4d028eb26283c4906422031e121048d5df53b842944ada3cba3bb28db6` |
| Tide source | Clean revision `40547f42b157158fbe78597a7c032623e292e0e5` |
| Tide archive | `libfringedb_common.a`, SHA-256 `53cccee1d49f3227c97a89f58eda16a410016813d1333e15d6cd10b45cd9fce5` |
| Other static provider | Matching `libfmt.a`; full and tail share one `libfidx.a` |
| SDK headers | Matching Tide headers plus CF's Arrow/Parquet 8 fork and its dependencies |
| Loader bundle | Explicit 20-DSO closure including `libarrow.so.800`, `libparquet.so.800`, OpenSSL 1.1 and `ld-linux-x86-64.so.2` |

The exact manifests, environment/tools locks, build/run receipts and provider
provenance are in `evidence.tar.gz`. The CF development image supplies the
locked compiler/tools environment. An arbitrary upstream Arrow 8 SDK cannot
replace the Tide fork: its page-reader interface differs. A different Tide
revision, BFI version, compiler or SDK is a new experiment.

Choose fresh, absolute scratch and private corpus paths. Run commands from the
FIDX checkout:

```sh
export FIDX_REPO="$PWD"
export FIDX_RUN=/absolute/private/scratch/fidx-tide-bfi
export FIDX_DATASET=/absolute/private/preserved-id-corpus
export FIDX_IMAGE=hub.byted.org/sunmingqiang/cmake-foundation-dev@sha256:744bdf4d028eb26283c4906422031e121048d5df53b842944ada3cba3bb28db6
export FIDX_PYTHON=/absolute/path/to/pyarrow20-venv/bin/python
export FIDX_CPU=8
mkdir -p "$FIDX_RUN/input" "$FIDX_RUN/provider/lib" \
  "$FIDX_RUN/state/workspaces/in-place"
tar -xzf docs/reports/2026-12-08/tide-bfi/evidence.tar.gz \
  -C "$FIDX_RUN" reproduction
cp "$FIDX_RUN/reproduction/"*.json "$FIDX_RUN/"
cp "$FIDX_RUN/reproduction/campaign.py" \
  "$FIDX_RUN/reproduction/cf_campaign.cc" "$FIDX_RUN/"
cp bench/bfi_replay.cc bench/parquet_replay.cc bench/workload.h \
  include/fidx.h "$FIDX_RUN/"
cp docs/reports/2026-12-08/tide-bfi/results.json "$FIDX_RUN/historical-results.json"
cp -a include src "$FIDX_RUN/"
cp bench/workload.c "$FIDX_RUN/workload-tail8.c"
```

Populate `native`, `bundle/lib/`, `provider/include/`, and the two Tide/fmt
archives under `provider/lib/`. Populate `source/fringedb/` with the pinned
Tide source and `source/provider-headers/` with the matching exported SDK
headers. These source snapshots satisfy the manifest's header-origin
contracts; the actual compiler includes come from `provider/include/`.
The dataset mount must contain `data/*.parquet` and the three `point-*`
directories at the paths recorded in the historical configuration.

## Build the two C workloads and CF executables

The two ID literals are the only workload-source difference. This preparation
asserts the measured tail-eight source pattern before changing it:

```sh
"$FIDX_PYTHON" - <<'PY'
import os
from pathlib import Path
p = Path(os.environ["FIDX_RUN"])
source = (p / "workload-tail8.c").read_text()
old = '    "h(sub(r,-8,8))", "h(sub(r,-8,8))"\n'
assert source.count(old) == 1
(p / "workload-full.c").write_text(source.replace(old, '    "h(r)", "h(r)"\n'))
PY
docker run --rm --network=none --cpus=2 --memory=4g \
  --mount "type=bind,src=$FIDX_RUN,dst=/work" --workdir /work \
  --entrypoint /bin/bash "$FIDX_IMAGE" -euc '
for unit in xxh3 crc32c key codec build lookup; do
  gcc -std=c11 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L \
    -D_FILE_OFFSET_BITS=64 -Iinclude -Isrc -c "src/$unit.c" -o "$unit.o"
done
ar rcs provider/lib/libfidx.a xxh3.o crc32c.o key.o codec.o build.o lookup.o
for arm in full tail8; do
  gcc -std=c11 -O3 -DNDEBUG -D_POSIX_C_SOURCE=200809L \
    -D_FILE_OFFSET_BITS=64 -Iinclude -I. -c "workload-$arm.c" -o "workload-$arm.o"
  ar rcs "provider/lib/libworkload-$arm.a" "workload-$arm.o"
done'
```

Rebuilt archives may differ in hash from the preserved binaries. Record their
new hashes and update each manifest's `link_inputs` before CF checks them:

```sh
"$FIDX_PYTHON" - <<'PY'
import hashlib, json, os
from pathlib import Path
p = Path(os.environ["FIDX_RUN"])
for arm in ("full", "tail8"):
    file = p / ("plugin-" + arm + ".json")
    manifest = json.loads(file.read_text())
    for item in manifest["link_inputs"]:
        local = p / Path(item["path"]).relative_to("/work")
        item["sha256"] = hashlib.sha256(local.read_bytes()).hexdigest()
    file.write_text(json.dumps(manifest, indent=2) + "\n")
PY
fidx_cf() {
  local arm="$1" phase="$2"
  shift 2
  docker run --rm --network=none --cpus=2 --memory=4g \
    --mount "type=bind,src=$FIDX_RUN,dst=/work" \
    --mount "type=bind,src=$FIDX_RUN/state/workspaces/in-place,dst=/opt/cmake-foundation/state/workspaces/in-place" \
    --mount "type=bind,src=$FIDX_DATASET,dst=/dataset,readonly" \
    --env LD_BIND_NOW=1 --env LC_ALL=C \
    --entrypoint /work/native "$FIDX_IMAGE" in-place "$phase" \
    --manifest "/work/plugin-$arm.json" --bundle /work/bundle \
    --headers /work/provider/include --source /work/source "$@"
}
fidx_cf full build --environment /work/environment.lock.json \
  --tools /work/tools.lock.json --jobs 2 > "$FIDX_RUN/build-full.json"
fidx_cf tail8 build --environment /work/environment.lock.json \
  --tools /work/tools.lock.json --jobs 2 > "$FIDX_RUN/build-tail8.json"
```

Build receipts must say `passed`. CF builds only UDFs referenced by steps;
both manifest steps are intentional. The first builds a synthetic BFI3
sidecar; the second runs the campaign. Static dependencies are `link_inputs`,
rather than unreferenced executable UDFs.

## Prepare configuration and run

The fixture function in archived `prepare_input.py` is portable when called
with an explicit directory. Its historical `main`, `prepare_replay.py`,
`run_cf.sh` and `verify_publish.py` use original machine paths; use the
commands here instead of invoking those entry points.

```sh
"$FIDX_PYTHON" - <<'PY'
import importlib.util, json, os
from pathlib import Path
p = Path(os.environ["FIDX_RUN"])
spec = importlib.util.spec_from_file_location(
    "fixtures", p / "reproduction/prepare_input.py")
fixtures = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixtures)
config = json.loads((p / "historical-results.json").read_text())["config"]
config["cpu"] = int(os.environ["FIDX_CPU"])
config["trials"] = 3
config.pop("script_sha256", None)
config["synthetic"] = [
    fixtures.fixture(p / "input" / ("synthetic-" + str(d)), d)
    for d in (False, True)]
for arm in ("full", "tail8"):
    receipt = json.loads((p / ("build-" + arm + ".json")).read_text())
    assert receipt["status"] == "passed"
    config["executables"][arm] = {
        "path": receipt["workspace"] + "/build/bfi_replay",
        "sha256": receipt["artifacts"]["build/bfi_replay"]}
(p / "input/campaign.json").write_text(json.dumps(config, indent=2) + "\n")
PY
fidx_cf full run --environment-lock /work/environment.lock.json \
  --build-receipt /work/build-full.json --input /work/input \
  > "$FIDX_RUN/run-campaign.json"
```

Use `--environment`/`--tools` for **build**, and `--environment-lock` plus
`--build-receipt` for **run**. Run does not accept a tools-lock option.
The run receipt gives the actual output directory and artifact hashes; paths
beneath `/opt/cmake-foundation/state/workspaces/in-place` map to
`$FIDX_RUN/state/workspaces/in-place` on the host.

For a new corpus, first use FIDX's `bench/prepare_workload.py --with-ids
--no-buffers`. Replace `config["datasets"]` with entries containing `source`
(numeric string), container `parquet`/`workload` paths, the complete key-free
`cases.json` as `manifest`, workload/oracle hashes, and `isolated`. Select
the first manifest query for each `(columns[0], kind)` pair. Keep every query
as one ID equality term. Change only path fields when relocating the original
corpus; retain original hashes.

Successful original-corpus runs emit 600 real and 208 synthetic records.
Every executable compares exact ordered rows with the oracle; the campaign
also checks digest/count/scope pairing, executable/input identities, and
deterministic candidate/read counters. Small groups and an all-null group
exercise fallback. Keep subprocess logs and generated sidecars locally.

The three Python preparation blocks above and the archived standalone campaign
were exercised in a separate fresh synthetic run: 208 records matched the
oracle without importing Flowkit. The real corpus was excluded from that smoke
run, and its timings are not part of the performance report.

The fresh campaign JSON includes raw records and pooled paired ratios.
Per-column storage reconciliation and independent publication validation are
additional checks, described in [report.md](report.md) and preserved in the
historical validator source. Do not treat the campaign alone as those checks.
Archive new source/header/library hashes, locks, receipts and logs with every
new report. Preserve the historical report and its denominators.
