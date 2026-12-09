// Bit-exact Dual 4-Wise Binary Fuse 60-Block FIDX v1 parser, XXH3-64, CRC32C & tracer.

const MASK64 = (1n << 64n) - 1n;
const MASK32 = 0xffffffffn;
const P1 = 0x9e3779b185ebca87n, P2 = 0xc2b2ae3d27d4eb4fn, P3 = 0x165667b19e3779f9n;
const P4 = 0x85ebca77c2b2ae63n, P5 = 0x27d4eb2f165667c5n;
const Q1 = 0x9e3779b1n, Q2 = 0x85ebca77n, Q3 = 0xc2b2ae3dn;

const SECRET = new Uint8Array([
  0xb8,0xfe,0x6c,0x39,0x23,0xa4,0x4b,0xbe,0x7c,0x01,0x81,0x2c,0xf7,0x21,0xad,0x1c,
  0xde,0xd4,0x6d,0xe9,0x83,0x90,0x97,0xdb,0x72,0x40,0xa4,0xa4,0xb7,0xb3,0x67,0x1f,
  0xcb,0x79,0xe6,0x4e,0xcc,0xc0,0xe5,0x78,0x82,0x5a,0xd0,0x7d,0xcc,0xff,0x72,0x21,
  0xb8,0x08,0x46,0x74,0xf7,0x43,0x24,0x8e,0xe0,0x35,0x90,0xe6,0x81,0x3a,0x26,0x4c,
  0x3c,0x28,0x52,0xbb,0x91,0xc3,0x00,0xcb,0x88,0xd0,0x65,0x8b,0x1b,0x53,0x2e,0xa3,
  0x71,0x64,0x48,0x97,0xa2,0x0d,0xf9,0x4e,0x38,0x19,0xef,0x46,0xa9,0xde,0xac,0xd8,
  0xa8,0xfa,0x76,0x3f,0xe3,0x9c,0x34,0x3f,0xf9,0xdc,0xbb,0xc7,0xc7,0x0b,0x4f,0x1d,
  0x8a,0x51,0xe0,0x4b,0xcd,0xb4,0x59,0x31,0xc8,0x9f,0x7e,0xc9,0xd9,0x78,0x73,0x64,
  0xea,0xc5,0xac,0x83,0x34,0xd3,0xeb,0xc3,0xc5,0x81,0xa0,0xff,0xfa,0x13,0x63,0xeb,
  0x17,0x0d,0xdd,0x51,0xb7,0xf0,0xda,0x49,0xd3,0x16,0x55,0x26,0x29,0xd4,0x68,0x9e,
  0x2b,0x16,0xbe,0x58,0x7d,0x47,0xa1,0xfc,0x8f,0xf8,0xb8,0xd1,0x7a,0xd0,0x31,0xce,
  0x45,0xcb,0x3a,0x8f,0x95,0x16,0x04,0x28,0xaf,0xd7,0xfb,0xca,0xbb,0x4b,0x40,0x7e,
]);

export const SECTION_META = {
  1: { name: "ROWS",     label: "Row Counts",              color: "#38bdf8" },
  2: { name: "COLUMNS",  label: "Columns Catalog",         color: "#818cf8" },
  3: { name: "FUSE1",    label: "4-Wise 14-bit (fp9|blk5)", color: "#10b981" },
  4: { name: "FUSE2",    label: "4-Wise u64 Exact 60-Blk",  color: "#f59e0b" },
  6: { name: "PAGE_MAP", label: "Parquet Page Map",        color: "#a855f7" },
};

const td = new TextDecoder();
const te = new TextEncoder();

