// Bit-exact 1-OS-Page Branchless 64-Bit Ribbon (62-Block) FIDX v1 parser, XXH3-64, CRC32C & tracer.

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
  1: { name: "ROWS",     label: "Row Counts",                       color: "#38bdf8" },
  2: { name: "COLUMNS",  label: "Columns Catalog",                  color: "#818cf8" },
  3: { name: "RIBBON1",  label: "512-Stripe FP/BLK Ribbon (8..15b)", color: "#10b981" },
  4: { name: "RIBBON2",  label: "128b Ribbon 4..64b (fp1|mask)",    color: "#f59e0b" },
  5: { name: "BUCKETS",  label: "Delta+Varint Page Bounds",         color: "#ec4899" },
  6: { name: "PAGE_MAP", label: "LZ4 Parquet Page Map",             color: "#a855f7" },
  7: { name: "BUMP",     label: "BuRR Bumped Overflow Keys",        color: "#f43f5e" },
  8: { name: "GLOBAL",   label: "Cardinality-Gated Global Ribbon",  color: "#14b8a6" },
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

export function ribbonBytes(nblocks, rBits) { return nblocks ? (nblocks + 1) * rBits * 8 : 0; }

function parity64(x) {
  let lo = Number(x & MASK32), hi = Number((x >> 32n) & MASK32);
  let v = lo ^ hi;
  v ^= v >>> 16; v ^= v >>> 8; v ^= v >>> 4; v ^= v >>> 2; v ^= v >>> 1;
  return v & 1;
}

