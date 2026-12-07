import {BlobSource, field, frameAt, openFile, openMember, readLegacy, readMap, readMapChunk, readPostingPage, readTier, verifyTrailer} from './parser.js';
import {popcounts, range} from './decode.js';
import {inline} from './tracer.js';
import {HexView, copyText, el, json, offset} from './hexview.js';
import {createTracePanel} from './trace-panel.js';

const $ = id => document.getElementById(id);
const hexView = new HexView($('hex'));
const sectionNames = {
  envelope: 'Block catalog', header: 'Column metadata', group: 'Group descriptor',
  filter: 'Tier 0 · Bloom', directory: 'Tier 1 · Buckets', postings: 'Tier 2 · Posting pages',
  legacy: 'Legacy occupancy & postings', map: 'PAGE_MAP',
};
const number = n => n.toLocaleString('en-US');
const byteLabel = n => n >= 1e6 ? `${(n / 1e6).toFixed(2)} MB` : n >= 1e3 ? `${(n / 1e3).toFixed(2)} KB` : `${n} B`;
const percent = n => `${(100 * n).toFixed(n < .01 ? 3 : 1)}%`;
let current, epoch = 0, inspection = 0, displayed, selectedToken;
const tracePanel = createTracePanel($('trace-panel'), {
  bloomGrid,
  async onInspect(column, section, record, group) {
    const state = current;
    $('column').value = column;
    $('group').value = group;
    await selectColumn(column, section);
    if (state !== current) return;
    await choose(section, record);
    $('inspector-title').scrollIntoView({block: 'start'});
  },
});

function status(message, error = false) {
  $('status').textContent = message;
  $('status').classList.toggle('error', error);
}

function option(value, label) {
  const node = el('option', label);
  node.value = value;
  return node;
}

function sections(select, values) {
  select.replaceChildren(...values.map(([key, name]) => option(key, name)));
}

const mapSlot = (map, member) => map?.names?.indexOf(member.name) ?? -1;
const extent = fields => {
  const start = Math.min(...fields.map(f => f.start));
  return range(start, Math.max(...fields.map(f => f.start + f.size)) - start);
};

function syncToken(node, location) {
  node.addEventListener('mouseenter', () => hexView.highlight(location));
  node.addEventListener('mouseleave', () => hexView.highlight(null));
  node.addEventListener('focus', () => hexView.highlight(location));
  node.addEventListener('blur', () => hexView.highlight(null));
  node.addEventListener('click', () => {
    if (selectedToken) selectedToken.dataset.active = 'false';
    node.dataset.active = 'true';
    selectedToken = node;
    hexView.highlight(location, true);
  });
}

function fieldRows(fields) {
  const table = el('div');
  for (const f of fields) {
    const row = el('button', undefined, 'field');
    row.type = 'button';
    row.append(el('span', f.label), el('samp', String(f.value)), el('span', offset(f.start), 'offset'));
    syncToken(row, f);
    table.append(row);
  }
  return table;
}

export function bloomGrid(record) {
  const body = el('div', undefined, 'visual');
  const lanes = record.lanes.map(v => popcounts[v & 255] + popcounts[(v >>> 8) & 255] + popcounts[(v >>> 16) & 255] + popcounts[v >>> 24]);
  const fill = lanes.reduce((a, b) => a + b, 0);
  const fpr = lanes.reduce((product, n) => product * (n / 32), 1);
  body.append(el('p', `${fill}/256 bits set (${percent(fill / 256)}) · estimated FPR ${percent(fpr)}`, 'subtle'));
  body.append(el('p', 'Bloom lanes only test membership. Bucket slots store posting references directly, so lookup needs no Bloom rank or popcount.', 'subtle'));
  const grid = el('div', undefined, 'bit-grid');
  for (let lane = 0; lane < 8; ++lane) {
    const line = el('div', undefined, 'bit-row');
    line.append(el('span', `L${lane}`));
    for (let bit = 0; bit < 32; ++bit) {
      const on = (record.lanes[lane] >>> bit) & 1;
      const cell = el('span', on ? '1' : '·', `bit${on ? ' on' : ''}${record.bits?.[lane] === bit ? ' probe' : ''}`);
      cell.title = `Lane ${lane}, bit ${bit}: ${on}`;
      line.append(cell);
    }
    grid.append(line);
  }
  body.append(grid);
  return body;
}

