// XXH3 follows xxHash 0.8.3 (Copyright 2012–2023 Yann Collet).
// BSD-2-Clause; see ../../../docs/xxhash-license.txt.
const u64 = x => BigInt.asUintN(64, x);
const low = x => x & 0xffffffffn;
const rotate = (x, n) => (u64(x << n) | (u64(x) >> (64n - n)));
const view = b => new DataView(b.buffer, b.byteOffset, b.byteLength);
const P1 = 0x9e3779b185ebca87n, P2 = 0xc2b2ae3d27d4eb4fn;
const P3 = 0x165667b19e3779f9n, P4 = 0x85ebca77c2b2ae63n, P5 = 0x27d4eb2f165667c5n;
const Q1 = 0x9e3779b1n, Q2 = 0x85ebca77n, Q3 = 0xc2b2ae3dn;
const secret = view(Uint8Array.from((
  'b8fe6c3923a44bbe7c01812cf721ad1cded46de9839097db7240a4a4b7b3671f' +
  'cb79e64eccc0e578825ad07dccff7221b8084674f743248ee03590e6813a264c' +
  '3c2852bb91c300cb88d0658b1b532ea371644897a20df94e3819ef46a9deacd8' +
  'a8fa763fe39c343ff9dcbbc7c70b4f1d8a51e04bcdb45931c89f7ec9d9787364' +
  'eac5ac8334d3ebc3c581a0fffa1363eb170ddd51b7f0da49d316552629d4689e' +
  '2b16be587d47a1fc8ff8b8d17ad031ce45cb3a8f95160428afd7fbcabb4b407e'
).match(/../g), b => parseInt(b, 16)));
const get64 = (d, i) => d.getBigUint64(i, true);
const get32 = (d, i) => BigInt(d.getUint32(i, true));
const fold = (a, b) => {
  const p = u64(a) * u64(b);
  return u64(p) ^ (p >> 64n);
};
const xorShift = (x, n) => u64(x) ^ (u64(x) >> n);
const legacyMix = x => xorShift(xorShift(xorShift(x, 33n) * P2, 29n) * P3, 32n);
const mix = x => xorShift(xorShift(x, 37n) * 0x165667919e3779f9n, 32n);
function swap(x, bytes) {
  let out = 0n;
  for (let i = 0; i < bytes; ++i) {
    out = (out << 8n) | (x & 255n);
    x >>= 8n;
  }
  return out;
}

export function fnvMix(bytes, seed) {
  let h = 0xcbf29ce484222325n ^ seed;
  for (const b of bytes) h = u64((h ^ BigInt(b)) * 0x100000001b3n);
  h = u64((h ^ (h >> 30n)) * 0xbf58476d1ce4e5b9n);
  return xorShift(xorShift(h, 27n) * 0x94d049bb133111ebn, 31n);
}

export function xxh64(bytes, seed) {
  const d = view(bytes), n = bytes.length;
  const round = (a, b) => u64(rotate(a + b * P2, 31n) * P1);
  let h = seed + P5, i = 0;
  if (n >= 32) {
    const a = [seed + P1 + P2, seed + P2, seed, seed - P1];
    for (; i + 32 <= n; i += 32) {
      for (let lane = 0; lane < 4; ++lane) a[lane] = round(a[lane], get64(d, i + lane * 8));
    }
    h = a.reduce((sum, x, j) => sum + rotate(x, [1n, 7n, 12n, 18n][j]), 0n);
    for (const x of a) h = (u64(h) ^ round(0n, x)) * P1 + P4;
  }
  h += BigInt(n);
  for (; i + 8 <= n; i += 8) h = rotate(h ^ round(0n, get64(d, i)), 27n) * P1 + P4;
  if (i + 4 <= n) {
    h = rotate(h ^ (get32(d, i) * P1), 23n) * P2 + P3;
    i += 4;
  }
  for (; i < n; ++i) h = rotate(h ^ (BigInt(bytes[i]) * P5), 11n) * P1;
  return legacyMix(h);
}

function xxh3Long(d, n, seed) {
  let key = secret;
  if (seed) {
    key = new DataView(new ArrayBuffer(192));
    for (let i = 0; i < 192; i += 16) {
      key.setBigUint64(i, get64(secret, i) + seed, true);
      key.setBigUint64(i + 8, get64(secret, i + 8) - seed, true);
    }
  }
  const acc = [Q3, P1, P2, P3, P4, Q2, P5, Q1];
  const stripe = (at, k) => {
    for (let i = 0; i < 8; ++i) {
      const word = get64(d, at + 8 * i), keyed = word ^ get64(key, k + 8 * i);
      acc[i ^ 1] = u64(acc[i ^ 1] + word);
      acc[i] = u64(acc[i] + low(keyed) * (keyed >> 32n));
    }
  };
  let at = 0;
  for (; at + 1024 < n; at += 1024) {
    for (let i = 0; i < 16; ++i) stripe(at + 64 * i, 8 * i);
    for (let i = 0; i < 8; ++i) acc[i] = u64((xorShift(acc[i], 47n) ^ get64(key, 128 + 8 * i)) * Q1);
  }
  for (let i = 0; at + 64 * (i + 1) < n; ++i) stripe(at + 64 * i, 8 * i);
  stripe(n - 64, 121);
  let h = BigInt(n) * P1;
  for (let i = 0; i < 8; i += 2) h += fold(acc[i] ^ get64(key, 11 + 8 * i), acc[i + 1] ^ get64(key, 19 + 8 * i));
  return mix(h);
}

