import {check} from './decode.js';
import {hashNames} from './hash.js';
import {hex, openMember} from './parser.js';
import {prepare, traceGroup} from './tracer.js';
import {copyText, el, json, offset} from './hexview.js';

const count = n => n.toLocaleString('en-US');
const bytes = n => n >= 1e6 ? `${(n / 1e6).toFixed(2)} MB` : `${count(n)} B`;
const percent = n => `${(100 * n).toFixed(2)}%`;
const hashHex = h => `0x${h.toString(16).padStart(16, '0')}`;
const utf8 = new TextEncoder();

export function inputBytes(key, encoding) {
  if (encoding === 'utf8') return utf8.encode(key);
  check(encoding === 'hex', 'Unknown key encoding');
  const encoded = key.replace(/[ \t\r\n]/g, '');
  check(/^(?:[0-9a-fA-F]{2})*$/.test(encoded), 'Use pairs of hexadecimal digits, for example 73 6f 6c 6f.');
  return Uint8Array.from(encoded.match(/../g) ?? [], pair => parseInt(pair, 16));
}

function select(id, label, entries) {
  const control = el('select');
  control.id = id;
  for (const [value, text] of entries) {
    const option = el('option', text);
    option.value = value;
    control.append(option);
  }
  const wrapper = el('label', label);
  wrapper.append(control);
  return {wrapper, control};
}

function metric(label, value) {
  const node = el('div');
  node.append(el('dt', label), el('dd', value));
  return node;
}