function bucketGrid(record) {
  const body = el('div', undefined, 'visual');
  body.append(el('p', 'Each of the 16 slots stores its fingerprint and direct posting reference. A zero reference marks unused hash-table capacity.', 'subtle'));
  const grid = el('div', undefined, 'bucket');
  record.slots.forEach((slot, i) => {
    const node = el('button', undefined, 'token');
    const kind = !slot.ref ? 'EMPTY' : inline(slot.ref) ? 'INLINE K=1' : 'POSTING';
    node.append(el('span', `${i} · ${slot.fingerprint.toString(16).padStart(4, '0')}`, 'code'),
      el('span', kind, `badge${inline(slot.ref) ? ' inline' : ''}`));
    syncToken(node, range(record.start + 32 + i * 4, 4));
    if (slot.ref && !inline(slot.ref)) {
      const link = el('button', `Page ${Math.floor(slot.ref / 4096)} ↗`, 'jump');
      link.addEventListener('click', () => choose('postings', Math.floor(slot.ref / 4096)));
      const wrapper = el('div');
      wrapper.append(node, link);
      grid.append(wrapper);
    } else grid.append(node);
  });
  body.append(grid);
  return body;
}

function frameFields(frame) {
  const {start, size} = frame;
  return [field('Rows remaining', frame.remaining, start, 4), field('Last RG row', frame.last, start + 4, 4),
    field('Preceding RG row (delta base)', frame.base, start + 8, 4), field('Next reference', offset(frame.next), start + 12, 4),
    field(frame.codec, `${frame.rows.length} rows${frame.width ? ` · ${frame.width} bits/delta` : ''}`, start + 16, size - 16)];
}

function postingVisual(frames, group) {
  const body = el('div');
  body.append(el('p', `Group ${group.ordinal} row IDs start at 0 and range through ${group.rows - 1}. Each posting list starts with base 0; later frames continue from the preceding matching row in this group.`, 'subtle'));
  for (const frame of frames) {
    const row = el('details', undefined, 'visual');
    row.open = frames.length <= 3;
    row.append(el('summary', `${frame.codec} · RG rows ${frame.rows[0]}–${frame.last} · ${offset(frame.start)}`),
      fieldRows(frameFields(frame)),
      el('p', `Encoded deltas: ${frame.deltas.join(', ')}`, 'rows'),
      el('p', `Base ${frame.base} + first delta ${frame.deltas[0]} = RG row ${frame.rows[0]}`, 'code'),
      el('p', `Reconstructed RG rows: ${frame.rows.join(', ')}`, 'rows'));
    body.append(row);
  }
  return body;
}

function mapVisual(chunk, page) {
  const body = el('div', undefined, 'visual');
  body.append(el('p', `Parquet leaf ${chunk.ordinal} · ${number(chunk.rows)} rows · ${number(chunk.pages.length)} data pages`));
  if (chunk.dictionary) body.append(el('p', `Dictionary · ${offset(chunk.dictionary.offset)} · ${byteLabel(chunk.dictionary.size)}`, 'code'));
  if (page) body.append(el('p', `Data page ${page.index} · rows ${page.first}–${page.first + page.rows - 1} · ${page.dictionary ? 'dictionary encoded' : 'other encoding'}`, 'subtle'));
  return body;
}

function legacyVisual(data) {
  const body = el('div', undefined, 'visual');
  body.append(el('p', `${data.tag ? 'Roaring' : 'Raw bitmap'} · ${number(data.occupied)} occupied / ${number(data.slots)} slots`));
  const entries = data.containers.slice(0, 32).map(c =>
    field(`${c.type} container ${c.high}`, `${c.cardinality} slots`, data.start + 16 + c.start, c.size));
  if (entries.length) body.append(fieldRows(entries));
  if (data.containers.length > entries.length) body.append(el('p', `Showing ${entries.length} of ${data.containers.length} containers`, 'subtle'));
  body.append(el('p', `Exclusive rank checkpoints every 512 slots · ${data.rankTable ? 'stored as u32 values' : 'rebuilt from Roaring once at open'}. Lookup adds a local popcount of at most 511 bits.`, 'subtle'));
  const ranks = Array.from(data.ranks.slice(0, 32), (value, i) => data.rankTable
    ? field(`Rank before slot ${i * 512}`, value, data.rankTable.start + i * 4, 4)
    : el('p', `Rank before slot ${i * 512}: ${value}`, 'code'));
  if (data.rankTable) body.append(fieldRows(ranks));
  else body.append(...ranks);
  if (data.ranks.length > ranks.length) body.append(el('p', `Showing ${ranks.length} of ${data.ranks.length} rank checkpoints`, 'subtle'));
  return body;
}

