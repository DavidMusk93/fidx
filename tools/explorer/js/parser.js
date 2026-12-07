import {crc32, crc32c, parsePipeline} from './hash.js';
import {align, check, dv, leb, le32, popcounts, range, roaring, safe, u16, u32, u64, decodeFrame} from './decode.js';

export const PAGE = 4096, MIN_ROWS = 1024;
const MAX_ROWS = 16777216, MAX_GROUPS = 1048576;
const text = new TextDecoder('utf-8', {ignoreBOM: true});
const ascii = new TextEncoder();
export const hex = bytes => Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
export const field = (label, value, start, size) => ({label, value, ...range(start, size)});
const zero = bytes => bytes.every(b => b === 0);
const equal = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
function compareBytes(a, b) {
  for (let i = 0; i < Math.min(a.length, b.length); ++i) if (a[i] !== b[i]) return a[i] - b[i];
  return a.length - b.length;
}

export class BlobSource {
  constructor(blob) {
    this.blob = blob;
    this.size = blob.size;
    this.bytesRead = 0;
    this.reads = 0;
  }
  async read(start, size) {
    check(Number.isSafeInteger(start) && Number.isSafeInteger(size) && start >= 0 && size >= 0 &&
      size <= this.size - start, 'Read outside file');
    const bytes = new Uint8Array(await this.blob.slice(start, start + size).arrayBuffer());
    check(bytes.length === size, 'Short file read');
    this.bytesRead += size;
    ++this.reads;
    return bytes;
  }
}

export async function openFile(source) {
  const prefix = await source.read(0, Math.min(source.size, 512));
  const d = dv(prefix), magic = text.decode(prefix.subarray(0, 4));
  check(magic === 'FIDB' || magic === 'FIDX', 'Expected FIDX or FIDB magic');
  check(prefix.length >= 8, 'Truncated file prefix');
  const version = u32(d, 4);
  if (magic === 'FIDX' && version !== 7) {
    const sealed = prefix[4] >= 5;
    const entry = {start: 0, size: source.size - (sealed ? 4 : 0)};
    entry.member = await readMember(source, entry, sealed, undefined, prefix);
    entry.name = entry.member.name;
    return {magic, version: entry.member.version, block: false, source, columns: [entry], sealed, fields: entry.member.fields};
  }
  check(prefix.length >= 48, 'Truncated block prefix');
  const size = u32(d, 8), count = u32(d, 12);
  if ((magic === 'FIDX' && version === 7) || (magic === 'FIDB' && version === 5))
    return readSharedBlock(source, prefix, size, count, magic, version);
  const sealed = version >= 3, start = version === 4 ? 64 : 48;
  const payloadEnd = source.size - (sealed ? 4 : 0);
  check(version >= 1 && version <= 4 && count >= 1 && count <= 1024 && size >= start + 4 + count * 21 &&
    size <= Math.min(payloadEnd, 8 * 1024 * 1024), 'Invalid FIDB envelope');
  const header = size <= prefix.length ? prefix.subarray(0, size) : await source.read(0, size);
  const h = dv(header);
  const identity = header.subarray(16, 48), stored = u32(h, size - 4);
  check(stored === (sealed ? 0 : crc32(header.subarray(0, -4))), 'FIDB header checksum mismatch');
  const fields = [field('Magic', magic, 0, 4), field('FIDB version', version, 4, 4),
    field('Header bytes', size, 8, 4), field('Column count', count, 12, 4), field('Source identity', hex(identity), 16, 32)];
  const columns = [];
  let at = start, next = size, previous;
  for (let i = 0; i < count; ++i) {
    check(at + 20 <= size - 4, 'Truncated column entry');
    const offset = safe(u64(h, at)), length = safe(u64(h, at + 8)), nameLength = u32(h, at + 16);
    check(offset === (version === 1 ? next : align(next, 64)) && length >= 72 &&
      length <= payloadEnd - offset && nameLength >= 1 && nameLength <= 4096 &&
      nameLength <= size - 4 - at - 20, 'Invalid FIDB member extent');
    const nameBytes = header.subarray(at + 20, at + 20 + nameLength);
    check(!nameBytes.includes(0) && (!previous || compareBytes(previous, nameBytes) < 0), 'Invalid FIDB name order');
    const name = text.decode(nameBytes);
    const prefetch = next < prefix.length ? prefix.subarray(next, Math.min(prefix.length, offset + length)) : undefined;
    columns.push({name, nameBytes, prefetch, start: offset, size: length, padding: range(next, offset - next), fields: [
      field('Member offset', offset, at, 8), field('Member bytes', length, at + 8, 8),
      field('Name length', nameLength, at + 16, 4), field('Column name', name, at + 20, nameLength),
    ]});
    at += 20 + nameLength;
    next = offset + length;
    previous = nameBytes;
  }
  let map;
  if (version === 4) {
    const offset = safe(u64(h, 48)), length = safe(u64(h, 56));
    check(offset === next && length > 0 && length === payloadEnd - next, 'Invalid PAGE_MAP extent');
    map = range(offset, length);
    fields.push(field('PAGE_MAP offset', offset, 48, 8), field('PAGE_MAP bytes', length, 56, 8));
    next += length;
  }
  check(next === payloadEnd && at === size - 4, 'FIDB directory does not cover file');
  fields.push(field(sealed ? 'Reserved' : 'Header CRC-32', stored, size - 4, 4));
  return {magic, version, block: true, source, columns, sealed, fields, identity, map, header: range(0, size)};
}