export function createTracePanel(container, {bloomGrid, onInspect}) {
  let state, run = 0, controller;
  const heading = el('div', undefined, 'section-head');
  const title = el('div');
  title.append(el('p', '03 / LOOKUP PATH', 'eyebrow'), el('h2', 'Trace a Lookup'));
  title.lastChild.id = 'trace-title';
  heading.append(title);
  const form = el('form', undefined, 'trace-form');
  form.noValidate = true;
  const controls = el('div', undefined, 'selectors');
  const column = select('trace-column', 'Column', []);
  const predicate = select('trace-predicate', 'Predicate', [['EQ', 'EQ'], ['PREFIX', 'PREFIX']]);
  const encoding = select('trace-encoding', 'Key encoding', [['utf8', 'UTF-8'], ['hex', 'Hex bytes']]);
  const scope = select('trace-scope', 'Row groups', [['one', 'One group'], ['all', 'All groups']]);
  const group = el('input');
  group.id = 'trace-group';
  group.type = 'number';
  group.value = 0;
  group.min = 0;
  group.step = 1;
  const groupLabel = el('label', 'Group ordinal');
  groupLabel.append(group);
  const slot = select('trace-map-column', 'PAGE_MAP slot for this column', []);
  const keyLabel = el('label', 'Key bytes', 'trace-key');
  const key = el('input');
  key.id = 'trace-key';
  key.type = 'text';
  key.autocomplete = 'off';
  key.spellcheck = false;
  keyLabel.append(key);
  const submit = el('button', 'Trace lookup', 'primary');
  submit.type = 'submit';
  submit.id = 'trace-run';
  const cancel = el('button', 'Cancel');
  cancel.type = 'button';
  cancel.id = 'trace-cancel';
  cancel.hidden = true;
  const examples = el('div', undefined, 'trace-examples');
  examples.append(el('span', 'Try the demo:'));
  for (const [label, value] of [['Inline hit', 'solo'], ['Posting frames', 'common'], ['Miss', 'absent']]) {
    const button = el('button', label);
    button.type = 'button';
    button.onclick = () => {
      key.value = value;
      encoding.control.value = 'utf8';
      predicate.control.value = 'EQ';
      group.value = 0;
      scope.control.value = 'one';
      form.requestSubmit();
    };
    examples.append(button);
  }
  const progress = el('p', 'Choose a key to follow its lookup.', 'subtle');
  progress.id = 'trace-progress';
  progress.setAttribute('role', 'status');
  const output = el('div');
  output.id = 'trace-result';
  const copy = el('button', 'Copy trace JSON');
  copy.type = 'button';
  copy.hidden = true;
  copy.id = 'trace-copy';
  let exported;
  copy.onclick = async () => {
    try {
      await copyText(json(exported));
      copy.textContent = 'Copied';
    } catch (error) { copy.textContent = error.message; }
  };
  controls.append(column.wrapper, predicate.wrapper, encoding.wrapper, scope.wrapper, groupLabel, slot.wrapper);
  const keyRow = el('div', undefined, 'trace-key-row');
  keyRow.append(keyLabel, submit, cancel);
  form.append(controls, keyRow, examples);
  container.replaceChildren(heading, form,
    el('p', 'Candidate rows must be checked against Parquet. READ and SKIPPED show the page plan; this tool does not open Parquet.', 'subtle'),
    el('p', 'Row IDs restart at 0 in each group. Posting deltas accumulate only within that group; the first matching row can be greater than 0.', 'subtle'),
    progress, output, copy);
  container.setAttribute('aria-labelledby', 'trace-title');

  function stop() {
    ++run;
    controller?.abort();
    controller = null;
    submit.disabled = false;
    cancel.hidden = true;
  }
  cancel.onclick = () => {
    stop();
    progress.textContent = 'Trace cancelled.';
  };
  const reset = () => {
    stop();
    output.replaceChildren();
    delete output.dataset.candidates;
    delete output.dataset.readBytes;
    delete output.dataset.totalBytes;
    copy.hidden = true;
    progress.textContent = 'Choose a key to follow its lookup.';
  };
  async function columnChanged() {
    reset();
    if (!state) return;
    const current = state, version = run, index = Number(column.control.value);
    try {
      const member = await openMember(current.file, index);
      if (current !== state || version !== run) return;
      group.max = Math.max(0, member.groups.length - 1);
      group.value = Math.min(Number(group.value) || 0, Number(group.max));
      const named = current.map?.names?.indexOf(member.name);
      slot.control.value = named >= 0 ? named : '';
      slot.wrapper.hidden = !current.map;
      slot.control.disabled = named >= 0;
    } catch (error) { if (current === state) progress.textContent = error.message; }
  }
  column.control.onchange = columnChanged;
  scope.control.onchange = () => {
    groupLabel.hidden = scope.control.value === 'all';
    reset();
  };
  for (const control of [key, group, predicate.control, encoding.control, slot.control]) {
    control.addEventListener('input', reset);
  }

  function step(label, content) {
    const node = el('section', undefined, 'trace-step');
    node.append(el('h3', label));
    if (typeof content === 'string') node.append(el('p', content, 'code'));
    else node.append(content);
    return node;
  }
  function inspectButton(label, selected, kind, record, groupIndex) {
    const button = el('button', label, 'trace-inspect');
    button.type = 'button';
    button.onclick = () => onInspect(selected, kind, record, groupIndex);
    return button;
  }

  function detail(result, selected) {
    const card = el('details', undefined, 'trace-group-result');
    card.open = true;
    card.append(el('summary', `Group ${result.group} · ${result.status === 'ok'
      ? `${count(result.rows.length)} candidate rows` : 'read normally'}`));
    if (result.reason) card.append(el('p', result.reason, 'subtle'));
    const flow = el('div', undefined, 'trace-flow');
    const d = result.detail;
    if (d?.bloom) {
      const bloom = el('div');
      bloom.append(el('p', `Block ${d.bloom.index} · probed bits ${d.bloom.bits.join(', ')}`, 'code'),
        bloomGrid(d.bloom), inspectButton('Inspect Bloom bytes ↗', selected, 'filter', d.bloom.index, result.group));
      flow.append(step('03 · Bloom lanes', bloom));
    } else flow.append(step('03 · Bloom lanes', d?.kind === 'legacy' ? 'Legacy groups use occupancy instead of a Bloom filter.' : 'No Bloom probe is needed.'));
    if (d?.buckets?.length) {
      const buckets = el('div');
      buckets.append(el('p', `Home ${d.home} · fingerprint 0x${d.fingerprint.toString(16).padStart(4, '0')} · ${d.bucketCount} buckets probed`, 'code'));
      buckets.append(el('p', 'Posting references come directly from matching slots. No Bloom rank or popcount is needed.', 'subtle'));
      const table = el('div', undefined, 'trace-buckets');
      for (const bucket of d.buckets) {
        const row = el('div', undefined, 'trace-bucket');
        row.append(inspectButton(`Bucket ${bucket.index}`, selected, 'directory', bucket.index, result.group));
        const cells = el('div', undefined, 'trace-slots');
        bucket.slots.forEach((slot, i) => {
          const match = bucket.matches.includes(i), label = !slot.ref ? 'EMPTY' : inlineRef(slot.ref) ? 'INLINE K=1' : 'POSTING';
          const cell = el('span', `${i}: ${slot.fingerprint.toString(16).padStart(4, '0')}`, `badge${match ? ' match' : ''}`);
          cell.title = `${label}${slot.ref ? ` · ${inlineRef(slot.ref) ? `row ${slot.ref & 0x7fffffff}` : offset(slot.ref)}` : ''}`;
          cells.append(cell);
        });
        row.append(cells);
        table.append(row);
      }
      buckets.append(table);
      if (d.bucketCount > d.buckets.length) buckets.append(el('p', `Showing the first ${d.buckets.length} buckets of ${d.bucketCount}.`, 'subtle'));
      flow.append(step('04 · Fingerprint buckets', buckets));
    } else if (d?.kind === 'legacy') {
      const occupancy = el('div');
      occupancy.append(el('p', `Slot ${d.slot} · ${d.occupied ? `occupied, rank ${d.ordinal}` : 'clear bit'}${d.count ? ` · K=${d.count}` : ''}`, 'code'));
      if (d.rank) {
        const rank = d.rank;
        occupancy.append(el('p', `Checkpoint before slot ${rank.firstSlot}: ${rank.prefix} (${rank.storage}) + local popcount ${rank.local} over ${rank.scannedBits} bits = ordinal ${rank.ordinal}.`, 'code'));
        if (rank.checkpoint) occupancy.append(el('p', `Rank u32 at ${offset(rank.checkpoint.start)} · 4 bytes`, 'code'));
      }
      occupancy.append(inspectButton('Inspect occupancy and ranks ↗', selected, 'legacy', 0, result.group));
      flow.append(step('04 · Legacy occupancy', occupancy));
    } else flow.append(step('04 · Fingerprint buckets', 'Skipped.'));
    const posting = el('div');
    posting.append(el('p', `Group ${result.group} row space: ${result.rowSpace.count
      ? `${result.rowSpace.origin}–${result.rowSpace.count - 1}` : 'empty'}`, 'subtle'));
    if (d?.inline !== undefined) {
      posting.append(el('span', 'INLINE K=1', 'badge inline'), el('p', `RG row ${d.inline} is in the reference itself. No posting page is read.`, 'code'));
    } else if (d?.frameCount) {
      posting.append(el('p', `${d.frameCount} frames decoded`, 'code'));
      for (const frame of d.frames) {
        const row = el('div', undefined, 'trace-frame');
        row.append(el('span', `${frame.codec} · ${frame.rows.length} rows · base ${frame.base} → last ${frame.last} · remaining ${frame.remaining} · next ${offset(frame.next)}`, 'code'),
          el('p', `Encoded deltas: ${frame.deltas.slice(0, 16).join(', ')}${frame.deltas.length > 16 ? ' …' : ''} · base ${frame.base} + first delta ${frame.deltas[0]} = RG row ${frame.rows[0]}`, 'rows'),
          inspectButton(`Page ${frame.page} ↗`, selected, 'postings', frame.page, result.group));
        posting.append(row);
      }
      if (d.frameCount > d.frames.length) posting.append(el('p', `Showing the first ${d.frames.length} frame headers. All frames contributed to the candidate count.`, 'subtle'));
    }
    if (d?.deltas) posting.append(el('p', `Encoded LEB128 deltas (base ${d.base}): ${d.deltas.slice(0, 128).join(', ')}${d.deltas.length > 128 ? ' …' : ''}`, 'rows'));
    if (result.status === 'ok') {
      const preview = result.rows.slice(0, 128);
      posting.append(el('p', preview.length ? `Reconstructed RG rows: ${preview.join(', ')}${preview.length < result.rows.length ? ` … (${count(result.rows.length)} total)` : ''}` : 'No candidate rows.', 'rows'));
    } else posting.append(el('p', 'The index cannot narrow this group.', 'code'));
    flow.append(step('05 · Posting rows', posting));
    const pagePlan = el('div');
    if (result.io) {
      const io = result.io;
      const tally = el('p', `${io.readPages} / ${io.pages.length} data pages READ · ${bytes(io.readBytes)} read / ${bytes(io.totalBytes)} total · ${io.saved === null ? 'no pages' : `${percent(io.saved)} skipped`}`, 'code');
      pagePlan.append(tally);
      const ranges = el('div', undefined, 'trace-pages');
      const add = (label, page) => {
        const row = el('div', undefined, 'trace-page');
        row.append(el('span', page.read ? 'READ' : 'SKIPPED', `badge${page.read ? ' read' : ''}`),
          el('span', `${label} · ${offset(page.offset)} · ${bytes(page.size)}`, 'code'));
        ranges.append(row);
      };
      if (io.dictionary) add('Dictionary', io.dictionary);
      for (const page of io.pages.slice(0, 64)) add(`Page ${page.index}, rows ${page.first}–${page.first + page.rows - 1}`, page);
      if (io.pages.length > 64) ranges.append(el('p', `Showing 64 of ${io.pages.length} pages; byte totals include all pages.`, 'subtle'));
      pagePlan.append(ranges);
      pagePlan.append(inspectButton('Inspect PAGE_MAP ↗', selected, 'map', 0, result.group));
    } else pagePlan.append(el('p', state.map ? 'Select the PAGE_MAP slot matching this column to calculate page skips.' : 'This file has no supported PAGE_MAP. Candidate rows are available; Parquet byte ranges are not.', 'subtle'));
    flow.append(step('06 · Parquet page plan', pagePlan));
    card.append(flow);
    return card;
  }

  form.addEventListener('submit', async event => {
    event.preventDefault();
    stop();
    const version = run, current = state;
    if (!current) return;
    controller = new AbortController();
    const signal = controller.signal;
    submit.disabled = true;
    cancel.hidden = false;
    output.replaceChildren();
    copy.hidden = true;
    progress.textContent = 'Preparing lookup…';
    try {
      const keyBytes = inputBytes(key.value, encoding.control.value);
      const selected = Number(column.control.value), member = await openMember(current.file, selected);
      if (current !== state || version !== run) return;
      const prepared = prepare(member, keyBytes, predicate.control.value);
      const all = scope.control.value === 'all', ordinal = group.valueAsNumber;
      check(all || (Number.isInteger(ordinal) && ordinal >= 0 && ordinal < member.groups.length), 'Group ordinal is outside this column.');
      const start = all ? 0 : ordinal, end = all ? member.groups.length : ordinal + 1;
      const mapColumn = slot.control.value === '' ? null : Number(slot.control.value);
      const input = el('div', undefined, 'trace-input-steps');
      input.append(step('01 · Pipeline slice', `${member.pipeText} · ${keyBytes.length} input bytes → ${prepared.slice.bytes.length} bytes at offset ${prepared.slice.start}\n${hex(prepared.slice.bytes) || '(empty bytes)'}`),
        step('02 · 64-bit hash', prepared.supported ? `${hashNames[member.hash]} · seed ${hashHex(member.seed)}\n${hashHex(prepared.hash)}` : 'This predicate does not cover the indexed slice.'));
      const aggregate = el('dl', undefined, 'stats trace-stats');
      const groups = el('div');
      output.append(input, aggregate, groups);
      let candidates = 0, unavailable = 0, readBytes = 0, totalBytes = 0, shown = 0, pageGroups = 0;
      const details = [];
      for (let g = start; g < end; ++g) {
        const result = await traceGroup(member, member.groups[g], prepared, current.map, mapColumn, signal);
        if (current !== state || version !== run) return;
        candidates += result.rows.length;
        unavailable += result.status !== 'ok';
        if (result.io) {
          readBytes += result.io.readBytes;
          totalBytes += result.io.totalBytes;
          ++pageGroups;
        }
        if (shown < 16) {
          groups.append(detail(result, selected));
          details.push({...result, candidateCount: result.rows.length, rows: result.rows.slice(0, 128),
            io: result.io && {...result.io, pages: result.io.pages.slice(0, 64), pageCount: result.io.pages.length}});
          ++shown;
        }
        progress.textContent = `Traced ${count(g - start + 1)} / ${count(end - start)} groups…`;
        // Give input and cancellation events a chance to run between groups.
        if (all) await new Promise(resolve => setTimeout(resolve, 0));
      }
      aggregate.append(metric('Candidate rows', count(candidates)), metric('Groups read normally', count(unavailable)),
        metric('Parquet bytes planned', pageGroups ? bytes(readBytes) : 'No page map'),
        metric('Parquet bytes skipped', pageGroups && totalBytes ? percent(1 - readBytes / totalBytes) : '—'));
      if (end - start > shown) groups.append(el('p', `Showing the first ${shown} groups. Select One group to inspect any other group; totals cover every group.`, 'subtle'));
      exported = {column: member.name, predicate: prepared.predicate, keyEncoding: encoding.control.value,
        keyHex: hex(keyBytes), sliceHex: hex(prepared.slice.bytes), hash: prepared.hash,
        groups: end - start, candidates, unavailable, readBytes: pageGroups ? readBytes : null,
        totalBytes: pageGroups ? totalBytes : null, details};
      copy.hidden = false;
      copy.textContent = 'Copy trace JSON';
      output.dataset.candidates = candidates;
      output.dataset.readBytes = pageGroups ? readBytes : '';
      output.dataset.totalBytes = pageGroups ? totalBytes : '';
      progress.textContent = `Finished ${count(end - start)} groups · ${count(current.file.source.bytesRead)} sidecar bytes read since file open.`;
    } catch (error) {
      if (current === state && version === run) progress.textContent = error.name === 'AbortError' ? 'Trace cancelled.' : error.message;
    } finally {
      if (version === run) {
        controller = null;
        submit.disabled = false;
        cancel.hidden = true;
      }
    }
  });

  return {
    clear() { state = null; reset(); container.hidden = true; },
    setFile(value) {
      state = value;
      reset();
      container.hidden = false;
      column.control.replaceChildren();
      value.file.columns.forEach((entry, i) => {
        const option = el('option', entry.name);
        option.value = i;
        column.control.append(option);
      });
      slot.control.replaceChildren();
      const unknown = el('option', 'No mapping');
      unknown.value = '';
      slot.control.append(unknown);
      for (let i = 0; i < (value.map?.columns ?? 0); ++i) {
        const option = el('option', `${i} · ${value.map.names?.[i] ?? 'unnamed slot'}`);
        option.value = i;
        slot.control.append(option);
      }
      examples.hidden = !value.demo;
      key.value = value.demo ? 'solo' : '';
      group.value = 0;
      encoding.control.value = 'utf8';
      predicate.control.value = 'EQ';
      scope.control.value = 'one';
      groupLabel.hidden = false;
      columnChanged();
    },
  };
}

const inlineRef = ref => ref >= 0x80000000;
