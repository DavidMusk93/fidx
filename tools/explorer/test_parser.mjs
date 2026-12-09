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
assert.equal(meta.secCount, 5);

const crc = await view.verifyCrc(meta);
assert.equal(crc.ok, true, `CRC32C mismatch: got ${crc.computed.toString(16)} want ${crc.expected.toString(16)}`);
assert.deepEqual(meta.columns.map(c => c.name), ["o_clerk", "o_orderkey", "o_orderpriority"]);

// Trace 1: Unique o_orderkey ("42" -> row 41 -> exact single 1/62 block in RIBBON1, 0 RIBBON2!)
const t1 = await view.traceLookup(meta, 1, 0, "42");
assert.equal(t1.outcome, "SINGLE_BLOCK_HIT");
assert.equal(t1.blocks.length, 1);
assert.equal(t1.blocks[0], Math.floor((41 * 62) / 2048));

// Trace 2: Definite RIBBON1 miss (1 contiguous OS page!)
const t2 = await view.traceLookup(meta, 1, 0, "99999999");
assert.equal(t2.outcome, "RIBBON1_MISS");
assert.equal(t2.blocks.length, 0);

// Trace 3: Multi-block o_clerk ("Clerk#000000007" -> exact 62-block u64 RIBBON2!)
const t3 = await view.traceLookup(meta, 0, 0, "Clerk#000000007");
assert.equal(t3.outcome, "MULTI_BLOCK_RIBBON2_HIT");
assert.ok(t3.blocks.includes(Math.floor((6 * 62) / 2048)));

// Trace 4: Hot key o_orderpriority ("1-URGENT" -> blk5=30 HOT_KEY_SCAN_RG, 0 FUSE2 bytes!)
const t4 = await view.traceLookup(meta, 2, 0, "1-URGENT");
assert.equal(t4.outcome, "HOT_KEY_SCAN_RG");

console.log(`explorer parity OK: ${DEMO_NAME} (${bytes.length} B, CRC32C 0x${crc.computed.toString(16).padStart(8, "0")})`);