export function xxh3(bytes, seed) {
  const d = view(bytes), n = bytes.length, len = BigInt(n);
  const s = i => get64(secret, i);
  if (n <= 16) {
    if (n > 8) {
      const a = get64(d, 0) ^ u64((s(24) ^ s(32)) + seed);
      const b = get64(d, n - 8) ^ u64((s(40) ^ s(48)) - seed);
      return mix(len + swap(a, 8) + b + fold(a, b));
    }
    if (n >= 4) {
      seed ^= swap(low(seed), 4) << 32n;
      const pair = (get32(d, 0) << 32n) | get32(d, n - 4);
      let h = pair ^ u64((s(8) ^ s(16)) - seed);
      h = u64((h ^ rotate(h, 49n) ^ rotate(h, 24n)) * 0x9fb21c651e98df25n);
      return xorShift((h ^ ((h >> 35n) + len)) * 0x9fb21c651e98df25n, 28n);
    }
    if (n) {
      const combined = BigInt(bytes[n >> 1]) << 24n | BigInt(bytes[0]) << 16n | len << 8n | BigInt(bytes[n - 1]);
      return legacyMix(combined ^ ((get32(secret, 0) ^ get32(secret, 4)) + seed));
    }
    return legacyMix(seed ^ s(56) ^ s(64));
  }
  if (n > 240) return xxh3Long(d, n, seed);
  const chunk = (p, k) => fold(get64(d, p) ^ u64(s(k) + seed), get64(d, p + 8) ^ u64(s(k + 8) - seed));
  let h = len * P1;
  if (n <= 128) {
    for (let i = 0; i * 32 < n; ++i) h += chunk(i * 16, i * 32) + chunk(n - 16 * (i + 1), i * 32 + 16);
    return mix(h);
  }
  for (let i = 0; i < 128; i += 16) h += chunk(i, i);
  h = mix(h);
  for (let i = 128; i + 16 <= n; i += 16) h += chunk(i, i - 125);
  return mix(h + chunk(n - 16, 119));
}

export const hashNames = ['Unknown', 'FNV-mix', 'XXH64', 'XXH3-64'];
export function hashBytes(id, bytes, seed) {
  const hash = [null, fnvMix, xxh64, xxh3][id];
  if (!hash) throw new Error('Unknown hash identifier');
  return hash(bytes, seed);
}

function crcTable(poly) {
  return Uint32Array.from({length: 256}, (_, i) => {
    for (let bit = 0; bit < 8; ++bit) i = (i >>> 1) ^ (i & 1 ? poly : 0);
    return i;
  });
}
const ieee = crcTable(0xedb88320), castagnoli = crcTable(0x82f63b78);
function crc(table, bytes, previous) {
  let x = previous ^ -1;
  for (const byte of bytes) x = (x >>> 8) ^ table[(x ^ byte) & 255];
  return (x ^ -1) >>> 0;
}
export const crc32 = (bytes, previous = 0) => crc(ieee, bytes, previous);
export const crc32c = (bytes, previous = 0) => crc(castagnoli, bytes, previous);

export function parsePipeline(text) {
  if (/^[ \t]*h[ \t]*\([ \t]*r[ \t]*\)[ \t]*(?![\s\S])/.test(text)) return {sliced: false};
  const parts = /^[ \t]*h[ \t]*\([ \t]*sub[ \t]*\([ \t]*r[ \t]*,[ \t]*(-?)[ \t]*(\d+)[ \t]*,[ \t]*(\d+)[ \t]*\)[ \t]*\)[ \t]*(?![\s\S])/.exec(text);
  if (!parts) throw new Error('Invalid pipeline');
  const magnitude = Number(parts[2]), length = Number(parts[3]);
  if (magnitude > 0x7fffffff || (parts[1] && !magnitude) || !length || length > 0xffffffff) throw new Error('Invalid slice bounds');
  return {sliced: true, offset: parts[1] ? -magnitude : magnitude, length};
}

export function sliceKey(bytes, pipe) {
  const start = !pipe.sliced ? 0 : Math.max(0, Math.min(bytes.length, pipe.offset < 0 ? bytes.length + pipe.offset : pipe.offset));
  return {start, bytes: bytes.subarray(start, pipe.sliced ? start + pipe.length : bytes.length)};
}

export function supportsPredicate(pipe, predicate, size) {
  return predicate === 'EQ' || (predicate === 'PREFIX' && pipe.sliced && pipe.offset >= 0 && size >= pipe.offset + pipe.length);
}
