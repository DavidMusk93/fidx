---
doc_id: fidx-bfi5-four-column-reproduce-2026-12-08
kind: runbook
status: archived
authority: evidence
applies_to:
  - four-column-fidx-bfi5-comparison
depends_on: []
supersedes: []
verified_by:
  - source-provenance.json
  - code/README.md
  - evidence.tar.gz
---

# Reproduce the four-column current-BFI comparison

Read [run details](run-details.md) for the accepted matrix and receipt identities,
and [architecture](architecture.md) for the native and offline build boundaries.

Use the frozen sources in [code/](code/README.md) or the exact CF commit
identified in [source-provenance.json](source-provenance.json). No Flowkit applet
is needed for replay. The operator supplies the private native SDK archives,
header closure, DSO bundle, CF locked tools/environment and authorized Parquet.

The root must be mounted as `/work`, and the selected authentic corpus as
`/dataset/data`. Copy the source files from `code/` to the task root. Do not copy
literal production values into source control. Follow the frozen uv commands
and provider assembly instructions in [code/README.md](code/README.md).

```bash
python prepare_inputs.py --parquet-root /authorized/parquet --output /work
python /work/manifest.py
cmake-foundation in-place build --manifest /work/plugin.json \
  --bundle /work/bundle-current --headers /work/provider/include --source /work/source \
  --environment-lock /work/environment.lock.json --tools-lock /work/tools.lock.json --jobs 2
cmake-foundation in-place run --manifest /work/plugin.json \
  --bundle /work/bundle-current --headers /work/provider/include --source /work/source \
  --environment-lock /work/environment.lock.json --build-receipt /work/build.json --input /work/input
python /work/analyze.py /work/run.json
```

Run those Python commands through the dedicated frozen authoring group, using
the locked Python 3.12 and uv binaries as shown in the source README. Redirect
each actual native JSON receipt to the named build/run file. Run CPU 8 on an
otherwise compatible host; campaign affinity failure is a failed run.

The manifest binds static archive hashes and all included replay sources.
The analyzer verifies terminal success, receipt artifact hashes, input hashes,
exact record identities and row digests before atomic `results.json` publication.
The accepted campaign has three real files with 12 queries each and two synthetic
files with 48 queries each: 1,312 records including builds and batch/cache pairs.

Native generation must produce four built descriptors and BFI5 version 2.
Synthetic pre-finalization encodings are `2,1,1,1,2` in each logical column;
final descriptors are all SBBF because finalization chooses one encoding per
column. Under the production 1% or auto-disable policies, a NOT_BUILT descriptor
is a different coverage outcome and must not be compared as equal built storage.

To reproduce the retained oversized-exact failure, create the below-budget group
with 4,095 distinct 256-byte keys and one 255-byte key instead of the safe sizes.
The distinct total is 1 MiB - 1 but encoded EXST exceeds 1 MiB. Keep every other
group unchanged; the native writer cannot promote that oversized exact group
when another group needs SBBF and omits the column. Do not admit it as a successful
forced-coverage generation sample. Failure receipts and diagnostics in the
evidence archive preserve the original source and observed boundary.

Verify the public bundle with `sha256sum -c SHA256SUMS`. Raw Parquet, workload
keys, oracle row bytes, index files, executables and DSOs are intentionally
external. A fresh corpus can use the same commands, but its numbers are new
measurements and cannot reproduce the captured representatives byte for byte.