async function readSharedBlock(source, prefix, size, count, magic, version) {
  check(prefix.length >= 80 && count >= 1 && count <= 1024 && size >= 80 + count * 34 &&
    size <= Math.min(source.size - 4, 8 * 1024 * 1024), 'Invalid shared block header');
  const header = size <= prefix.length ? prefix.subarray(0, size) : await source.read(0, size);
  const h = dv(header), groups = u32(h, 64), payloadEnd = source.size - 4;
  check(groups <= MAX_GROUPS && 80 + groups * 4 <= size && u32(h, 68) === 0 &&
    u64(h, 72) === BigInt(payloadEnd), 'Invalid shared block rows or size');
  const identity = header.subarray(16, 48), rows = [];
  const fields = [field('Magic', magic, 0, 4), field(`${magic} version`, version, 4, 4),
    field('Shared header bytes', size, 8, 4), field('Column count', count, 12, 4),
    field('Source identity (shared)', hex(identity), 16, 32), field('PAGE_MAP offset', u64(h, 48), 48, 8),
    field('PAGE_MAP bytes', u64(h, 56), 56, 8), field('Row groups (shared)', groups, 64, 4),
    field('Reserved', 0, 68, 4), field('File bytes before CRC32C', payloadEnd, 72, 8)];
  for (let g = 0; g < groups; ++g) {
    const value = u32(h, 80 + g * 4);
    check(value <= MAX_ROWS, 'Invalid shared row count');
    rows.push(value);
    fields.push(field(`Group ${g} rows (shared)`, value, 80 + g * 4, 4));
  }
  const columns = [];
  let at = 80 + groups * 4, next = size, previous;
  for (let i = 0; i < count; ++i) {
    check(at + 32 <= size, 'Truncated shared column record');
    const offset = safe(u64(h, at)), length = safe(u64(h, at + 8)), seed = u64(h, at + 16);
    const nameLength = u16(h, at + 24), pipeLength = header[at + 26], hash = header[at + 27], flags = u16(h, at + 28);
    const recordSize = 32 + nameLength + pipeLength + groups * 12;
    check(nameLength >= 1 && nameLength <= 4096 && pipeLength >= 1 && pipeLength <= 64 &&
      hash >= 1 && hash <= 3 && !(flags & ~3) && u16(h, at + 30) === 0 && recordSize <= size - at &&
      offset === next && length <= payloadEnd - next, 'Invalid shared column metadata or extent');
    const nameBytes = header.subarray(at + 32, at + 32 + nameLength);
    const pipeBytes = header.subarray(at + 32 + nameLength, at + 32 + nameLength + pipeLength);
    check(!nameBytes.includes(0) && !pipeBytes.includes(0) && (!previous || compareBytes(previous, nameBytes) < 0),
      'Invalid shared column name or order');
    const name = text.decode(nameBytes), pipeText = text.decode(pipeBytes), pipe = parsePipeline(pipeText);
    const columnFields = [field('Column payload offset', offset, at, 8), field('Column payload bytes', length, at + 8, 8),
      field('Seed', seed, at + 16, 8), field('Column bytes', nameLength, at + 24, 2),
      field('Pipeline bytes', pipeLength, at + 26, 1), field('Hash identifier', hash, at + 27, 1),
      field('Layout flags', flags, at + 28, 2), field('Reserved', 0, at + 30, 2),
      field('Column name', name, at + 32, nameLength), field('Pipeline', pipeText, at + 32 + nameLength, pipeLength)];
    const entries = [];
    let pos = at + 32 + nameLength + pipeLength, cursor = offset, directory = 0, postings = 0, filter = 0;
    for (let ordinal = 0; ordinal < groups; ++ordinal, pos += 12) {
      const buckets = u32(h, pos), pages = u32(h, pos + 4), filters = u32(h, pos + 8), rowCount = rows[ordinal];
      validateLayout(rowCount, buckets, pages, filters, 6);
      const group = {ordinal, rows: rowCount, buckets, pages, filters, descriptor: range(pos, 12),
        rowDescriptor: range(80 + ordinal * 4, 4), directory: range(cursor, tierBytes(6, 'directory', buckets, flags))};
      cursor += group.directory.size;
      group.postings = range(cursor, pages * PAGE);
      cursor += group.postings.size;
      directory += group.directory.size;
      postings += group.postings.size;
      entries.push(group);
    }
    for (const group of entries) {
      group.filter = range(cursor, tierBytes(6, 'filter', group.filters, flags));
      cursor += group.filter.size;
      filter += group.filter.size;
    }
    check(cursor === offset + length, 'Shared column layouts do not cover payload');
    const member = {source, start: offset, size: length, version: 6, flags, shared: true, tiered: true,
      name, hash, seed, identity, pipe, pipeText, fields: columnFields, header: range(at, recordSize),
      groups: entries, totals: {header: 0, filter, directory, postings, legacy: 0}};
    columns.push({name, nameBytes, start: offset, size: length, fields: columnFields, member});
    at += recordSize;
    next += length;
    previous = nameBytes;
  }
  const mapStart = safe(u64(h, 48)), mapBytes = safe(u64(h, 56));
  check(at === size && (mapBytes ? mapStart === next && mapBytes === payloadEnd - next :
    mapStart === 0 && next === payloadEnd), 'Shared block map or directory does not cover file');
  return {magic, version, block: true, source, columns, sealed: true, shared: true, fields, identity,
    map: mapBytes ? range(mapStart, mapBytes) : undefined, header: range(0, size)};
}