function render({title, fields = [], area, visual, extra}, source) {
  $('view-title').textContent = title;
  displayed = {title, fields, ...extra};
  selectedToken = null;
  const parts = [];
  if (visual) parts.push(visual);
  if (fields.length) parts.push(fieldRows(fields));
  if (!parts.length) parts.push(el('p', 'This group has no records of this kind.', 'empty'));
  $('decoded').replaceChildren(...parts);
  $('decoded').scrollTop = 0;
  return hexView.show(source, area ?? (fields.length ? extent(fields) : range(0, 0)), extra?.record?.start);
}

function setLimit(input, length) {
  input.max = Math.max(0, length - 1);
  input.value = Math.max(0, Math.min(Number(input.max), Math.floor(input.valueAsNumber || 0)));
  input.disabled = length === 0;
  return Number(input.value);
}

async function inspect() {
  const state = current, request = ++inspection;
  if (!state) return;
  const {file, map} = state;
  const column = Number($('column').value), name = $('section').value;
  try {
    const member = await openMember(file, column);
    if (state !== current || request !== inspection) return;
    const g = setLimit($('group'), member.groups.length), group = member.groups[g];
    const ordinal = $('ordinal');
    $('map-column-label').hidden = name !== 'map';
    $('ordinal-label').hidden = !['filter', 'directory', 'postings', 'map'].includes(name);
    $('ordinal-label').firstChild.nodeValue = name === 'map' ? 'Data page' : 'Record / page';
    let result = {title: sectionNames[name]};
    if (name === 'envelope') {
      result = {...result, fields: [...file.fields, ...file.columns[column].fields], area: file.header,
        visual: el('p', `One block catalog locates every indexed column and the optional Parquet page map. ${file.shared ?
          'FIDX v7 shares source identity and row counts across headerless column payloads. Older FIDB v5 files use the same layout.' :
          'Legacy FIDB blocks contain complete standalone FIDX column files.'} The catalog binds the file to one immutable source and its checksum.`)};
    } else if (name === 'header') {
      result = {...result, fields: member.fields, area: member.header};
    } else if (name === 'map') {
      const slot = Number($('map-column').value);
      const chunk = await readMapChunk(map, g, slot, mapSlot(map, member) === slot ? group?.rows : undefined);
      if (state !== current || request !== inspection) return;
      const page = chunk.pages[setLimit(ordinal, chunk.pages.length)];
      const fields = [...map.fields, ...chunk.fields];
      if (page) {
        const at = page.record.start;
        fields.push(field('Data offset', page.offset, at, 8), field('Compressed bytes', page.size, at + 8, 4),
          field('First row', page.first, at + 12, 4), field('Row count', page.rows, at + 16, 4),
          field('Dictionary encoding', page.dictionary, at + 20, 4));
      }
      result = {...result, fields, area: file.map, visual: mapVisual(chunk, page), extra: {chunk: {...chunk, pages: undefined}, page}};
    } else if (group && name === 'group') {
      const {start} = group.descriptor;
      const fields = [field(member.shared ? 'Parquet rows (shared)' : 'Parquet rows', group.rows, group.rowDescriptor?.start ?? start, 4)];
      const layout = member.shared ? start : start + 4;
      if (member.tiered) fields.push(field('Buckets', group.buckets, layout, 4),
        field('Posting pages', group.pages, layout + 4, 4), field('Bloom blocks', group.filters, layout + 8, 4));
      else fields.push(field('Group bytes (LEB128)', group.legacy.size, group.delta.start, group.delta.size));
      result = {...result, fields, area: member.shared ? file.header : member.header,
        visual: el('p', group.rows
          ? `Group ${g} row IDs start at 0. Its row count defines the local range 0–${group.rows - 1}; posting deltas never carry over from another group.`
          : `Group ${g} is empty and has no row IDs.`, 'subtle')};
    } else if (group && name === 'legacy') {
      const legacy = await readLegacy(member, group);
      if (legacy) result = {...result, fields: legacy.fields, area: group.legacy, visual: legacyVisual(legacy),
        extra: {ranks: Array.from(legacy.ranks), rankTable: legacy.rankTable}};
    } else if (group && (name === 'filter' || name === 'directory')) {
      const count = name === 'filter' ? group.filters : group.buckets;
      const i = setLimit(ordinal, count);
      if (count) {
        const record = await readTier(member, group, name, i);
        const {start} = record;
        const fields = record.lanes ? record.lanes.map((value, j) => field(`Lane ${j}`, offset(value), start + j * 4, 4))
          : record.slots.flatMap((slot, j) => [field(`Slot ${j} fingerprint`, `0x${slot.fingerprint.toString(16).padStart(4, '0')}`, start + j * 2, 2),
            field(`Slot ${j} reference`, inline(slot.ref) ? `Inline row ${slot.ref & 0x7fffffff}` : offset(slot.ref), start + 32 + j * 4, 4)]);
        const payload = record.lanes ? 32 : 96;
        const unitEnd = record.unit.start + record.unit.size;
        if (!record.dense) {
          fields.push(field(member.version >= 5 ? 'Reserved trailer' : 'Unit CRC32C', '4 bytes', unitEnd - 4, 4));
          const capacity = member.version === 3 ? 1 : name === 'filter' ? 127 : 42;
          const records = Math.min(capacity, count - Math.floor(i / capacity) * capacity);
          const padding = record.unit.size - 4 - records * payload;
          if (padding) fields.push(field('Zero padding', `${padding} bytes`, unitEnd - 4 - padding, padding));
        }
        result = {...result, title: `${sectionNames[name]} ${i}`, fields, area: record.unit,
          visual: record.lanes ? bloomGrid(record) : bucketGrid(record), extra: {record}};
      }
    } else if (group && name === 'postings') {
      const i = setLimit(ordinal, group.pages);
      if (group.pages) {
        const page = await readPostingPage(member, group, i), frames = [];
        let at = 4;
        while (at < page.used) {
          const frame = frameAt(page, group, at);
          frames.push(frame);
          at = frame.end;
        }
        const fields = [field('Page bytes used', page.used, page.start, 4),
          field('Zero padding', `${4092 - page.used} bytes`, page.start + page.used, 4092 - page.used),
          field(member.version >= 5 ? 'Reserved trailer' : 'Unit CRC32C', '4 bytes', page.start + 4092, 4)];
        result = {...result, title: `Tier 2 · Posting page ${i}`, fields, area: range(page.start, 4096),
          visual: postingVisual(frames, group), extra: {frames, rowSpace: {origin: 0, count: group.rows}}};
      }
    }
    if (state !== current || request !== inspection) return;
    await render(result, file.source);
  } catch (error) {
    if (state === current && request === inspection) render({title: 'Cannot inspect section', visual: el('p', error.message, 'empty')}, file.source);
  }
}

