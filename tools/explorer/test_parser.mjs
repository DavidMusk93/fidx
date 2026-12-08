import assert from "node:assert/strict";
import { FidxFileView } from "./js/core.js";
import { DEMO_NAME, demoBytes } from "./js/demo.js";

const bytes = demoBytes();
const view = new FidxFileView(bytes, DEMO_NAME, bytes.length);
const meta = await view.parse();

assert.equal(meta.magic, "FIDX");
assert.equal(meta.version, 1);
assert.equal(meta.colCount, 3);
assert.equal(meta.groupCount, 3);
assert.equal(meta.secCount, 6);

const crc = await view.verifyCrc(meta);
assert.equal(crc.ok, true, `CRC32C mismatch: got ${crc.computed.toString(16)} want ${crc.expected.toString(16)}`);
assert.deepEqual(meta.columns.map(c => c.name), ["o_clerk", "o_orderkey", "o_orderpriority"]);

// Trace 1: Unique o_orderkey uses REF16 (2 B/ref) + 0 posting bytes!
const t1 = await view.traceLookup(meta, 1, 0, "42");
assert.equal(t1.outcome, "INLINE_REF16_HIT");
assert.deepEqual(t1.candidates, [41]);

// Trace 2: Definite 1-cache-line TAG_MISS (0 REFS touched!)
const t2 = await view.traceLookup(meta, 1, 0, "99999999");
assert.equal(t2.outcome, "TAG_MISS");
assert.equal(t2.probe.refsTouched, false);
assert.deepEqual(t2.candidates, []);

// Trace 3: Multi-hit 1B-header short StreamVByte posting on o_clerk
const t3 = await view.traceLookup(meta, 0, 0, "Clerk#000000007");
assert.equal(t3.outcome, "POSTING_HIT");
assert.equal(t3.candidates.length, 8);
assert.equal(t3.candidates[0], 6);

// Trace 4: Omitted high-frequency key on o_orderpriority (>3% stores exact row_count!)
const t4 = await view.traceLookup(meta, 2, 0, "1-URGENT");
assert.equal(t4.outcome, "OMITTED_HOT_KEY");
assert.equal(t4.omittedCount, 410);

console.log(`explorer parity OK: ${DEMO_NAME} (${bytes.length} B, CRC32C 0x${crc.computed.toString(16).padStart(8, "0")})`);