export async function openMember(file, index) {
  const entry = file.columns[index];
  check(entry, 'Column outside envelope');
  if (entry.member) return entry.member;
  entry.pending ??= readMember(file.source, entry, file.sealed, file.identity, entry.prefetch)
    .then(member => entry.member = member)
    .finally(() => { delete entry.pending; });
  return entry.pending;
}

function tierBytes(version, tier, count, flags = 0) {
  const filter = tier === 'filter';
  if (version === 6 && (flags & (filter ? 1 : 2))) return count * (filter ? 32 : 96);
  if (version === 3) return count * (filter ? 64 : 128);
  const capacity = filter ? 127 : 42, width = filter ? 32 : 96, tail = count % capacity;
  return Math.floor(count / capacity) * PAGE + (tail ? align(tail * width + 4, 64) : 0);
}
function validateLayout(rows, buckets, pages, filters, version) {
  let cap = 4;
  while (cap * 16 * 85 < rows * 100) cap *= 2;
  check(!buckets ? !pages && !filters : rows >= MIN_ROWS && buckets >= 4 && buckets <= cap &&
    !(buckets & (buckets - 1)) && filters >= 1 && filters <= Math.ceil(rows / (version === 3 ? 16 : 24)) &&
    pages <= Math.ceil(rows * 16 / (PAGE - 544)), 'Invalid tier layout');
}
const slotsFor = rows => align(Math.floor(rows * 11 / 10), 8);
const rawSize = slots => slots / 8 + Math.ceil(slots / 512) * 4;