function choose(name, record = 0) {
  if (!Array.from($('section').options).some(o => o.value === name)) return;
  $('section').value = name;
  $('ordinal').value = record;
  return inspect();
}

async function selectColumn(index, preferred) {
  const state = current;
  if (!state) return;
  const request = ++inspection;
  const {file, map} = state;
  try {
    const member = await openMember(file, index);
    if (state !== current || request !== inspection) return;
    const list = [...(file.block ? ['envelope'] : []), 'header', 'group',
      ...(member.tiered ? ['filter', 'directory', 'postings'] : ['legacy']), ...(map ? ['map'] : [])];
    sections($('section'), list.map(key => [key, sectionNames[key]]));
    const slot = mapSlot(map, member);
    if (slot >= 0) $('map-column').value = slot;
    return choose(list.includes(preferred) ? preferred : 'header');
  } catch (error) {
    if (state === current && request === inspection) render({title: 'Cannot open column', visual: el('p', error.message, 'empty')}, file.source);
  }
}

function summary(state) {
  const {file, map} = state;
  const meta = [
    ['Container', `${file.magic} v${file.version}`], ['File bytes', `${number(file.source.size)} B`],
    ['Columns', number(file.columns.length)], ['Whole-file checksum', file.sealed ? 'CRC32C available' : 'No trailer'],
  ];
  $('summary').replaceChildren(...meta.map(([label, value]) => {
    const div = el('div');
    div.append(el('dt', label), el('dd', value));
    return div;
  }));
  renderSpace(state, file.columns.map(entry => entry.member));
}

