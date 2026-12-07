import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtemp, open, readFile, rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {crc32, crc32c, hashBytes, parsePipeline, sliceKey} from './js/hash.js';
import {BlobSource, openFile, openMember, readLegacy, readMap, readMapChunk, readTier, verifyTrailer} from './js/parser.js';
import {prepare, traceGroup} from './js/tracer.js';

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
      if (name === 'demo.fidx') assert.equal(file.version, 4);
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
    if (detail?.inline !== undefined) coverage.add('inline');
    if (detail?.frameCount > 1) coverage.add('multi-frame');
    if (detail?.frames?.some(f => f.codec === 'BP128')) coverage.add('BP128');
    if (detail?.frames?.some(f => f.codec === 'StreamVByte')) coverage.add('StreamVByte');
    if (detail?.bloom?.present.includes(false)) coverage.add('Bloom reject');
    if (result.status === 'ok' && pred === '2') coverage.add('prefix');
    if (group === '1' && result.status === 'unavailable') coverage.add('short group');
    ++lookups;
  }
  assert.deepEqual([...coverage].sort(), ['BP128', 'Bloom reject', 'StreamVByte', 'inline', 'multi-frame', 'prefix', 'short group']);
  assert.equal(files.size, 11);
  const v2 = files.get('v2.fidx').member;
  assert((await readLegacy(v2, v2.groups[0])).containers.some(c => c.type === 'Array'));
  assert((await readLegacy(v2, v2.groups[3])).containers.some(c => c.type === 'Bitmap'));
  const demo = files.get('demo.fidx');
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
  const data = await readFile(join(work, 'demo.fidx'));
  data[demo.map.start + 20] ^= 1;
  const changed = await openFile(new BlobSource(new Blob([data])));
  assert.equal((await verifyTrailer(changed)).valid, false);
  await assert.rejects(() => openFile(new BlobSource(new Blob([data.subarray(0, -1)]))), /PAGE_MAP/);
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
  for (const path of process.argv.slice(3)) {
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