async function readMember(source, entry, sealed, expected, prefetched) {
  const start = entry.start;
  check(entry.size >= 72, 'Truncated FIDX member');
  const padding = entry.padding?.size ?? 0;
  const window = prefetched?.length >= padding + 72 ? prefetched
    : await source.read(start - padding, padding + Math.min(512, entry.size));
  check(zero(window.subarray(0, padding)), 'Nonzero member alignment bytes');
  const prefix = window.subarray(padding), d = dv(prefix);
  const version = prefix[4], size = u32(d, 8), groups = u32(d, 20);
  const hash = prefix[24], seed = u64(d, 28), nameLength = u32(d, 68), flags = u16(d, 6);
  const tiered = version >= 3;
  const headerSize = length => tiered ? align(80 + nameLength + length + 16 * groups, 64) : 80 + nameLength + length + 9 * groups;
  check(text.decode(prefix.subarray(0, 4)) === 'FIDX' && version >= 1 && version <= 6 && sealed === (version >= 5) &&
    prefix[5] === 0 && (version === 6 ? !(flags & ~3) : flags === 0) &&
    prefix[25] === Math.min(version, 3) && zero(prefix.subarray(26, 28)) &&
    hash >= 1 && hash <= (tiered ? 3 : 2) && groups <= MAX_GROUPS && nameLength >= 1 && nameLength <= 4096 &&
    u64(d, 12) === BigInt(entry.size) && size >= headerSize(1) && size <= Math.min(entry.size, headerSize(64)),
  'Invalid FIDX header');
  const header = size <= prefix.length ? prefix.subarray(0, size) : await source.read(start, size);
  const h = dv(header);
  const identity = header.subarray(36, 68), nameBytes = header.subarray(72, 72 + nameLength);
  const name = text.decode(nameBytes), pipeLength = u32(h, 72 + nameLength);
  const pipeStart = 76 + nameLength, pipeBytes = header.subarray(pipeStart, pipeStart + pipeLength);
  const pipeText = text.decode(pipeBytes), stored = u32(h, size - 4);
  check((!expected || equal(expected, identity)) && (!entry.nameBytes || equal(entry.nameBytes, nameBytes)), 'Member identity or name mismatch');
  check(!nameBytes.includes(0) && pipeLength >= 1 && pipeLength <= 64 && size === headerSize(pipeLength) &&
    stored === (sealed ? 0 : crc32(header.subarray(0, -4))), 'Invalid FIDX header size or checksum');
  const pipe = parsePipeline(pipeText);
  let unitIdentity = crc32(header.subarray(28, 36), crc32(identity));
  unitIdentity = crc32(le32(nameLength, pipeLength), unitIdentity);
  unitIdentity = crc32(pipeBytes, crc32(nameBytes, unitIdentity));
  if (hash !== 1) unitIdentity = crc32(Uint8Array.of(hash), unitIdentity);
  if (version !== 1) unitIdentity = crc32(Uint8Array.of(version), unitIdentity);
  const fields = [
    field('Magic', 'FIDX', start, 4), field('FIDX version', version, start + 4, 2),
    field('Flags', flags, start + 6, 2), field('Header bytes', size, start + 8, 4),
    field('Member bytes', entry.size, start + 12, 8), field('Row groups', groups, start + 20, 4),
    field('Hash identifier', hash, start + 24, 1), field('Encoding mode', prefix[25], start + 25, 1),
    field('Seed', seed, start + 28, 8), field('Source identity', hex(identity), start + 36, 32),
    field('Column bytes', nameLength, start + 68, 4), field('Column name', name, start + 72, nameLength),
    field('Pipeline bytes', pipeLength, start + pipeStart - 4, 4), field('Pipeline', pipeText, start + pipeStart, pipeLength),
    field(sealed ? 'Reserved' : 'Header CRC-32', stored, start + size - 4, 4),
  ];
  const entries = [];
  const counts = pipeStart + pipeLength;
  let at = tiered ? counts : counts + groups * 4, next = start + size;
  let directoryBytes = 0, filterBytes = 0, postingBytes = 0, legacyBytes = 0;
  for (let ordinal = 0; ordinal < groups; ++ordinal) {
    const pos = tiered ? at : counts + ordinal * 4, rows = u32(h, pos);
    check(rows <= MAX_ROWS, 'Invalid group row count');
    const group = {ordinal, rows, descriptor: range(start + pos, tiered ? 16 : 4)};
    if (tiered) {
      const buckets = u32(h, at + 4), pages = u32(h, at + 8), filters = u32(h, at + 12);
      validateLayout(rows, buckets, pages, filters, version);
      group.buckets = buckets;
      group.pages = pages;
      group.filters = filters;
      group.directory = range(next, tierBytes(version, 'directory', buckets, flags));
      next += group.directory.size;
      group.postings = range(next, pages * PAGE);
      next += group.postings.size;
      directoryBytes += group.directory.size;
      postingBytes += group.postings.size;
      at += 16;
    } else {
      const length = leb(header, at, size - 4);
      check(rows < MIN_ROWS ? length.value === 0 : length.value >= 20 &&
        length.value <= 20 + rawSize(slotsFor(rows)) + rows * 15 + Math.ceil(rows / 32) * 8, 'Invalid legacy group length');
      group.delta = range(start + at, length.pos - at);
      group.legacy = range(next, length.value);
      legacyBytes += length.value;
      next += length.value;
      at = length.pos;
    }
    entries.push(group);
    check(next - start <= entry.size, 'Group exceeds member extent');
  }
  if (tiered) for (const group of entries) {
    group.filter = range(next, tierBytes(version, 'filter', group.filters, flags));
    filterBytes += group.filter.size;
    next += group.filter.size;
  }
  check(next - start === entry.size && zero(header.subarray(at, size - 4)), 'Invalid FIDX extents or header padding');
  return {source, start, size: entry.size, version, flags, tiered, name, hash, seed, identity, unitIdentity,
    pipe, pipeText, fields, header: range(start, size), groups: entries,
    totals: {header: size, filter: filterBytes, directory: directoryBytes, postings: postingBytes, legacy: legacyBytes}};
}