async function detailSpace(state) {
  const {file} = state;
  const members = [];
  // A small batch avoids a separate browser IO round trip for every column.
  for (let start = 0; start < file.columns.length; start += 8) {
    members.push(...await Promise.all(file.columns.slice(start, start + 8)
      .map((_, i) => openMember(file, start + i).catch(() => null))));
    if (state !== current) return;
  }
  renderSpace(state, members);
}

function renderSpace(state, members) {
  const {file, map} = state, sections = [];
  if (file.header) sections.push({label: 'Envelope', bytes: file.header.size, color: 'header', key: 'envelope', index: 0});
  for (const [index, entry] of file.columns.entries()) {
    const member = members[index];
    if (entry.padding?.size) sections.push({label: 'Alignment', bytes: entry.padding.size, color: 'header', key: 'envelope', index});
    if (!member) {
      sections.push({label: entry.name, bytes: entry.size, color: 'legacy', key: 'header', index});
      continue;
    }
    for (const [color, key, type] of [['header', 'header', 'Header'], ['directory', 'directory', 'Tier 1'],
      ['postings', 'postings', 'Tier 2'], ['filter', 'filter', 'Tier 0'], ['legacy', 'legacy', 'Legacy groups']]) {
      if (member.totals[color]) sections.push({label: `${entry.name} · ${type}`, bytes: member.totals[color], color, key, index});
    }
  }
  if (file.map) sections.push({label: map ? 'PAGE_MAP' : 'PAGE_MAP · opaque', bytes: file.map.size, color: 'map', key: map ? 'map' : 'envelope', index: 0});
  if (file.sealed) sections.push({label: 'CRC32C trailer', bytes: 4, color: 'header', key: null, index: 0});
  function select(segment) {
    if (segment.key) {
      $('column').value = segment.index;
      selectColumn(segment.index, segment.key);
    } else {
      ++inspection;
      render({title: 'CRC32C trailer', fields: [field('Stored CRC32C', '4 bytes', file.source.size - 4, 4)]}, file.source);
    }
  }
  $('space').replaceChildren(...sections.map(segment => {
    const button = el('button');
    button.style.setProperty('--swatch', `var(--${segment.color})`);
    button.style.flex = `${segment.bytes} 0 0px`;
    button.title = `${segment.label} · ${number(segment.bytes)} bytes`;
    button.setAttribute('aria-label', button.title);
    button.onclick = () => select(segment);
    button.tabIndex = -1;
    return button;
  }));
  $('legend').replaceChildren(...sections.map(segment => {
    const button = el('button');
    const swatch = el('span', undefined, 'swatch');
    swatch.style.setProperty('--swatch', `var(--${segment.color})`);
    button.append(swatch, document.createTextNode(`${segment.label} ${byteLabel(segment.bytes)} (${percent(segment.bytes / file.source.size)})`));
    button.onclick = () => select(segment);
    return button;
  }));
  $('space').dataset.detailed = String(members.every(Boolean));
}