export function ribbonRow(hash, seed, nblocks) {
  const pos = mix64(hash);
  const numStarts = nblocks * 64 - 127;
  const smash = 32;
  const raw = Number((pos * BigInt(numStarts + 2 * smash)) >> 64n);
  const start = raw < smash ? 0 : (raw >= smash + numStarts ? numStarts - 1 : raw - smash);
  const coef = mix64(hash ^ ((BigInt(seed) * 0x9e3779b97f4a7c15n) & MASK64));
  const clo = (mix64(coef ^ 0xa0761d6478bd642fn) | 1n) & MASK64;
  const chi = mix64(coef ^ 0xe7037ed1a0b428dbn) & MASK64;
  return { start, clo, chi };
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

    const sRows = byType.get(1), sCols = byType.get(2), sF1 = byType.get(3), sF2 = byType.get(4),
          sBk = byType.get(5), sBump = byType.get(7), sGlob = byType.get(8);
    const rowBytes = sRows ? await this.read(sRows.offset, sRows.size) : new Uint8Array(0);
    const rows = [];
    for (let g = 0; g < groupCount; g++) rows.push(u32(rowBytes, g * 4));

    const colBytes = sCols ? await this.read(sCols.offset, sCols.size) : new Uint8Array(0);
    const bkAll = sBk ? await this.read(sBk.offset, sBk.size) : new Uint8Array(0);
    const bmpAll = sBump ? await this.read(sBump.offset, sBump.size) : new Uint8Array(0);
    const columns = [];
    let cp = 0, f2Off = sF2 ? sF2.offset : 0, bkRel = 0, bmpRel = 0, globOff = sGlob ? sGlob.offset : 0;
    let totalSmall = 0;
    for (let c = 0; c < colCount; c++) {
      const seed = u64(colBytes, cp), nlen = u16(colBytes, cp + 8), plen = u16(colBytes, cp + 10),
            cflags = u32(colBytes, cp + 12), glbNb = u32(colBytes, cp + 16), glbSd = u32(colBytes, cp + 20);
      cp += 24;
      const name = td.decode(colBytes.subarray(cp, cp + nlen)); cp += nlen;
      const pipelineText = td.decode(colBytes.subarray(cp, cp + plen)); cp += plen;
      const pipeline = parsePipeline(pipelineText);
      const isGlobal = (cflags & 1) !== 0;
      const globalSize = isGlobal ? ribbonBytes(glbNb, 9 + groupCount) : 0;
      const colGlobalOff = globOff;
      globOff += globalSize;
      const groups = [];
      let colF1 = 0, colTiny = 0, colF2 = 0;
      for (let g = 0; g < groupCount; g++) {
        const nb1 = u32(colBytes, cp), sb1 = u32(colBytes, cp + 4);
        const blkBits = sb1 >>> 24;
        const hasBump = (sb1 & 0x00800000) !== 0;
        const exactPages = (sb1 & 0x00400000) !== 0;
        const seed1 = sb1 & 0x003fffff;
        const fpBits = blkBits === 4 ? 8 : 9;
        const r1Bits = fpBits + blkBits;
        const blkBytes = r1Bits * 8;
        const b1Each = ribbonBytes(nb1, r1Bits);
        const f1 = { nblocks: nb1, seed: seed1, blkBits, fpBits, rBits: r1Bits, stride: blkBytes, runLen: groupCount };
        const f2 = { nblocks: u32(colBytes, cp + 8), seed: u32(colBytes, cp + 12), rBits: blkBits ? (1 << blkBits) : 0 };
        cp += 16;
        const b2 = ribbonBytes(f2.nblocks, f2.rBits);
        const dvLen = exactPages ? bkAll[bkRel] : 0;
        const gBkOff = (sBk ? sBk.offset : 0) + bkRel + 1;
        if (exactPages) bkRel += 1 + dvLen;
        const bumpCount = hasBump ? u16(bmpAll, bmpRel) : 0;
        const gBmpOff = (sBump ? sBump.offset : 0) + bmpRel + 2;
        if (hasBump) bmpRel += 2 + bumpCount * 10;
        groups.push({ group: g, rows: rows[g], blkBits, exactPages, hasBump, f1, f2,
                      f1Off: 0, f2Off, bkOff: gBkOff, bkLen: dvLen, bumpOff: gBmpOff, bumpCount, b1: b1Each, b2 });
        f2Off += b2; colF1 += b1Each; colF2 += b2;
        if (nb1 > 0 && nb1 < 256) colTiny += b1Each;
      }
      const striped = !isGlobal && colF1 > 262144;
      const smallSize = striped ? colTiny : colF1;
      const stripeSize = striped ? (colF1 - colTiny) : 0;
      totalSmall += smallSize;
      columns.push({ index: c, name, pipelineText, pipeline, seed, flags: cflags, isGlobal,
                     globalOff: colGlobalOff, globalSize, globalDesc: { nblocks: glbNb, seed: glbSd },
                     groups, colF1, colF2, striped, smallSize, stripeSize });
    }
    let totalTiny = 0;
    for (const col of columns) if (col.striped) totalTiny += col.smallSize;
    let t1aOff = sF1 ? sF1.offset : 0;
    let t1bOff = t1aOff + totalTiny;
    let t2Off = t1aOff + totalSmall;
    for (const col of columns) {
      col.colSmallBase = col.striped ? t1aOff : t1bOff;
      col.colR1Base = t2Off;
      let curSmall = col.colSmallBase;
      for (const gv of col.groups) {
        const inSmall = !col.striped || (gv.f1.nblocks > 0 && gv.f1.nblocks < 256);
        if (inSmall) { gv.f1Off = curSmall; curSmall += gv.b1; }
      }
      if (col.striped) {
        col.stripeOff = new Array(513);
        col.gStripeFpOff = new Array(groupCount * 512);
        col.gStripeBlkOff = new Array(groupCount * 512);
        let cur = 0;
        for (let k = 0; k < 512; k++) {
          col.stripeOff[k] = cur;
          for (let g = 0; g < groupCount; g++) {
            col.gStripeFpOff[g * 512 + k] = cur;
            const nb = col.groups[g].f1.nblocks;
            if (nb < 256) continue;
            const tblks = nb + 1;
            const s0 = Math.floor((k * tblks) / 512);
            const s1 = Math.floor(((k + 1) * tblks) / 512);
            const fpB = col.groups[g].f1.rBits - col.groups[g].blkBits;
            if (s1 > s0) cur += (s1 - s0) * fpB * 8;
          }
          for (let g = 0; g < groupCount; g++) {
            col.gStripeBlkOff[g * 512 + k] = cur;
            const nb = col.groups[g].f1.nblocks;
            const bb = col.groups[g].blkBits;
            if (nb < 256 || bb === 0) continue;
            const tblks = nb + 1;
            const s0 = Math.floor((k * tblks) / 512);
            const s1 = Math.floor(((k + 1) * tblks) / 512);
            if (s1 > s0) cur += (s1 - s0) * bb * 8;
          }
        }
        col.stripeOff[512] = cur;
      }
      if (col.striped) t1aOff += col.smallSize; else t1bOff += col.smallSize;
      t2Off += col.stripeSize;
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
    const bb = gv.blkBits, fpBits = gv.f1.fpBits, r1Bits = gv.f1.rBits, r2Bits = gv.f2.rBits;
    const fp9 = Number(hash >> BigInt(64 - fpBits));
    const fp1 = Number((hash >> 54n) & 0x1n);
    const res = { col: col.name, group: groupIdx, groupRows: gv.rows, exactPages: gv.exactPages, hash, hashHex, fp9, fp2: fp1, blocks: [], ranges: [], selectedRows: 0 };
    if (col.isGlobal) {
      const gc = meta.groupCount, gBits = 9 + gc;
      const rg = ribbonRow(hash, col.globalDesc.seed, col.globalDesc.nblocks);
      const bg = rg.start >>> 6, shg = BigInt(rg.start & 63), rshg = 63n - shg;
      const step = gBits * 8;
      const win = await this.read(col.globalOff + bg * step, 3 * step);
      let gv64 = 0n;
      for (let j = 0; j < gBits; j++) {
        const w0 = u64(win, j * 8), w1 = u64(win, step + j * 8), w2 = u64(win, 2 * step + j * 8);
        const wlo = ((w0 >> shg) | (((w1 << 1n) & MASK64) << rshg)) & MASK64;
        const whi = ((w1 >> shg) | (((w2 << 1n) & MASK64) << rshg)) & MASK64;
        if (parity64((wlo & rg.clo) ^ (whi & rg.chi))) gv64 |= 1n << BigInt(j);
      }
      const gotFp = Number(gv64 >> BigInt(gc));
      const rgHit = gotFp === fp9 && (((gv64 >> BigInt(groupIdx)) & 1n) !== 0n);
      res.fuse1 = { start: rg.start, block: bg, blkBits: 0, rBits: gBits, coeffHex: "0x" + rg.clo.toString(16).padStart(16, "0"), val: Number(gv64 & 0xffffn), gotFp, blk6: 0, match: rgHit };
      if (!rgHit) return { ...res, outcome: "RIBBON1_MISS" };
      return { ...res, outcome: "RG_FILTER_HIT", blocks: Array.from({ length: 63 }, (_, i) => i), ranges: [[0, gv.rows]], selectedRows: gv.rows };
    }
    if (!gv.f1.nblocks) return { ...res, outcome: "EMPTY_OR_SKIPPED" };

    const B = bb ? ((1 << bb) - 1) : 0;
    const bucketEnds = [];
    if (gv.exactPages && B > 0) {
      const bkBytes = await this.read(gv.bkOff, gv.bkLen);
      let pos = 0, acc = 0;
      for (let i = 0; i < B; i++) {
        let d = 0, sh = 0;
        for (;;) {
          const b = bkBytes[pos++];
          d |= (b & 0x7f) << sh;
          if ((b & 0x80) === 0) break;
          sh += 7;
        }
        acc += d;
        bucketEnds.push(acc);
      }
    }
    const emitExactRanges = maskB => {
      const ranges = [];
      let total = 0;
      for (let b = 0; b < B; ) {
        if (!((maskB >> BigInt(b)) & 1n)) { b++; continue; }
        let b1 = b;
        while (b1 + 1 < B && ((maskB >> BigInt(b1 + 1)) & 1n)) b1++;
        const s0 = b > 0 ? bucketEnds[b - 1] : 0;
        const e1 = Math.min(gv.rows, bucketEnds[b1]);
        if (s0 < e1) { ranges.push([s0, e1]); total += (e1 - s0); }
        b = b1 + 1;
      }
      return { ranges, selectedRows: total };
    };
    const emitUniformRanges = blocks => {
      const ranges = [];
      let total = 0;
      for (let i = 0; i < blocks.length; ) {
        let j = i;
        while (j + 1 < blocks.length && blocks[j + 1] === blocks[j] + 1) j++;
        const s0 = Math.floor((blocks[i] * gv.rows + 62) / 63);
        const e1 = Math.min(gv.rows, Math.floor(((blocks[j] + 1) * gv.rows + 62) / 63));
        if (s0 < e1) { ranges.push([s0, e1]); total += (e1 - s0); }
        i = j + 1;
      }
      return { ranges, selectedRows: total };
    };
    const r1 = ribbonRow(hash, gv.f1.seed, gv.f1.nblocks);
    const b1 = r1.start >>> 6, sh1 = BigInt(r1.start & 63), rsh1 = 63n - sh1;
    const tblks1 = gv.f1.nblocks + 1;
    const tier1 = !col.striped || gv.f1.nblocks < 256;
    const evalPlanes = (w0Buf, w1Buf, w2Buf, baseJ, count) => {
      let out = 0;
      for (let j = 0; j < count; j++) {
        const off = (baseJ + j) * 8;
        const w0 = u64(w0Buf, off), w1 = u64(w1Buf, off), w2 = u64(w2Buf, off);
        const wlo = ((w0 >> sh1) | (((w1 << 1n) & MASK64) << rsh1)) & MASK64;
        const whi = ((w1 >> sh1) | (((w2 << 1n) & MASK64) << rsh1)) & MASK64;
        out |= parity64((wlo & r1.clo) ^ (whi & r1.chi)) << j;
      }
      return out;
    };
    let gotFp = 0, blk6 = 0;
    if (tier1) {
      const r1BlkBytes = r1Bits * 8;
      const win0 = await this.read(gv.f1Off + b1 * r1BlkBytes, r1BlkBytes);
      const win1 = await this.read(gv.f1Off + (b1 + 1) * r1BlkBytes, r1BlkBytes);
      const win2 = await this.read(gv.f1Off + (b1 + 2) * r1BlkBytes, r1BlkBytes);
      gotFp = evalPlanes(win0, win1, win2, bb, fpBits);
      if (bb > 0) blk6 = evalPlanes(win0, win1, win2, 0, bb);
    } else {
      const planeOff = (blk, unitBytes, isBlk) => {
        const k = Math.floor(((blk + 1) * 512 - 1) / tblks1);
        const localB = blk - Math.floor((k * tblks1) / 512);
        const tbl = isBlk ? col.gStripeBlkOff : col.gStripeFpOff;
        return col.colR1Base + tbl[groupIdx * 512 + k] + localB * unitBytes;
      };
      const fpBytes = fpBits * 8;
      const fp0 = await this.read(planeOff(b1, fpBytes, false), fpBytes);
      const fp1 = await this.read(planeOff(b1 + 1, fpBytes, false), fpBytes);
      const fp2 = await this.read(planeOff(b1 + 2, fpBytes, false), fpBytes);
      gotFp = evalPlanes(fp0, fp1, fp2, 0, fpBits);
      if (gotFp === fp9 && bb > 0) {
        const bkBytes = bb * 8;
        const bk0 = await this.read(planeOff(b1, bkBytes, true), bkBytes);
        const bk1 = await this.read(planeOff(b1 + 1, bkBytes, true), bkBytes);
        const bk2 = await this.read(planeOff(b1 + 2, bkBytes, true), bkBytes);
        blk6 = evalPlanes(bk0, bk1, bk2, 0, bb);
      }
    }
    let bumpedHit = false;
    if (gotFp !== fp9 && gv.bumpCount > 0) {
      const bmpBytes = await this.read(gv.bumpOff, gv.bumpCount * 10);
      let lo = 0, hi = gv.bumpCount;
      while (lo < hi) {
        const mid = (lo + hi) >>> 1;
        const mh = u64(bmpBytes, mid * 10);
        if (mh === hash) {
          const bv = u16(bmpBytes, mid * 10 + 8);
          gotFp = fp9;
          blk6 = bb ? (bv & ((1 << bb) - 1)) : 0;
          bumpedHit = true;
          break;
        }
        if (mh < hash) lo = mid + 1; else hi = mid;
      }
    }
    const val = (gotFp << bb) | blk6;
    res.fuse1 = { start: r1.start, block: b1, blkBits: bb, rBits: r1Bits, coeffHex: "0x" + r1.clo.toString(16).padStart(16, "0"), val, gotFp, blk6, match: gotFp === fp9, bumped: bumpedHit };
    if (gotFp !== fp9) return { ...res, outcome: "RIBBON1_MISS" };
    if (bb === 0) return { ...res, outcome: "RG_FILTER_HIT", blocks: Array.from({ length: 63 }, (_, i) => i), ranges: [[0, gv.rows]], selectedRows: gv.rows };
    const expandBucket = b => {
      const s = Math.floor((b * 63 + B - 1) / B), e = Math.floor(((b + 1) * 63 + B - 1) / B);
      const arr = [];
      for (let k = s; k < e; k++) arr.push(k);
      return arr;
    };
    if (blk6 < B) {
      const blocks = expandBucket(blk6);
      const rinfo = gv.exactPages ? emitExactRanges(1n << BigInt(blk6)) : emitUniformRanges(blocks);
      return { ...res, outcome: "SINGLE_BLOCK_HIT", blocks, ...rinfo };
    }

    if (!gv.f2.nblocks) return { ...res, outcome: "RIBBON1_MISS" };
    const r2 = ribbonRow(hash, gv.f2.seed, gv.f2.nblocks);
    const b2 = r2.start >>> 6, sh2 = BigInt(r2.start & 63), rsh2 = 63n - sh2;
    const winR2 = await this.read(gv.f2Off + b2 * r2Bits * 8, 3 * r2Bits * 8);
    let v64 = 0n;
    for (let j = 0; j < r2Bits; j++) {
      const w0 = u64(winR2, j * 8), w1 = u64(winR2, (r2Bits + j) * 8), w2 = u64(winR2, (2 * r2Bits + j) * 8);
      const wlo = ((w0 >> sh2) | (((w1 << 1n) & MASK64) << rsh2)) & MASK64;
      const whi = ((w1 >> sh2) | (((w2 << 1n) & MASK64) << rsh2)) & MASK64;
      if (parity64((wlo & r2.clo) ^ (whi & r2.chi))) v64 |= 1n << BigInt(j);
    }
    const allB = (1n << BigInt(B)) - 1n;
    const gotFp1 = Number((v64 >> BigInt(B)) & 0x1n), maskB = v64 & allB;
    res.fuse2 = { start: r2.start, block: b2, rBits: r2Bits, v64, gotFp2: gotFp1, mask62: maskB, match: gotFp1 === fp1 };
    if (gotFp1 !== fp1 || maskB === 0n) return { ...res, outcome: "RIBBON2_MISS" };
    if (maskB === allB) return { ...res, outcome: "HOT_KEY_SCAN_RG", blocks: Array.from({ length: 63 }, (_, i) => i), ranges: [[0, gv.rows]], selectedRows: gv.rows };
    const blocks = [];
    for (let b = 0; b < B; b++) if ((maskB >> BigInt(b)) & 1n) blocks.push(...expandBucket(b));
    const rinfo = gv.exactPages ? emitExactRanges(maskB) : emitUniformRanges(blocks);
    return { ...res, outcome: "MULTI_BLOCK_RIBBON2_HIT", blocks, ...rinfo };
  }
}
