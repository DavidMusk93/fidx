import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtemp, open, readFile, rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {crc32, crc32c, hashBytes, parsePipeline, sliceKey} from './js/hash.js';
import {BlobSource, openFile, openMember, readLegacy, readMap, readMapChunk, readTier, verifyTrailer} from './js/parser.js';
import {legacyRank, prepare, traceGroup} from './js/tracer.js';
import {inputBytes} from './js/trace-panel.js';
import {demoFile} from './js/demo.js';

const root = fileURLToPath(new URL('../..', import.meta.url));
const work = await mkdtemp(join(tmpdir(), 'fidx-explorer-'));
const encode = new TextEncoder();
try {
  let executable = process.argv[2];
  if (!executable) {
    const build = join(work, 'build');
    execFileSync('cmake', ['-S', root, '-B', build, '-DCMAKE_BUILD_TYPE=Release'], {stdio: 'inherit'});
    execFileSync('cmake', ['--build', build, '--target', 'fidx-explorer-fixture'], {stdio: 'inherit'});
    executable = join(build, 'fidx-explorer-fixture');
  }
  const oracle = execFileSync(resolve(executable), [work], {encoding: 'utf8', maxBuffer: 32 * 1024 * 1024});
  const files = new Map(), coverage = new Set();
  let hashes = 0, lookups = 0;
  for (const line of oracle.trimEnd().split('\n')) {
    const fields = line.split('\t');
    if (fields[0] === 'h') {
      const [, n, seed, fnv, xxh, x3, ieee, castagnoli] = fields;
      const bytes = Uint8Array.from({length: Number(n)}, (_, i) => (i * 97 + Math.floor(i / 7) + 128) & 255);
      for (const [i, expected] of [fnv, xxh, x3].entries()) {
        assert.equal(hashBytes(i + 1, bytes, BigInt(`0x${seed}`)), BigInt(`0x${expected}`), `hash ${i + 1}, ${n}, seed ${seed}`);
      }
      assert.equal(crc32(bytes), parseInt(ieee, 16));
      assert.equal(crc32c(bytes), parseInt(castagnoli, 16));
      const half = bytes.length >>> 1;
      assert.equal(crc32c(bytes.subarray(half), crc32c(bytes.subarray(0, half))), parseInt(castagnoli, 16));
      ++hashes;
      continue;
    }
    const [, name, column, group, pred, key, status, count, rows] = fields;
    if (!files.has(name)) {
      const source = new BlobSource(new Blob([await readFile(join(work, name))]));
      const file = await openFile(source);
      if (name.startsWith('v')) assert.equal(file.version, Number(name[1]));
      if (name.startsWith('block')) assert.equal(file.version, Number(name[5]));
      if (name === 'demo.fidx' || name === 'shared.fidx') {
        assert.equal(file.version, 7);
        assert.equal(file.magic, 'FIDX');
        assert.equal(file.block, true);
      }
      if (name === 'block5.fidx' || name === 'shared-legacy.fidx') {
        assert.equal(file.version, 5);
        assert.equal(file.magic, 'FIDB');
        assert.equal(file.shared, true);
      }
      if (name.startsWith('v')) assert.equal(file.block, false);
      const member = await openMember(file, 0), map = await readMap(file);
      assert.equal(member.name, column);
      assert.equal(member.seed, 0xfedcba9876543210n);
      assert.deepEqual(member.groups.map(g => g.rows), [2048, 12, 1024, 180000]);
      assert(source.bytesRead < Math.min(source.size, 2048));
      if (file.sealed) assert.equal((await verifyTrailer(file)).valid, true);
      files.set(name, {file, member, map});
    }
    const {member, map} = files.get(name);
    const result = await traceGroup(member, member.groups[Number(group)],
      prepare(member, encode.encode(key), pred === '1' ? 'EQ' : 'PREFIX'), map, 0);
    assert.equal(result.status, status === '0' ? 'ok' : 'unavailable', `${name}, g${group}, ${key}`);
    assert.deepEqual(result.rows, rows ? rows.split(',').map(Number) : [], `${name}, g${group}, ${key}`);
    if (result.status === 'unavailable') assert.equal(result.detail?.count ?? 0, Number(count));
    const detail = result.detail;
    assert.deepEqual(result.rowSpace, {origin: 0, count: member.groups[Number(group)].rows});
    for (const frame of detail?.frames ?? []) {
      let row = frame.base;
      assert.deepEqual(frame.deltas.map(delta => row += delta), frame.rows);
      if (frame.deltas[0] === 0) coverage.add('zero first delta');
      if (frame.base === 0 && frame.rows[0] > 0) coverage.add('nonzero first match');
    }
    if (detail?.deltas) {
      let row = detail.base;
      assert.deepEqual(detail.deltas.map(delta => row += delta), result.rows);
    }
    if (detail?.rank) {
      const data = await readLegacy(member, member.groups[Number(group)]);
      let expectedRank = 0;
      for (let bit = 0; bit < detail.slot; ++bit) expectedRank += (data.bitmap[bit >>> 3] >>> (bit & 7)) & 1;
      assert.equal(detail.rank.ordinal, expectedRank);
      assert.equal(detail.rank.prefix + detail.rank.local, expectedRank);
      assert(detail.rank.scannedBits >= 0 && detail.rank.scannedBits <= 511);
      assert.equal(Boolean(detail.rank.checkpoint), !data.tag);
      if (detail.rank.checkpoint) assert.equal(data.d.getUint32(detail.rank.checkpoint.start - data.start, true), detail.rank.prefix);
      coverage.add(data.tag ? 'Roaring rank' : 'stored rank');
    }
    if (detail?.inline !== undefined) coverage.add('inline');
    if (detail?.frameCount > 1) coverage.add('multi-frame');
    if (detail?.frames?.some(f => f.codec === 'BP128')) coverage.add('BP128');
    if (detail?.frames?.some(f => f.codec === 'StreamVByte')) coverage.add('StreamVByte');
    if (detail?.bloom?.present.includes(false)) coverage.add('Bloom reject');
    if (result.status === 'ok' && pred === '2') coverage.add('prefix');
    if (group === '1' && result.status === 'unavailable') coverage.add('short group');
    ++lookups;
  }
  assert.deepEqual([...coverage].sort(), ['BP128', 'Bloom reject', 'Roaring rank', 'StreamVByte', 'inline', 'multi-frame',
    'nonzero first match', 'prefix', 'short group', 'stored rank', 'zero first delta']);
  assert.equal(files.size, 20);
  for (const {member} of files.values()) {
    const empty = prepare(member, encode.encode(''));
    assert.deepEqual((await traceGroup(member, member.groups[0], empty)).rows, [0]);
    assert.deepEqual((await traceGroup(member, member.groups[2], empty)).rows, [0, 17]);
    assert.deepEqual((await traceGroup(member, member.groups[2], prepare(member, encode.encode('solo')))).rows, [7]);
  }
  for (let flags = 0; flags <= 3; ++flags) {
    const member = files.get(`v6-flags${flags}.fidx`).member;
    assert.equal(member.flags, flags);
    for (const group of member.groups) {
      if (flags & 1) assert.equal(group.filter.size, group.filters * 32);
      if (flags & 2) assert.equal(group.directory.size, group.buckets * 96);
      if (group.filters > 1) {
        const first = await readTier(member, group, 'filter', 0);
        const last = await readTier(member, group, 'filter', group.filters - 1);
        if (flags & 1) assert.equal(last.start + 32, group.filter.start + group.filter.size);
        assert.equal(first.dense, Boolean(flags & 1));
      }
      if (group.buckets > 42) {
        const last = await readTier(member, group, 'directory', group.buckets - 1);
        if (flags & 2) assert.equal(last.start + 96, group.directory.start + group.directory.size);
        assert.equal(last.dense, Boolean(flags & 2));
      }
    }
  }
  const shared = files.get('shared.fidx').file;
  assert.equal(shared.shared, true);
  assert.deepEqual(shared.columns.map(c => c.name), ['key', 'prefix']);
  const sharedPrefix = await openMember(shared, 1);
  assert.deepEqual(sharedPrefix.groups.map(g => g.rowDescriptor), shared.columns[0].member.groups.map(g => g.rowDescriptor));
  assert.equal(sharedPrefix.totals.header, 0);
  assert.equal(shared.columns[0].start, shared.header.size);
  assert.equal(shared.columns[1].start, shared.columns[0].start + shared.columns[0].size);
  const legacyShared = files.get('shared-legacy.fidx').file;
  assert.deepEqual(legacyShared.columns.map(c => [c.name, c.start, c.size]),
    shared.columns.map(c => [c.name, c.start, c.size]));
  assert.deepEqual((await openMember(legacyShared, 1)).groups, sharedPrefix.groups);
  const sharedData = await readFile(join(work, 'shared.fidx'));
  for (const [magic, version] of [['FIDB', 7], ['FIDB', 8], ['FIDX', 5], ['FIDX', 8], ['FIDX', 0], ['FIDX', 0x107]]) {
    const damaged = Buffer.from(sharedData);
    damaged.write(magic, 0, 'ascii');
    damaged.writeUInt32LE(version, 4);
    damaged.writeUInt32LE(crc32c(damaged.subarray(0, -4)), damaged.length - 4);
    await assert.rejects(() => openFile(new BlobSource(new Blob([damaged]))), /Invalid/);
  }
  for (const [at, value] of [[68, 1], [80, 0xffffffff], [shared.columns[0].member.header.start + 28, 128]]) {
    const damaged = Buffer.from(sharedData);
    damaged.writeUInt32LE(value, at);
    await assert.rejects(() => openFile(new BlobSource(new Blob([damaged]))), /shared|Shared|tier/);
  }
  const v2 = files.get('v2.fidx').member;
  assert((await readLegacy(v2, v2.groups[0])).containers.some(c => c.type === 'Array'));
  assert((await readLegacy(v2, v2.groups[3])).containers.some(c => c.type === 'Bitmap'));
  const raw = await readLegacy(files.get('v1.fidx').member, files.get('v1.fidx').member.groups[0]);
  for (const slot of [0, 511, 512, 1023, raw.slots - 1]) {
    const rank = legacyRank(raw, slot);
    let expected = 0;
    for (let bit = 0; bit < slot; ++bit) expected += (raw.bitmap[bit >>> 3] >>> (bit & 7)) & 1;
    assert.equal(rank.ordinal, expected, `rank boundary ${slot}`);
    assert.equal(rank.scannedBits, slot % 512);
  }
  for (const slot of [-1, raw.slots, 0.5]) assert.throws(() => legacyRank(raw, slot), /outside occupancy/);
  const demo = files.get('demo.fidx');
  assert.deepEqual(await readMapChunk(files.get('block5.fidx').map, 0, 0, 2048),
    await readMapChunk(demo.map, 0, 0, 2048));
  const chunk = await readMapChunk(demo.map, 0, 0, 2048);
  assert.deepEqual(chunk.pages.map(p => [p.offset, p.size, p.first, p.rows, p.dictionary]),
    [[4160n, 128, 0, 512, true], [4288n, 144, 512, 512, true], [4432n, 160, 1024, 512, false], [4592n, 176, 1536, 512, false]]);
  const solo = await traceGroup(demo.member, demo.member.groups[0], prepare(demo.member, encode.encode('solo')), demo.map, 0);
  assert.deepEqual(solo.rows, [7]);
  assert.deepEqual(solo.io.pages.map(p => p.read), [true, false, false, false]);
  assert.equal(solo.io.dictionary.read, true);
  assert.equal(solo.io.readBytes, 192);
  assert.equal(solo.io.skippedBytes, 480);
  const miss = await traceGroup(demo.member, demo.member.groups[0], prepare(demo.member, encode.encode('absent')), demo.map, 0);
  assert.equal(miss.io.readBytes, 0);
  if (!process.env.FIDX_REGENERATE_DEMO) assert.deepEqual(new Uint8Array(await demoFile().arrayBuffer()), new Uint8Array(await readFile(join(work, 'demo.fidx'))));
  assert.deepEqual([...inputBytes(' 73 6F 6c 6f ', 'hex')], [...encode.encode('solo')]);
  assert.deepEqual([...inputBytes('é🙂', 'utf8')], [...encode.encode('é🙂')]);
  assert.deepEqual([...inputBytes('', 'hex')], []);
  for (const invalid of ['0', '0x73', 'gg', '73-6f']) assert.throws(() => inputBytes(invalid, 'hex'), /hexadecimal/);
  assert.throws(() => inputBytes('key', 'unknown'), /encoding/);
  const cancel = new AbortController();
  cancel.abort();
  await assert.rejects(() => traceGroup(demo.member, demo.member.groups[0], prepare(demo.member, encode.encode('solo')), demo.map, 0, cancel.signal),
    error => error.name === 'AbortError');
  const data = await readFile(join(work, 'demo.fidx'));
  data[demo.map.start + 20] ^= 1;
  const changed = await openFile(new BlobSource(new Blob([data])));
  assert.equal((await verifyTrailer(changed)).valid, false);
  await assert.rejects(() => openFile(new BlobSource(new Blob([data.subarray(0, -1)]))), /PAGE_MAP|shared block/);
  const v4 = files.get('v4.fidx').member;
  const record = await readTier(v4, v4.groups[0], 'filter', 0);
  const corrupt = await readFile(join(work, 'v4.fidx'));
  corrupt[record.start] ^= 1;
  const damaged = await openMember(await openFile(new BlobSource(new Blob([corrupt]))), 0);
  await assert.rejects(() => readTier(damaged, damaged.groups[0], 'filter', 0), /CRC32C/);
  for (const invalid of ['h(r)\n', 'h(sub(r,-0,1))', 'h(sub(r,-2147483648,1))', 'h(sub(r,0,4294967296))']) {
    assert.throws(() => parsePipeline(invalid), /Invalid/);
  }
  assert.deepEqual([...sliceKey(Uint8Array.of(0, 128, 255), parsePipeline('h(sub(r, - 20, 2))')).bytes], [0, 128]);
  if (process.env.FIDX_EXPLORER_DEMO_OUT) {
    const {copyFile} = await import('node:fs/promises');
    await copyFile(join(work, 'demo.fidx'), process.env.FIDX_EXPLORER_DEMO_OUT);
  }
  const extra = process.argv.slice(3);
  for (let i = 0; i < extra.length; ++i) {
    if (extra[i] === '--corpus') {
      assert(i + 2 < extra.length, 'usage: test_parser.mjs FIXTURE [--corpus SIDECAR WORKLOAD]…');
      const sidecar = extra[++i], workload = extra[++i];
      await checkCorpus(executable, sidecar, workload);
      continue;
    }
    const path = extra[i];
    const fd = await open(path, 'r');
    try {
      const {size} = await fd.stat();
      let bytesRead = 0;
      const source = {size, async read(start, length) {
        const bytes = new Uint8Array(length);
        assert.equal((await fd.read(bytes, 0, length, start)).bytesRead, length);
        bytesRead += length;
        return bytes;
      }};
      const before = performance.now();
      const file = await openFile(source);
      const member = await openMember(file, 0);
      const map = await readMap(file);
      assert(bytesRead < 1024 * 1024, 'Corpus open read more than 1 MiB');
      if (map?.names) {
        const column = map.names.indexOf(member.name);
        const result = await traceGroup(member, member.groups[0], prepare(member, encode.encode('explorer/known-absent')), map, column);
        assert.equal(result.io.readBytes, 0);
      }
      console.log(`Corpus extent ${size} B; ${bytesRead} B read including first trace, ${(performance.now() - before).toFixed(2)} ms`);
    } finally {
      await fd.close();
    }
  }
  console.log(`C parity: ${files.size} files, ${lookups} lookups, ${hashes} vectors × 3 hashes + 2 CRCs`);
} finally {
  await rm(work, {recursive: true, force: true});
}

