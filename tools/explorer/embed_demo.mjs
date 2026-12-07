// Optional fixture regeneration; never part of the static site's startup.
import {readFile, writeFile} from 'node:fs/promises';

if (process.argv.length < 3 || process.argv.length > 4) throw new Error('usage: node embed_demo.mjs demo.fidx [demo.js]');
const base64 = (await readFile(process.argv[2])).toString('base64');
const lines = base64.match(/.{1,96}/g);
const output = `// Generated from fixture.c using embed_demo.mjs. Contains synthetic keys only.
const base64 = [
${lines.map(line => `  '${line}',`).join('\n')}
].join('');

export function demoFile() {
  return new File([Uint8Array.from(atob(base64), ch => ch.charCodeAt(0))], 'demo.fidx');
}`;
if (process.argv[3]) await writeFile(process.argv[3], output + '\n');
else console.log(output);