export function u16(b, o) { return b[o] | (b[o + 1] << 8); }
export function u32(b, o) { return (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0; }
export function u64(b, o) { return BigInt(u32(b, o)) | (BigInt(u32(b, o + 4)) << 32n); }

function swap32(n) { return (((n & 0xffn) << 24n) | ((n & 0xff00n) << 8n) | ((n >> 8n) & 0xff00n) | ((n >> 24n) & 0xffn)) & MASK32; }
function swap64(n) { return (swap32(n & MASK32) << 32n) | swap32((n >> 32n) & MASK32); }
function fold(a, b) { const p = (a & MASK64) * (b & MASK64); return (p ^ (p >> 64n)) & MASK64; }
function legacyMix(h) { h = ((h ^ (h >> 33n)) * P2) & MASK64; h = ((h ^ (h >> 29n)) * P3) & MASK64; return (h ^ (h >> 32n)) & MASK64; }
function xxhMix(h) { h = ((h ^ (h >> 37n)) * 0x165667919e3779f9n) & MASK64; return (h ^ (h >> 32n)) & MASK64; }
function mixChunk(p, po, key, ko, seed) {
  return fold(u64(p, po) ^ ((u64(key, ko) + seed) & MASK64),
              u64(p, po + 8) ^ ((u64(key, ko + 8) - seed) & MASK64));
}

export function xxh3_64(bytes, seed = 0n) {
  seed = BigInt(seed) & MASK64;
  const n = bytes.length, nb = BigInt(n);
  if (n <= 16) {
    if (n > 8) {
      const first = u64(bytes, 0) ^ (((u64(SECRET, 24) ^ u64(SECRET, 32)) + seed) & MASK64);
      const last = u64(bytes, n - 8) ^ (((u64(SECRET, 40) ^ u64(SECRET, 48)) - seed) & MASK64);
      return xxhMix((nb + swap64(first) + last + fold(first, last)) & MASK64);
    }
    if (n >= 4) {
      const s = seed ^ (swap32(seed & MASK32) << 32n);
      const pair = (BigInt(u32(bytes, 0)) << 32n) | BigInt(u32(bytes, n - 4));
      let h = pair ^ (((u64(SECRET, 8) ^ u64(SECRET, 16)) - s) & MASK64);
      h ^= (((h << 49n) | (h >> 15n)) ^ ((h << 24n) | (h >> 40n))) & MASK64;
      h = (h * 0x9fb21c651e98df25n) & MASK64;
      h = (h ^ (((h >> 35n) + nb) & MASK64)) & MASK64;
      h = (h * 0x9fb21c651e98df25n) & MASK64;
      return (h ^ (h >> 28n)) & MASK64;
    }
    if (n > 0) {
      const comb = BigInt(((bytes[n >> 1] << 24) | (bytes[0] << 16) | (n << 8) | bytes[n - 1]) >>> 0);
      return legacyMix(comb ^ (((BigInt(u32(SECRET, 0)) ^ BigInt(u32(SECRET, 4))) + seed) & MASK64));
    }
    return legacyMix(seed ^ u64(SECRET, 56) ^ u64(SECRET, 64));
  }
  let h = (nb * P1) & MASK64;
  if (n <= 128) {
    h = (h + mixChunk(bytes, 0, SECRET, 0, seed) + mixChunk(bytes, n - 16, SECRET, 16, seed)) & MASK64;
    if (n > 32) {
      h = (h + mixChunk(bytes, 16, SECRET, 32, seed) + mixChunk(bytes, n - 32, SECRET, 48, seed)) & MASK64;
      if (n > 64) {
        h = (h + mixChunk(bytes, 32, SECRET, 64, seed) + mixChunk(bytes, n - 48, SECRET, 80, seed)) & MASK64;
        if (n > 96) h = (h + mixChunk(bytes, 48, SECRET, 96, seed) + mixChunk(bytes, n - 64, SECRET, 112, seed)) & MASK64;
      }
    }
    return xxhMix(h);
  }
  if (n <= 240) {
    for (let i = 0; i < 128; i += 16) h = (h + mixChunk(bytes, i, SECRET, i, seed)) & MASK64;
    h = xxhMix(h);
    for (let i = 128; i + 16 <= n; i += 16) h = (h + mixChunk(bytes, i, SECRET, i - 125, seed)) & MASK64;
    return xxhMix((h + mixChunk(bytes, n - 16, SECRET, 119, seed)) & MASK64);
  }
  const key = new Uint8Array(192);
  if (seed !== 0n) {
    const dv = new DataView(key.buffer);
    for (let i = 0; i < 192; i += 16) {
      dv.setBigUint64(i, (u64(SECRET, i) + seed) & MASK64, true);
      dv.setBigUint64(i + 8, (u64(SECRET, i + 8) - seed) & MASK64, true);
    }
  } else key.set(SECRET);
  const acc = [Q3, P1, P2, P3, P4, Q2, P5, Q1];
  const stripe = (po, ko) => {
    for (let i = 0; i < 8; i++) {
      const w = u64(bytes, po + 8 * i), k = w ^ u64(key, ko + 8 * i);
      acc[i ^ 1] = (acc[i ^ 1] + w) & MASK64;
      acc[i] = (acc[i] + (k & MASK32) * (k >> 32n)) & MASK64;
    }
  };
  let pos = 0, rem = n - 1;
  while (rem >= 1024) {
    for (let i = 0; i < 16; i++) stripe(pos + 64 * i, 8 * i);
    for (let i = 0; i < 8; i++) acc[i] = (((acc[i] ^ (acc[i] >> 47n) ^ u64(key, 128 + 8 * i)) * Q1) & MASK64);
    pos += 1024; rem -= 1024;
  }
  for (let i = 0; i < Math.floor(rem / 64); i++) stripe(pos + 64 * i, 8 * i);
  stripe(n - 64, 121);
  let out = (nb * P1) & MASK64;
  for (let i = 0; i < 8; i += 2) out = (out + fold(acc[i] ^ u64(key, 11 + 8 * i), acc[i + 1] ^ u64(key, 19 + 8 * i))) & MASK64;
  return xxhMix(out);
}

const CRC32C_TBL = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let c = i;
  for (let k = 0; k < 8; k++) c = (c & 1) ? (0x82f63b78 ^ (c >>> 1)) : (c >>> 1);
  CRC32C_TBL[i] = c >>> 0;
}
export function crc32c(bytes, crc = 0) {
  let c = (~crc) >>> 0;
  for (let i = 0; i < bytes.length; i++) c = CRC32C_TBL[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
  return (~c) >>> 0;
}

export function mix64(x) {
  x = ((x ^ (x >> 30n)) * 0xbf58476d1ce4e5b9n) & MASK64;
  x = ((x ^ (x >> 27n)) * 0x94d049bb133111ebn) & MASK64;
  return (x ^ (x >> 31n)) & MASK64;
}

export function fuse1Bytes(cap) { return cap ? Math.floor((cap * 14 + 7) / 8) + 2 : 0; }
export function fuse2Bytes(cap) { return cap * 8; }

export function get14(b, idx) {
  const bit = idx * 14;
  return (u32(b, bit >>> 3) >>> (bit & 7)) & 0x3fff;
}

export function fuse4Locs(hash, seed, segLen, segCount) {
  const x = mix64(hash ^ ((BigInt(seed) * 0x9e3779b97f4a7c15n) & MASK64));
  const mask = BigInt(segLen - 1);
  const seg = Number((x * BigInt(segCount - 3)) >> 64n);
  const y = mix64(x ^ 0xa0761d6478bd642fn);
  const h0 = seg * segLen + Number(x & mask);
  const h1 = (seg + 1) * segLen + Number((x >> 32n) & mask);
  const h2 = (seg + 2) * segLen + Number(y & mask);
  const h3 = (seg + 3) * segLen + Number((y >> 32n) & mask);
  return [h0, h1, h2, h3];
}

export function parsePipeline(text) {
  const m = text.trim().match(/^h\s*\(\s*(?:r|sub\s*\(\s*r\s*,\s*(-?\d+)\s*,\s*(\d+)\s*\))\s*\)$/);
  if (!m || m[1] === undefined) return { sliced: false, offset: 0, length: 0 };
  return { sliced: true, offset: parseInt(m[1], 10), length: parseInt(m[2], 10) };
}

export function applyPipeline(bytes, pipe) {
  if (!pipe.sliced) return bytes;
  const start = pipe.offset < 0 ? Math.max(0, bytes.length + pipe.offset) : Math.min(bytes.length, pipe.offset);
  return bytes.subarray(start, Math.min(bytes.length, start + pipe.length));
}

export class FidxFileView {
  constructor(source, name, size) { this.source = source; this.name = name; this.size = size; }
  async read(offset, length) {
    if (this.source instanceof Uint8Array) return this.source.subarray(offset, offset + length);
    return new Uint8Array(await this.source.slice(offset, offset + length).arrayBuffer());
  }
  async parse() {
    if (this.size < 68) throw new Error("File too small");
    const hdr = await this.read(0, 64);
    const magic = td.decode(hdr.subarray(0, 4));
    if (magic !== "FIDX") throw new Error(`Invalid magic "${magic}"`);
    const version = u32(hdr, 4), flags = u32(hdr, 8), secCount = u32(hdr, 12);
    const sourceId = Array.from(hdr.subarray(16, 48), b => b.toString(16).padStart(2, "0")).join("");
    const bodySize = Number(u64(hdr, 48)), groupCount = u32(hdr, 56), colCount = u32(hdr, 60);
    const expectedCrc = u32(await this.read(this.size - 4, 4), 0);

    const secBytes = await this.read(64, secCount * 24);
    const sections = [], byType = new Map();
    for (let i = 0; i < secCount; i++) {
      const o = i * 24;
      const s = { index: i, type: u32(secBytes, o), flags: u32(secBytes, o + 4),
                  offset: Number(u64(secBytes, o + 8)), size: Number(u64(secBytes, o + 16)) };
      s.meta = SECTION_META[s.type] || { name: `CUSTOM_${s.type}`, label: `Section ${s.type}`, color: "#94a3b8" };
      sections.push(s); byType.set(s.type, s);
    }

    const sRows = byType.get(1), sCols = byType.get(2), sF1 = byType.get(3), sF2 = byType.get(4);
    const rowBytes = sRows ? await this.read(sRows.offset, sRows.size) : new Uint8Array(0);
    const rows = [];
    for (let g = 0; g < groupCount; g++) rows.push(u32(rowBytes, g * 4));

    const colBytes = sCols ? await this.read(sCols.offset, sCols.size) : new Uint8Array(0);
    const columns = [];
    let cp = 0, f1Off = sF1 ? sF1.offset : 0, f2Off = sF2 ? sF2.offset : 0;
    for (let c = 0; c < colCount; c++) {
      const seed = u64(colBytes, cp), nlen = u16(colBytes, cp + 8), plen = u16(colBytes, cp + 10), cflags = u32(colBytes, cp + 12);
      cp += 24;
      const name = td.decode(colBytes.subarray(cp, cp + nlen)); cp += nlen;
      const pipelineText = td.decode(colBytes.subarray(cp, cp + plen)); cp += plen;
      const pipeline = parsePipeline(pipelineText);
      const groups = [];
      let colF1 = 0, colF2 = 0;
      for (let g = 0; g < groupCount; g++) {
        const f1 = { segLen: u32(colBytes, cp), segCount: u32(colBytes, cp + 4), seed: u32(colBytes, cp + 8) };
        const f2 = { segLen: u32(colBytes, cp + 12), segCount: u32(colBytes, cp + 16), seed: u32(colBytes, cp + 20) };
        cp += 24;
        const b1 = fuse1Bytes(f1.segLen * f1.segCount), b2 = fuse2Bytes(f2.segLen * f2.segCount);
        groups.push({ group: g, rows: rows[g], f1, f2, f1Off, f2Off, b1, b2 });
        f1Off += b1; f2Off += b2; colF1 += b1; colF2 += b2;
      }
      columns.push({ index: c, name, pipelineText, pipeline, seed, flags: cflags, groups, colF1, colF2 });
    }
    return { name: this.name, size: this.size, magic, version, flags, secCount, sourceId,
             bodySize, groupCount, colCount, expectedCrc, sections, byType, rows, columns, view: this };
  }

  async verifyCrc(meta) {
    let c = 0;
    const chunk = 4 * 1024 * 1024;
    for (let pos = 0; pos < meta.bodySize; pos += chunk)
      c = crc32c(await this.read(pos, Math.min(chunk, meta.bodySize - pos)), c);
    return { computed: c >>> 0, expected: meta.expectedCrc, ok: (c >>> 0) === meta.expectedCrc };
  }

  async traceLookup(meta, colIdx, groupIdx, keyText, isHex = false) {
    const col = meta.columns[colIdx], gv = col.groups[groupIdx];
    const rawKey = isHex
      ? new Uint8Array((keyText.replace(/\s+/g, "").match(/.{1,2}/g) || []).map(h => parseInt(h, 16)))
      : te.encode(keyText);
    const sliced = applyPipeline(rawKey, col.pipeline);
    const hash = xxh3_64(sliced, col.seed);
    const hashHex = "0x" + hash.toString(16).padStart(16, "0");
    const fp9 = Number((hash >> 55n) & 0x1ffn);
    const fp4 = Number((hash >> 51n) & 0xfn);
    const res = { col: col.name, group: groupIdx, groupRows: gv.rows, hash, hashHex, fp9, fp4, blocks: [] };
    if (!gv.f1.segLen) return { ...res, outcome: "EMPTY_OR_SKIPPED" };

    const [h0, h1, h2, h3] = fuse4Locs(hash, gv.f1.seed, gv.f1.segLen, gv.f1.segCount);
    const read14 = async idx => {
      const bit = idx * 14, boff = bit >>> 3;
      const w = u32(await this.read(gv.f1Off + boff, 4), 0);
      return (w >>> (bit & 7)) & 0x3fff;
    };
    const [v0, v1, v2, v3] = await Promise.all([read14(h0), read14(h1), read14(h2), read14(h3)]);
    const val = (v0 ^ v1 ^ v2 ^ v3) & 0x3fff;
    const gotFp = val >>> 5, blk5 = val & 31;
    res.fuse1 = { locs: [h0, h1, h2, h3], vals: [v0, v1, v2, v3], xor: val, gotFp, blk5, match: gotFp === fp9 };
    if (gotFp !== fp9) return { ...res, outcome: "FUSE1_MISS" };
    if (blk5 < 30) return { ...res, outcome: "SINGLE_BLOCK_HIT", blocks: [blk5 * 2, blk5 * 2 + 1] };
    if (blk5 === 30) return { ...res, outcome: "HOT_KEY_SCAN_RG", blocks: Array.from({ length: 60 }, (_, i) => i) };

    if (!gv.f2.segLen) return { ...res, outcome: "FUSE1_MISS" };
    const [g0, g1, g2, g3] = fuse4Locs(hash, gv.f2.seed, gv.f2.segLen, gv.f2.segCount);
    const read64 = async idx => u64(await this.read(gv.f2Off + idx * 8, 8), 0);
    const [w0, w1, w2, w3] = await Promise.all([read64(g0), read64(g1), read64(g2), read64(g3)]);
    const v64 = (w0 ^ w1 ^ w2 ^ w3) & MASK64;
    const gotFp4 = Number((v64 >> 60n) & 0xfn), mask60 = v64 & ((1n << 60n) - 1n);
    res.fuse2 = { locs: [g0, g1, g2, g3], vals: [w0, w1, w2, w3], v64, gotFp4, mask60, match: gotFp4 === fp4 };
    if (gotFp4 !== fp4) return { ...res, outcome: "FUSE2_MISS" };
    const blocks = [];
    for (let b = 0; b < 60; b++) if ((mask60 >> BigInt(b)) & 1n) blocks.push(b);
    return { ...res, outcome: "MULTI_BLOCK_FUSE2_HIT", blocks };
  }
}
