export function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}
export const offset = n => `0x${n.toString(16).padStart(8, '0')}`;
export const json = value => JSON.stringify(value, (_, v) => typeof v === 'bigint' ? v.toString() : v, 2);

export async function copyText(text) {
  if (navigator.clipboard && window.isSecureContext) return navigator.clipboard.writeText(text);
  const input = el('textarea');
  input.value = text;
  input.className = 'sr';
  const active = document.activeElement;
  document.body.append(input);
  input.select();
  try {
    if (!document.execCommand('copy')) throw new Error('Clipboard is unavailable');
  } finally {
    input.remove();
    active?.focus();
  }
}

export class HexView {
  constructor(container) {
    this.request = 0;
    const title = el('div', undefined, 'pane-title hex-title');
    title.append(el('h3', 'Hex + ASCII'));
    const nav = el('div', undefined, 'hex-nav');
    this.prev = el('button', '←');
    this.next = el('button', '→');
    this.copy = el('button', 'Copy offset');
    this.prev.setAttribute('aria-label', 'Previous hex window');
    this.next.setAttribute('aria-label', 'Next hex window');
    this.prev.onclick = () => this.seek(this.at - 256);
    this.next.onclick = () => this.seek(this.at + 256);
    this.copy.onclick = async () => {
      try {
        await copyText(offset(this.pinned?.start ?? this.at));
        this.copy.textContent = 'Copied';
      } catch (error) {
        this.copy.textContent = error.message;
      }
    };
    this.label = el('span');
    nav.append(this.label, this.prev, this.next, this.copy);
    title.append(nav);
    this.body = el('div', undefined, 'hex-scroll');
    this.body.tabIndex = 0;
    this.body.setAttribute('aria-label', 'Hexadecimal bytes and ASCII; use arrow keys to navigate');
    this.body.addEventListener('keydown', event => {
      if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
        event.preventDefault();
        this.seek(this.at + (event.key === 'ArrowLeft' ? -256 : 256));
      }
    });
    container.replaceChildren(title, this.body);
  }

  show(source, extent, start = extent.start) {
    this.source = source;
    this.extent = extent;
    this.pinned = null;
    this.active = null;
    return this.seek(start);
  }

  async seek(start) {
    const request = ++this.request, {extent, source} = this;
    const end = extent.start + extent.size;
    this.at = Math.min(Math.max(extent.start, start), Math.max(extent.start, end - 1));
    const length = Math.min(256, end - this.at);
    this.prev.disabled = this.at === extent.start;
    this.next.disabled = this.at + length >= end;
    this.copy.textContent = 'Copy offset';
    this.label.textContent = `${offset(this.at)} · ${length} B`;
    try {
      const bytes = await source.read(this.at, length);
      if (request !== this.request) return;
      const fragment = document.createDocumentFragment();
      const cells = [];
      for (let i = 0; i < bytes.length; i += 16) {
        const line = el('div', undefined, 'hex-line');
        const h = el('span'), a = el('span');
        line.append(el('span', offset(this.at + i), 'hex-address'), h, a);
        for (let j = i; j < Math.min(i + 16, bytes.length); ++j) {
          const b = bytes[j];
          const hexCell = el('span', b.toString(16).padStart(2, '0'), 'hex-byte');
          const ascii = el('span', b >= 32 && b < 127 ? String.fromCharCode(b) : '·', 'hex-char');
          hexCell.dataset.offset = ascii.dataset.offset = String(this.at + j);
          h.append(hexCell);
          a.append(ascii);
          cells.push([this.at + j, hexCell, ascii]);
        }
        fragment.append(line);
      }
      this.cells = cells;
      this.body.replaceChildren(length ? fragment : el('p', 'No bytes in this section.', 'empty'));
      this.paint();
    } catch (error) {
      if (request === this.request) this.body.replaceChildren(el('p', error.message, 'empty'));
    }
  }

  highlight(field, pin = false) {
    if (pin) this.pinned = field;
    this.active = field ?? this.pinned;
    const requested = this.active;
    if (requested?.size && (requested.start < this.at || requested.start >= this.at + 256)) {
      this.seek(requested.start);
    } else this.paint();
  }

  paint() {
    const selected = this.active;
    for (const [at, h, a] of this.cells ?? []) {
      const on = Boolean(selected && at >= selected.start && at - selected.start < selected.size);
      h.classList.toggle('active', on);
      a.classList.toggle('active', on);
    }
  }
}