async function load(blob, demo = false, started = performance.now()) {
  const own = ++epoch;
  ++inspection;
  current?.verification?.abort();
  tracePanel.clear();
  current = null;
  $('workspace').hidden = true;
  delete $('workspace').dataset.paintedMs;
  status(`Opening ${blob.name}…`);
  try {
    const source = new BlobSource(blob);
    const file = await openFile(source);
    let map, note = '';
    try { map = await readMap(file); } catch (error) { note = ` · ${error.message}`; }
    if (own !== epoch) return;
    const state = {file, map, demo};
    current = state;
    sections($('column'), file.columns.map((entry, i) => [i, entry.name]));
    sections($('map-column'), Array.from({length: map?.columns ?? 0}, (_, i) => [i, `${i} · ${map.names?.[i] ?? 'unnamed slot'}`]));
    $('group').value = 0;
    $('verify').disabled = !file.sealed;
    $('verify').textContent = 'Verify trailer CRC32C';
    $('verification').textContent = file.sealed ? 'Whole-file checksum has not been verified.' : 'Legacy checksums are verified as their sections are read.';
    $('workspace').hidden = false;
    summary(state);
    await selectColumn(0, file.block ? 'envelope' : 'header');
    if (own !== epoch) return;
    summary(state);
    const elapsed = performance.now() - started;
    $('workspace').dataset.openMs = elapsed.toFixed(2);
    $('workspace').dataset.openBytes = String(source.bytesRead);
    status(`${blob.name} · opened ${file.magic} v${file.version} in ${elapsed.toFixed(1)} ms · ${number(source.bytesRead)} bytes read${note}`);
    requestAnimationFrame(() => requestAnimationFrame(() => {
      if (state === current) {
        $('workspace').dataset.paintedMs = (performance.now() - started).toFixed(2);
        detailSpace(state);
        tracePanel.setFile(state);
      }
    }));
  } catch (error) {
    if (own === epoch) status(error.message, true);
  }
}

$('verify').addEventListener('click', async () => {
  const state = current;
  if (!state?.file.sealed) return;
  if (state.verification) return state.verification.abort();
  const controller = new AbortController();
  state.verification = controller;
  $('verify').textContent = 'Cancel verification';
  try {
    const result = await verifyTrailer(state.file, fraction => {
      if (state === current) $('verification').textContent = `Checking CRC32C… ${Math.floor(100 * fraction)}%`;
    }, controller.signal);
    if (state === current) $('verification').textContent = result.valid
      ? `CRC32C matches (${offset(result.expected)}).`
      : `CRC32C mismatch: expected ${offset(result.expected)}, got ${offset(result.actual)}.`;
  } catch (error) {
    if (state === current) $('verification').textContent = error.name === 'AbortError' ? 'Verification cancelled.' : error.message;
  } finally {
    if (state === current) {
      state.verification = null;
      $('verify').textContent = 'Verify trailer CRC32C';
    }
  }
});
$('copy-json').onclick = async () => {
  try {
    await copyText(json(displayed));
    $('copy-json').textContent = 'Copied';
  } catch (error) {
    $('copy-json').textContent = error.message;
  }
  setTimeout(() => $('copy-json').textContent = 'Copy decoded JSON', 1500);
};
$('column').onchange = () => selectColumn(Number($('column').value), $('section').value);
$('section').onchange = () => choose($('section').value);
$('group').onchange = () => choose($('section').value);
$('ordinal').onchange = inspect;
$('map-column').onchange = () => choose('map');
$('file').onchange = event => {
  const file = event.target.files[0];
  if (file) load(file);
  event.target.value = '';
};
let drag = 0;
document.addEventListener('dragenter', event => {
  if (!event.dataTransfer.types.includes('Files')) return;
  ++drag;
  $('drop').classList.add('drag');
});
document.addEventListener('dragleave', () => {
  if (--drag <= 0) {
    drag = 0;
    $('drop').classList.remove('drag');
  }
});
document.addEventListener('dragover', event => {
  if (event.dataTransfer.types.includes('Files')) event.preventDefault();
});
document.addEventListener('drop', event => {
  if (!event.dataTransfer.files.length) return;
  event.preventDefault();
  drag = 0;
  $('drop').classList.remove('drag');
  load(event.dataTransfer.files[0]);
});
$('demo').onclick = async () => {
  const started = performance.now();
  const before = epoch;
  try {
    const {demoFile} = await import('./demo.js');
    if (before === epoch) load(demoFile(), true, started);
  } catch (error) { status(error.message, true); }
};
try { $('theme').value = localStorage.getItem('fidx-theme') ?? 'auto'; } catch { /* browser may deny storage */ }
document.documentElement.dataset.theme = $('theme').value;
$('theme').onchange = event => {
  document.documentElement.dataset.theme = event.target.value;
  try { localStorage.setItem('fidx-theme', event.target.value); } catch { /* theme still applies */ }
};