export async function verifyTrailer(file, progress = () => {}, signal) {
  check(file.sealed, 'This version has no whole-file trailer');
  const end = file.source.size - 4;
  const expected = u32(dv(await file.source.read(end, 4)), 0);
  let actual = 0;
  for (let at = 0; at < end; at += 1024 * 1024) {
    if (signal?.aborted) throw new DOMException('Verification cancelled', 'AbortError');
    const size = Math.min(1024 * 1024, end - at);
    actual = crc32c(await file.source.read(at, size), actual);
    progress((at + size) / end);
  }
  return {expected, actual, valid: actual === expected, ...range(end, 4)};
}

function unitCheck(member, group, index, bytes, tier) {
  if (member.version >= 5) return;
  let crc = member.unitIdentity;
  if (member.version === 4 && tier) crc = crc32c(ascii.encode(tier === 'filter' ? 'FILT' : 'DIRS'), crc);
  crc = crc32c(le32(bytes.length, group.ordinal, index), crc);
  check(crc32c(bytes.subarray(0, -4), crc) === u32(dv(bytes), bytes.length - 4), 'Tier unit CRC32C mismatch');
}

export async function readTier(member, group, tier, index) {
  const filter = tier === 'filter', count = filter ? group.filters : group.buckets;
  check(index >= 0 && Number.isInteger(index) && index < count, 'Tier record outside group');
  const width = filter ? 32 : 96, extent = group[tier];
  const dense = member.version === 6 && Boolean(member.flags & (filter ? 1 : 2));
  const capacity = dense || member.version === 3 ? 1 : filter ? 127 : 42;
  const unit = Math.floor(index / capacity);
  const offset = dense ? index * width : member.version === 3 ? index * (width + 32) : unit * PAGE;
  const size = dense ? width : member.version === 3 ? width + 32 : Math.min(PAGE, extent.size - offset);
  const record = index % capacity * width, start = extent.start + offset + record;
  let bytes;
  if (member.version >= 5) bytes = await member.source.read(start, width);
  else {
    const page = await member.source.read(extent.start + offset, size);
    unitCheck(member, group, unit, page, tier);
    bytes = page.subarray(record, record + width);
  }
  const d = dv(bytes);
  return {index, start, dense, size: width, unit: range(extent.start + offset, size), ...(filter
    ? {lanes: Array.from({length: 8}, (_, i) => u32(d, i * 4))}
    : {slots: Array.from({length: 16}, (_, i) => ({fingerprint: u16(d, 2 * i), ref: u32(d, 32 + 4 * i)}))})};
}

