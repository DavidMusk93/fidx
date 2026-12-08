// Bit-exact entropy-optimal FIDX v1 parser (SoA TAGS/REFS, REF16, 1B short postings),
// XXH3-64, CRC32C, BP128/StreamVByte decoder & lookup tracer.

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
  1: { name: "ROWS",     label: "Row Counts",       color: "#38bdf8" },
  2: { name: "COLUMNS",  label: "Columns",          color: "#818cf8" },
  3: { name: "TAGS",     label: "SoA Tags (fp16)",  color: "#10b981" },
  4: { name: "REFS",     label: "SoA Refs (16/32)", color: "#f59e0b" },
  5: { name: "POSTINGS", label: "Compact Postings", color: "#f43f5e" },
  6: { name: "PAGE_MAP", label: "Parquet Map",      color: "#a855f7" },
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

export function decodePostingFrame(bytes, relOff) {
  const tag = bytes[relOff];
  let isShort = tag >= 2 && tag < 128;
  let remaining, lastRow, prevRow, nextRef, p;
  if (isShort) {
    remaining = tag; prevRow = 0; nextRef = 0; p = relOff + 1;
  } else if (tag === 0x80) {
    remaining = u32(bytes, relOff + 1);
    lastRow = u32(bytes, relOff + 5);
    prevRow = u32(bytes, relOff + 9);
    nextRef = u32(bytes, relOff + 13);
    p = relOff + 17;
  } else {
    throw new Error(`Invalid posting tag 0x${tag.toString(16)}`);
  }
  const take = Math.min(remaining, 128);
  const isFirst = prevRow === 0;
  let row = prevRow;
  const rows = [];
  let encoding = (!isShort && take === 128) ? "BP128" : (isShort ? "ShortSVB (1B hdr)" : "SVB Tail");
  let width = 0;

  if (!isShort && take === 128) {
    width = bytes[p++];
    const lanes = [new Uint32Array(32), new Uint32Array(32), new Uint32Array(32), new Uint32Array(32)];
    for (let wi = 0; wi < width; wi++) for (let l = 0; l < 4; l++) { lanes[l][wi] = u32(bytes, p); p += 4; }
    const mask = ((1 << width) - 1) >>> 0;
    for (let i = 0; i < 32; i++) {
      const bit = i * width, word = bit >>> 5, shift = bit & 31;
      for (let l = 0; l < 4; l++) {
        let d = (lanes[l][word] >>> shift) & mask;
        if (shift + width > 32) d |= (lanes[l][word + 1] << (32 - shift)) & mask;
        const idx = i * 4 + l;
        row = (idx === 0 && isFirst) ? d : (row + d);
        rows.push(row);
      }
    }
  } else {
    const ctrlLen = Math.ceil(take / 4);
    const ctrl = bytes.subarray(p, p + ctrlLen);
    p += ctrlLen;
    for (let i = 0; i < take; i++) {
      const len = ((ctrl[i >>> 2] >>> ((i & 3) * 2)) & 3) + 1;
      let d = 0;
      for (let b = 0; b < len; b++) d |= bytes[p++] << (8 * b);
      row = (i === 0 && isFirst) ? d : (row + d);
      rows.push(row);
    }
  }
  if (isShort) lastRow = rows[rows.length - 1];
  return { remaining, lastRow, prevRow, nextRef, take, encoding, width, isShort, byteLen: p - relOff, rows };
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

    const sRows = byType.get(1), sCols = byType.get(2), sTags = byType.get(3), sRefs = byType.get(4), sPost = byType.get(5);
    const rowBytes = sRows ? await this.read(sRows.offset, sRows.size) : new Uint8Array(0);
    const rows = [];
    for (let g = 0; g < groupCount; g++) rows.push(u32(rowBytes, g * 4));

    const colBytes = sCols ? await this.read(sCols.offset, sCols.size) : new Uint8Array(0);
    const columns = [];
    let cp = 0, tOff = sTags ? sTags.offset : 0, rOff = sRefs ? sRefs.offset : 0, pOff = sPost ? sPost.offset : 0;
    for (let c = 0; c < colCount; c++) {
      const seed = u64(colBytes, cp), nlen = u16(colBytes, cp + 8), plen = u16(colBytes, cp + 10), cflags = u32(colBytes, cp + 12);
      cp += 24;
      const name = td.decode(colBytes.subarray(cp, cp + nlen)); cp += nlen;
      const pipelineText = td.decode(colBytes.subarray(cp, cp + plen)); cp += plen;
      const pipeline = parsePipeline(pipelineText);
      const groups = [];
      let colTags = 0, colRefs = 0, colPostBytes = 0;
      for (let g = 0; g < groupCount; g++) {
        const buckets = u32(colBytes, cp), gflags = u32(colBytes, cp + 4), postBytes = u32(colBytes, cp + 8);
        cp += 12;
        const ref16 = (gflags & 1) !== 0;
        const refBlock = ref16 ? 32 : 64;
        groups.push({ group: g, rows: rows[g], buckets, flags: gflags, ref16, postBytes, tagOff: tOff, refOff: rOff, postOff: pOff });
        tOff += buckets * 32; rOff += buckets * refBlock; pOff += postBytes;
        colTags += buckets * 32; colRefs += buckets * refBlock; colPostBytes += postBytes;
      }
      columns.push({ index: c, name, pipelineText, pipeline, seed, flags: cflags, groups, colTags, colRefs, colPostBytes });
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
    const hashLow32 = Number(hash & MASK32);
    const rawFp = Number((hash >> 48n) & 0xffffn);
    const fp = rawFp === 0 ? 1 : rawFp;
    const steps = { col: col.name, group: groupIdx, groupRows: gv.rows, ref16: gv.ref16, rawKey, sliced, hash, hashHex, fp };

    if (!gv.buckets) return { ...steps, outcome: "EMPTY_OR_SKIPPED", candidates: [] };

    const homeBucket = hashLow32 & (gv.buckets - 1);
    const probed = [];
    let foundRef = 0, ambiguous = false, refsTouched = false;

    for (let step = 0; step < gv.buckets; step++) {
      const bIdx = (homeBucket + step) & (gv.buckets - 1);
      const tBytes = await this.read(gv.tagOff + bIdx * 32, 32);
      const matches = [];
      for (let s = 0; s < 16; s++) if (u16(tBytes, s * 2) === fp) matches.push(s);
      probed.push({ bucketIdx: bIdx, matches, stoppedAtEmpty: u16(tBytes, 30) === 0 });
      if (matches.length > 0) {
        if (foundRef || matches.length > 1) { ambiguous = true; break; }
        refsTouched = true;
        const slot = matches[0];
        if (gv.ref16) {
          const rBytes = await this.read(gv.refOff + bIdx * 32 + slot * 2, 2);
          foundRef = (0x80000000 | u16(rBytes, 0)) >>> 0;
        } else {
          const rBytes = await this.read(gv.refOff + bIdx * 64 + slot * 4, 4);
          foundRef = u32(rBytes, 0);
        }
      }
      if (u16(tBytes, 30) === 0) break;
    }
    steps.probe = { homeBucket, probed, foundRef, ambiguous, refsTouched };
    if (ambiguous) return { ...steps, outcome: "UNAVAILABLE_FP_COLLISION", candidates: [] };
    if (!foundRef) return { ...steps, outcome: "TAG_MISS", candidates: [] };
    if ((foundRef & 0x40000000) !== 0 && (foundRef & 0x80000000) === 0) {
      return { ...steps, outcome: "OMITTED_HOT_KEY", omittedCount: (foundRef & 0x3fffffff) >>> 0, candidates: [] };
    }
    if ((foundRef & 0x80000000) !== 0) {
      return { ...steps, outcome: gv.ref16 ? "INLINE_REF16_HIT" : "INLINE_HIT", candidates: [(foundRef & 0x7fffffff) >>> 0] };
    }

    const postBytes = await this.read(gv.postOff, gv.postBytes);
    const frames = [], candidates = [];
    let ref = foundRef;
    while (ref) {
      const fr = decodePostingFrame(postBytes, ref - 1);
      frames.push({ ref, ...fr });
      for (const r of fr.rows) candidates.push(r);
      ref = fr.nextRef;
    }
    steps.postings = { frames };
    return { ...steps, outcome: "POSTING_HIT", candidates };
  }
}