async function checkCorpus(executable, sidecar, workload) {
  const fd = await open(sidecar, 'r');
  try {
    const {size} = await fd.stat();
    const source = {size, async read(start, length) {
      assert(start >= 0 && length >= 0 && start + length <= size);
      const bytes = new Uint8Array(length);
      assert.equal((await fd.read(bytes, 0, length, start)).bytesRead, length);
      return bytes;
    }};
    const file = await openFile(source), map = await readMap(file);
    const binary = await readFile(workload), d = new DataView(binary.buffer, binary.byteOffset, binary.byteLength);
    assert.equal(binary.subarray(0, 4).toString(), 'FBW1');
    const groups = d.getUint32(36, true), queries = d.getUint32(40, true);
    let at = 44 + groups * 4;
    const terms = [], names = ['domain', 'url_uri', 'url_path', 'client_real_ip'];
    for (let q = 0; q < queries; ++q) {
      const count = d.getUint32(at + 4, true);
      at += 8;
      terms[q] = [];
      for (let t = 0; t < count; ++t) {
        const column = d.getUint32(at, true), predicate = d.getUint32(at + 4, true), length = d.getUint32(at + 8, true);
        at += 12;
        const index = file.columns.findIndex(entry => entry.name === names[column]);
        const member = await openMember(file, index);
        terms[q].push({member, key: prepare(member, binary.subarray(at, at + length), predicate === 1 ? 'EQ' : 'PREFIX'),
          mapColumn: map?.names?.indexOf(member.name)});
        at += length;
      }
    }
    assert.equal(at, binary.length);
    const oracle = execFileSync(resolve(executable), ['--corpus', sidecar, workload], {encoding: 'utf8', maxBuffer: 128 * 1024 * 1024});
    let lookups = 0, plans = 0;
    for (const line of oracle.trimEnd().split('\n')) {
      const [, query, term, group, status, count, rows] = line.split('\t');
      const {member, key, mapColumn} = terms[Number(query)][Number(term)];
      const result = await traceGroup(member, member.groups[Number(group)], key, map, mapColumn >= 0 ? mapColumn : null);
      assert.equal(result.status, status === '0' ? 'ok' : 'unavailable');
      const expected = rows ? rows.split(',').map(Number) : [];
      assert.deepEqual(result.rows, expected);
      if (result.status === 'ok') assert.equal(result.rows.length, Number(count));
      if (result.io) {
        // Independent range selection uses every native row, including dictionaries.
        const selected = result.io.pages.filter(page => status !== '0' ||
          expected.some(row => row >= page.first && row < page.first + page.rows));
        let readBytes = selected.reduce((sum, page) => sum + page.size, 0);
        if (result.io.dictionary && (status !== '0' || selected.some(page => page.dictionary))) readBytes += result.io.dictionary.size;
        assert.equal(result.io.readBytes, readBytes);
        assert.equal(result.io.readPages, selected.length);
        ++plans;
      }
      ++lookups;
    }
    console.log(`Real corpus parity: ${groups} groups, ${queries} queries, ${lookups} term/group lookups and ${plans} page plans`);
  } finally {
    await fd.close();
  }
}