export async function readPostingPage(member, group, index) {
  check(Number.isInteger(index) && index >= 0 && index < group.pages, 'Posting page outside group');
  const start = group.postings.start + index * PAGE;
  const bytes = await member.source.read(start, PAGE);
  unitCheck(member, group, index, bytes);
  const used = u32(dv(bytes), 0);
  check(used >= 4 && used <= PAGE - 4, 'Invalid posting page usage');
  return {bytes, used, index, ...range(start, PAGE)};
}

export function frameAt(page, group, offset) {
  const f = decodeFrame(page.bytes, offset, group.rows, page.index * PAGE + offset);
  return {...f, ...range(page.start + offset, f.end - offset)};
}

export async function readMap(file) {
  if (!file.map) return null;
  check(file.map.size >= 16, 'Truncated PAGE_MAP');
  const bytes = await file.source.read(file.map.start, 16), d = dv(bytes);
  const version = u32(d, 4), groups = u32(d, 8), columns = u32(d, 12);
  check(text.decode(bytes.subarray(0, 4)) === 'PMAP' && version === 1 && groups <= MAX_GROUPS &&
    columns === file.columns.length && 16 + groups * columns * 32 <= file.map.size, 'Unsupported or invalid PAGE_MAP directory');
  const productionOrder = ['domain', 'url_uri', 'url_path', 'client_real_ip'];
  const names = columns === 1 ? [file.columns[0].name]
    : columns === productionOrder.length && productionOrder.every(name => file.columns.some(e => e.name === name))
      ? productionOrder : null;
  return {file, version, groups, columns, names, ...file.map, fields: [
    field('Magic', 'PMAP', file.map.start, 4), field('Map version', version, file.map.start + 4, 4),
    field('Groups', groups, file.map.start + 8, 4), field('Indexed columns', columns, file.map.start + 12, 4),
  ]};
}

export async function readMapChunk(map, group, column, rows) {
  check(Number.isInteger(group) && Number.isInteger(column) && group >= 0 && group < map.groups &&
    column >= 0 && column < map.columns, 'PAGE_MAP chunk outside directory');
  const source = map.file.source, start = map.start + 16 + (group * map.columns + column) * 32;
  const bytes = await source.read(start, 32), d = dv(bytes), dictStart = u64(d, 0), dictSize = u32(d, 8);
  const count = u32(d, 12), offset = safe(u64(d, 16)), ordinal = u32(d, 24), flags = u32(d, 28);
  check(offset >= 16 + map.groups * map.columns * 32 && count <= (map.size - offset) / 24 &&
    count <= (rows ?? MAX_ROWS) && flags <= 1 && (dictSize ? dictStart >= 4n : dictStart === 0n), 'Invalid PAGE_MAP chunk');
  const fields = [field('Dictionary offset', dictStart, start, 8), field('Dictionary compressed bytes', dictSize, start + 8, 4),
    field('Data page count', count, start + 12, 4), field('Page list offset (map-relative)', offset, start + 16, 8),
    field('Parquet leaf ordinal', ordinal, start + 24, 4), field('All pages dictionary encoded', Boolean(flags), start + 28, 4)];
  const pages = [];
  let next = dictSize ? dictStart + BigInt(dictSize) : null, row = 0, allDictionary = Boolean(dictSize);
  // Read page ranges in bounded batches; the map directory and other chunks stay untouched.
  for (let i = 0; i < count; i += 1024) {
    const base = map.start + offset + i * 24, n = Math.min(count - i, 1024);
    const p = dv(await source.read(base, n * 24));
    for (let j = 0; j < n; ++j) {
      const at = j * 24, parquetOffset = u64(p, at), size = u32(p, at + 8), first = u32(p, at + 12);
      const length = u32(p, at + 16), dictionary = u32(p, at + 20);
      check(parquetOffset >= 4n && (next === null || parquetOffset === next) && size > 0 && first === row &&
        length > 0 && length <= (rows ?? MAX_ROWS) - row && dictionary <= 1 && (!dictionary || dictSize), 'Invalid PAGE_MAP page');
      pages.push({index: i + j, offset: parquetOffset, size, first, rows: length, dictionary: Boolean(dictionary),
        record: range(base + at, 24)});
      row += length;
      next = parquetOffset + BigInt(size);
      allDictionary &&= Boolean(dictionary);
    }
  }
  check((rows === undefined || rows === row) && allDictionary === Boolean(flags), 'PAGE_MAP row coverage or encoding mismatch');
  return {fields, ordinal, pages, rows: row, dictionaryOnly: Boolean(flags), dictionary: dictSize ? {offset: dictStart, size: dictSize} : null};
}

