export const check = (condition, message) => {
  if (!condition) throw new Error(message);
};
export const dv = bytes => new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
export const u32 = (d, i) => d.getUint32(i, true);
export const u16 = (d, i) => d.getUint16(i, true);
export const u64 = (d, i) => d.getBigUint64(i, true);
export function safe(value) {
  check(value <= BigInt(Number.MAX_SAFE_INTEGER), 'Offset exceeds browser integer precision');
  return Number(value);
}
export const le32 = (...values) => {
  const bytes = new Uint8Array(4 * values.length);
  const d = dv(bytes);
  values.forEach((v, i) => d.setUint32(4 * i, v, true));
  return bytes;
};
export const range = (start, size) => ({start, size});
export const align = (n, alignment) => Math.ceil(n / alignment) * alignment;

export function leb(bytes, pos, end = bytes.length) {
  let value = 0;
  for (let i = 0; i < 5 && pos < end; ++i) {
    const b = bytes[pos++];
    check(i < 4 || b < 16, 'LEB128 exceeds u32');
    value += (b & 127) * 2 ** (7 * i);
    if (b < 128) {
      check(i === 0 || b !== 0, 'Noncanonical LEB128');
      return {value, pos};
    }
  }
  throw new Error('Truncated LEB128');
}

export const popcounts = Uint8Array.from({length: 256}, (_, i) => {
  let count = 0;
  for (; i; i &= i - 1) ++count;
  return count;
});
export function roaring(bytes, slots, expected) {
  const d = dv(bytes), bitmap = new Uint8Array(slots / 8);
  check(bytes.length >= 8 && u32(d, 0) === 12346, 'Invalid Roaring cookie');
  const count = u32(d, 4);
  let at = 8 + count * 8, previous = -1, found = 0;
  check(at <= bytes.length && count <= Math.ceil(slots / 65536), 'Invalid Roaring directory');
  const containers = [];
  for (let i = 0; i < count; ++i) {
    const high = u16(d, 8 + i * 4), cardinality = 1 + u16(d, 10 + i * 4);
    const size = cardinality <= 4096 ? cardinality * 2 : 8192;
    check(high > previous && high * 65536 < slots && u32(d, 8 + count * 4 + i * 4) === at && size <= bytes.length - at,
      'Invalid Roaring container extent');
    containers.push({high, cardinality, type: cardinality <= 4096 ? 'Array' : 'Bitmap', ...range(at, size)});
    const base = high * 65536;
    if (cardinality <= 4096) {
      let last = -1;
      for (let j = 0; j < cardinality; ++j) {
        const low = u16(d, at + 2 * j);
        check(low > last && base + low < slots, 'Invalid Roaring array value');
        bitmap[(base + low) >>> 3] |= 1 << (low & 7);
        last = low;
      }
    } else {
      let bits = 0;
      for (let j = 0; j < 8192; ++j) {
        const byte = bytes[at + j], index = base / 8 + j;
        check(!byte || index < bitmap.length, 'Roaring bitmap exceeds slot range');
        if (index < bitmap.length) bitmap[index] = byte;
        bits += popcounts[byte];
      }
      check(bits === cardinality, 'Roaring bitmap cardinality mismatch');
    }
    previous = high;
    found += cardinality;
    at += size;
  }
  check(at === bytes.length && found === expected, 'Roaring extent or occupancy mismatch');
  return {bitmap, containers};
}

export function streamVByte(bytes, at, end, count) {
  const deltas = [], controls = at;
  at += Math.ceil(count / 4);
  check(at <= end, 'Truncated StreamVByte controls');
  for (let i = 0; i < count; ++i) {
    const width = 1 + ((bytes[controls + (i >>> 2)] >>> (2 * (i & 3))) & 3);
    check(at + width <= end && (width === 1 || bytes[at + width - 1] !== 0), 'Invalid StreamVByte value');
    let n = 0;
    for (let b = 0; b < width; ++b) n += bytes[at++] * 2 ** (8 * b);
    deltas.push(n);
  }
  return {deltas, end: at};
}

export function bp128(bytes, at, end) {
  const width = bytes[at++], d = dv(bytes);
  check(width >= 1 && width <= 24 && at + 16 * width <= end, 'Invalid BP128 width or extent');
  const deltas = [], mask = (1 << width) - 1;
  for (let i = 0; i < 32; ++i) {
    const bit = i * width, shift = bit & 31;
    for (let lane = 0; lane < 4; ++lane) {
      const word = at + (bit >>> 5) * 16 + lane * 4;
      let value = u32(d, word) >>> shift;
      if (shift + width > 32) value |= u32(d, word + 16) << (32 - shift);
      deltas.push(value & mask);
    }
  }
  return {deltas, end: at + 16 * width, width};
}

export function decodeFrame(bytes, offset, rowCount, ref) {
  const d = dv(bytes), used = u32(d, 0);
  check(used <= 4092 && offset >= 4 && offset + 16 < used, 'Invalid posting frame extent');
  const remaining = u32(d, offset), last = u32(d, offset + 4);
  const base = u32(d, offset + 8), next = u32(d, offset + 12);
  check(remaining > 0 && remaining <= rowCount && base <= last && last < rowCount &&
    (remaining > 128 ? next > ref : next === 0), 'Invalid posting frame header');
  const packed = remaining >= 128 ? bp128(bytes, offset + 16, used) : streamVByte(bytes, offset + 16, used, remaining);
  let row = base;
  const rows = packed.deltas.map((delta, i) => {
    row += delta;
    check((!i || delta > 0) && row < rowCount, 'Invalid posting row delta');
    return row;
  });
  check(row === last, 'Posting last row mismatch');
  return {remaining, last, base, next, rows, deltas: packed.deltas, end: packed.end, width: packed.width,
    codec: remaining >= 128 ? 'BP128' : 'StreamVByte'};
}
