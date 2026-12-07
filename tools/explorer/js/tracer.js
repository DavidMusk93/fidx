import {check, leb, popcounts, range, u32} from './decode.js';
import {hashBytes, sliceKey, supportsPredicate} from './hash.js';
import {MIN_ROWS, PAGE, frameAt, legacyRows, readLegacy, readMapChunk, readPostingPage, readTier} from './parser.js';

const salts = [0x47b6137b, 0x44974d91, 0x8824ad5b, 0xa2b7289d, 0x705495c7, 0x2df1424b, 0x9efc4947, 0x5c6bfb31];
export const inline = ref => ref >= 0x80000000;
export function prepare(member, key, predicate = 'EQ') {
  const slice = sliceKey(key, member.pipe);
  const supported = supportsPredicate(member.pipe, predicate, key.length);
  return {key, predicate, slice, supported, hash: supported ? hashBytes(member.hash, slice.bytes, member.seed) : null};
}

export function legacyRank(data, slot) {
  check(Number.isInteger(slot) && slot >= 0 && slot < data.slots, 'Rank slot outside occupancy');
  const block = Math.floor(slot / 512), firstSlot = block * 512, byte = slot >>> 3;
  const prefix = data.ranks[block];
  let local = 0;
  for (let i = block * 64; i < byte; ++i) local += popcounts[data.bitmap[i]];
  local += popcounts[data.bitmap[byte] & ((1 << (slot & 7)) - 1)];
  return {block, firstSlot, prefix, local, scannedBits: slot - firstSlot, ordinal: prefix + local,
    storage: data.rankTable ? 'stored' : 'rebuilt from Roaring at open',
    checkpoint: data.rankTable ? range(data.rankTable.start + block * 4, 4) : null};
}

function legacyTrace(group, hash, data) {
  const slot = Number(hash % BigInt(data.slots));
  const occupied = Boolean(data.bitmap[slot >>> 3] & (1 << (slot & 7)));
  const detail = {kind: 'legacy', slot, occupied, tag: data.tag};
  if (!data.tag) detail.bitmap = range(data.start + 16 + (slot >>> 3), 1);
  if (!occupied) return {status: 'ok', rows: [], detail};
  detail.rank = legacyRank(data, slot);
  const ordinal = detail.rank.ordinal;
  const point = data.checkpoints + Math.floor(ordinal / 32) * 8;
  let at = data.offsets + u32(data.d, point), post = data.posts + u32(data.d, point + 4);
  for (let i = ordinal - ordinal % 32; i < ordinal; ++i) {
    const delta = leb(data.bytes, at, data.checkpoints);
    at = delta.pos;
    post += delta.value;
  }
  const count = leb(data.bytes, post, data.end);
  detail.ordinal = ordinal;
  detail.count = count.value;
  detail.checkpoint = range(data.start + point, 8);
  if (100 * count.value > 3 * group.rows) {
    detail.posting = range(data.start + post, count.pos - post);
    return {status: 'unavailable', reason: 'Legacy posting exceeds the 3% selectivity limit', rows: [], detail};
  }
  const list = legacyRows(data.bytes, count.pos, data.end, count.value, group.rows, true);
  detail.posting = range(data.start + post, list.end - post);
  detail.base = 0;
  detail.deltas = list.deltas;
  return {status: 'ok', rows: list.rows, detail};
}

function cancelled(signal) {
  if (signal?.aborted) throw new DOMException('Trace cancelled', 'AbortError');
}