export async function readLegacy(member, group) {
  if (!group.legacy.size) return null;
  const {start, size} = group.legacy;
  const bytes = await member.source.read(start, size), d = dv(bytes), end = size - 4;
  const occupied = u32(d, 0), offsetBytes = u32(d, 4), postBytes = u32(d, 8), word = u32(d, 12);
  const tag = member.version === 2 ? word >>> 28 : 0;
  const slots = slotsFor(group.rows), rankBytes = Math.ceil(slots / 512) * 4;
  const posts = end - postBytes, checkpoints = posts - 8 * Math.ceil(occupied / 32), offsets = checkpoints - offsetBytes;
  check(occupied <= group.rows && (member.version === 2 ? word & 0x0fffffff : word) === group.ordinal &&
    offsets >= 16 && (tag === 0 ? offsets - 16 === rawSize(slots) : tag === 1 && offsets - 16 < rawSize(slots)) &&
    crc32(bytes.subarray(0, end), member.unitIdentity) === u32(d, end), 'Invalid legacy group or CRC-32');
  const raw = tag === 0, bitmapEnd = 16 + slots / 8;
  const decoded = raw ? {bitmap: bytes.subarray(16, bitmapEnd), containers: []} : roaring(bytes.subarray(16, offsets), slots, occupied);
  const ranks = new Uint32Array(rankBytes / 4);
  let total = 0;
  for (let i = 0; i < ranks.length; ++i) {
    ranks[i] = total;
    if (raw) check(u32(d, bitmapEnd + 4 * i) === total, 'Invalid bitmap rank');
    for (let j = i * 64; j < Math.min(i * 64 + 64, decoded.bitmap.length); ++j) total += popcounts[decoded.bitmap[j]];
  }
  check(total === occupied, 'Legacy occupancy mismatch');
  let at = offsets, position = 0, post = posts, remaining = group.rows;
  for (let i = 0; i < occupied; ++i) {
    const delta = leb(bytes, at, checkpoints);
    at = delta.pos;
    position += delta.value;
    check(position === post - posts, 'Invalid posting offset');
    if (i % 32 === 0) {
      const point = checkpoints + i / 32 * 8;
      check(u32(d, point) === at - offsets && u32(d, point + 4) === position, 'Invalid offset checkpoint');
    }
    const count = leb(bytes, post, end);
    check(count.value > 0 && count.value <= remaining, 'Invalid posting count');
    remaining -= count.value;
    post = count.pos;
    if (100 * count.value <= 3 * group.rows) post = legacyRows(bytes, post, end, count.value, group.rows).end;
  }
  check(at === checkpoints && post === end, 'Unexpected legacy group padding');
  const rankTable = raw ? range(start + bitmapEnd, rankBytes) : null;
  return {bytes, d, ...decoded, ranks, rankTable, slots, occupied, tag, start, offsets, checkpoints, posts, end,
    fields: [field('Occupied slots', occupied, start, 4), field('Offset bytes', offsetBytes, start + 4, 4),
      field('Posting bytes', postBytes, start + 8, 4), field('Group / occupancy tag', word, start + 12, 4),
      field(raw ? 'Raw bitmap' : 'Roaring occupancy', `${slots} slots`, start + 16, raw ? slots / 8 : offsets - 16),
      ...(raw ? [field('Bitmap rank checkpoints', ranks.length, start + bitmapEnd, rankBytes)] : []),
      field('Offset deltas', occupied, start + offsets, offsetBytes),
      field('Offset checkpoints', Math.ceil(occupied / 32), start + checkpoints, posts - checkpoints),
      field('Postings', `${postBytes} bytes`, start + posts, postBytes), field('CRC-32', u32(d, end), start + end, 4)]};
}

export function legacyRows(bytes, at, end, count, rowCount, collect = false) {
  const rows = [], deltas = [];
  let row = 0;
  for (let i = 0; i < count; ++i) {
    const delta = leb(bytes, at, end);
    at = delta.pos;
    row += delta.value;
    check((!i || delta.value > 0) && row < rowCount, 'Invalid legacy row delta');
    if (collect) {
      rows.push(row);
      deltas.push(delta.value);
    }
  }
  return {rows, deltas, end: at};
}