async function tieredTrace(member, group, hash, signal) {
  const detail = {kind: 'tiered', addressing: 'direct bucket references', buckets: [], frames: [], bucketCount: 0, frameCount: 0};
  const finish = (rows = [], status = 'ok', reason) => ({rows, status, reason, detail});
  if (!group.filters) return finish([], 'ok', 'No indexed values in this group');
  const index = Number(((hash >> 32n) * BigInt(group.filters)) >> 32n);
  const bloom = await readTier(member, group, 'filter', index);
  const lo = Number(hash & 0xffffffffn);
  const bits = salts.map(salt => Math.imul(lo, salt) >>> 27);
  const present = bits.map((bit, lane) => Boolean((bloom.lanes[lane] >>> bit) & 1));
  detail.bloom = {...bloom, bits, present};
  if (present.includes(false)) return finish([], 'ok', 'At least one Bloom bit is clear');
  const fp = Number(hash >> 48n);
  const home = lo & (group.buckets - 1);
  let ref = 0;
  detail.fingerprint = fp;
  detail.home = home;
  for (let step = 0; ; ++step) {
    cancelled(signal);
    check(step < group.buckets, 'Bucket chain has no empty slot');
    const bucket = await readTier(member, group, 'directory', (home + step) & (group.buckets - 1));
    const matches = bucket.slots.flatMap((slot, i) => slot.ref && slot.fingerprint === fp ? [i] : []);
    ++detail.bucketCount;
    if (detail.buckets.length < 64) detail.buckets.push({...bucket, matches});
    if (matches.length > 1 || (matches.length && ref)) return finish([], 'unavailable', 'Multiple matching fingerprints');
    if (matches.length) ref = bucket.slots[matches[0]].ref;
    if (bucket.slots.some(slot => !slot.ref)) break;
  }
  if (!ref) return finish([], 'ok', 'No matching fingerprint in the probe chain');
  if (inline(ref)) {
    const row = ref & 0x7fffffff;
    check(row < group.rows, 'Inline row outside group');
    detail.inline = row;
    return finish([row]);
  }
  const rows = [];
  let remaining, last = 0, page;
  for (; ref; ) {
    cancelled(signal);
    const index = Math.floor(ref / PAGE);
    if (page?.index !== index) page = await readPostingPage(member, group, index);
    const frame = frameAt(page, group, ref % PAGE);
    check(remaining === undefined ? frame.remaining >= 2 && frame.base === 0 :
      frame.remaining === remaining && frame.base === last && frame.rows[0] > last, 'Inconsistent posting frame chain');
    for (const row of frame.rows) rows.push(row);
    ++detail.frameCount;
    if (detail.frames.length < 64) detail.frames.push({...frame, ref, page: index});
    remaining = frame.remaining - frame.rows.length;
    last = frame.last;
    ref = frame.next;
  }
  return finish(rows);
}

export function planPages(chunk, result) {
  let i = 0, readBytes = 0, totalBytes = 0, readPages = 0, usesDictionary = false;
  const fallback = result.status !== 'ok';
  const pages = chunk.pages.map(page => {
    while (i < result.rows.length && result.rows[i] < page.first) ++i;
    const read = fallback || (i < result.rows.length && result.rows[i] < page.first + page.rows);
    totalBytes += page.size;
    if (read) {
      readBytes += page.size;
      ++readPages;
      usesDictionary ||= page.dictionary;
    }
    return {...page, read};
  });
  const dictionary = chunk.dictionary && {...chunk.dictionary, read: fallback || usesDictionary};
  if (dictionary) {
    totalBytes += dictionary.size;
    if (dictionary.read) readBytes += dictionary.size;
  }
  return {pages, dictionary, readPages, readBytes, totalBytes, skippedBytes: totalBytes - readBytes,
    saved: totalBytes ? 1 - readBytes / totalBytes : null};
}

export async function traceGroup(member, group, prepared, map, mapColumn, signal) {
  cancelled(signal);
  let result;
  if (group.rows < MIN_ROWS || !prepared.supported) {
    result = {status: 'unavailable', rows: [], reason: group.rows < MIN_ROWS ? 'Group has fewer than 1,024 rows' : 'Predicate cannot use this pipeline'};
  } else if (member.tiered) {
    result = await tieredTrace(member, group, prepared.hash, signal);
  } else {
    result = legacyTrace(group, prepared.hash, await readLegacy(member, group));
  }
  cancelled(signal);
  const io = map && mapColumn != null ? planPages(await readMapChunk(map, group.ordinal, mapColumn, group.rows), result) : null;
  cancelled(signal);
  return {...result, group: group.ordinal, rowSpace: {origin: 0, count: group.rows}, io};
}
