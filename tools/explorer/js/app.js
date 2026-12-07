import { FidxFileView, SECTION_META, u16, u32, decodePostingFrame } from "./core.js";
import { DEMO_NAME, demoBytes } from "./demo.js";

const $ = id => document.getElementById(id);
let state = { meta: null, hexBytes: new Uint8Array(0), hexBase: 0 };

function fmtBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MiB`;
}

function renderHex(bytes, baseOff, hiStart = -1, hiEnd = -1) {
  state.hexBytes = bytes;
  state.hexBase = baseOff;
  const maxShow = Math.min(bytes.length, 1024);
  $("hex-range").textContent = `Bytes ${baseOff}..${baseOff + maxShow}${bytes.length > maxShow ? ` (showing first ${maxShow} of ${bytes.length})` : ""}`;
  let html = "";
  for (let i = 0; i < maxShow; i += 16) {
    html += `<span class="hx-off">${(baseOff + i).toString(16).padStart(8, "0")}</span>`;
    let asc = "";
    for (let j = 0; j < 16; j++) {
      if (i + j < maxShow) {
        const b = bytes[i + j];
        const hi = (i + j >= hiStart && i + j < hiEnd) ? " hi" : "";
        html += `<span class="hx-b${hi}">${b.toString(16).padStart(2, "0")}</span> `;
        asc += (b >= 32 && b < 127) ? String.fromCharCode(b).replace(/&/g, "&amp;").replace(/</g, "&lt;") : ".";
      } else {
        html += "   ";
      }
    }
    html += `<span class="hx-asc">${asc}</span>\n`;
  }
  $("hex-view").innerHTML = html;
}

function bindHighlights(container) {
  container.querySelectorAll("[data-hi]").forEach(el => {
    el.addEventListener("mouseenter", () => {
      const [s, e] = el.dataset.hi.split(":").map(Number);
      renderHex(state.hexBytes, state.hexBase, s, e);
    });
    el.addEventListener("mouseleave", () => renderHex(state.hexBytes, state.hexBase));
  });
}

async function openSource(source, name, size) {
  try {
    $("status-msg").textContent = "";
    const view = new FidxFileView(source, name, size);
    const meta = await view.parse();
    state.meta = meta;

    $("empty-state").hidden = true;
    $("workspace").hidden = false;
    $("btn-verify").hidden = false;
    $("file-title").textContent = `${meta.name} (${fmtBytes(meta.size)})`;
    $("verify-pill").className = "pill pill-muted";
    $("verify-pill").textContent = `Unverified · Trailer 0x${meta.expectedCrc.toString(16).padStart(8, "0")}`;

    const totalRows = meta.rows.reduce((a, b) => a + b, 0);
    const kpis = [
      ["Format", `FIDX v${meta.version}`],
      ["File Size", fmtBytes(meta.size)],
      ["Columns", meta.colCount],
      ["Row Groups", `${meta.groupCount} (${totalRows.toLocaleString()} rows)`],
      ["Sections", meta.secCount],
      ["Source Identity", meta.sourceId.slice(0, 16) + "…"],
    ];
    $("kpi-grid").innerHTML = kpis.map(([l, v]) =>
      `<div class="kpi"><div class="kpi-label">${l}</div><div class="kpi-val">${v}</div></div>`
    ).join("");

    // Dynamic Section Map
    const segs = [
      { label: "HDR", color: "#6366f1", size: 64 + meta.secCount * 24, view: "header" },
      ...meta.sections.map(s => ({
        label: s.meta.name, color: s.meta.color, size: s.size,
        view: s.type === 2 ? "columns" : s.type === 3 ? "filter" : s.type === 4 ? "bucket" : s.type === 5 ? "posting" : s.type === 6 ? "pagemap" : "header",
      })),
      { label: "CRC", color: "#64748b", size: 4, view: "header" },
    ];
    $("section-map").innerHTML = segs.map(s => {
      const pct = Math.max(0.6, (s.size / meta.size) * 100);
      return `<div class="sec-seg" style="width:${pct}%;background:${s.color}" data-jump="${s.view}" title="${s.label}: ${fmtBytes(s.size)} (${((s.size / meta.size) * 100).toFixed(1)}%)">${pct > 6 ? s.label : ""}</div>`;
    }).join("");
    $("section-legend").innerHTML = segs.map(s =>
      `<span class="leg-item" data-jump="${s.view}"><span class="leg-dot" style="background:${s.color}"></span>${s.label} · ${fmtBytes(s.size)} (${((s.size / meta.size) * 100).toFixed(1)}%)</span>`
    ).join("");
    document.querySelectorAll("[data-jump]").forEach(el => el.addEventListener("click", () => {
      $("nav-view").value = el.dataset.jump;
      renderInspector();
    }));

    // Populate selectors
    const colOpts = meta.columns.map(c => `<option value="${c.index}">${c.name} (${c.pipelineText})</option>`).join("");
    const grpOpts = meta.rows.map((r, g) => `<option value="${g}">Group ${g} (${r.toLocaleString()} rows)</option>`).join("");
    $("trace-col").innerHTML = colOpts;
    $("trace-group").innerHTML = grpOpts;
    $("nav-col").innerHTML = colOpts;
    $("nav-group").innerHTML = grpOpts;

    // Default demo trace key
    if (meta.columns[0]?.name === "o_orderkey") {
      $("trace-key").value = "42";
      runTrace();
    } else {
      $("trace-out").innerHTML = `<div class="step-card"><div class="step-title">Ready</div><div class="step-sub">Enter a key above to trace Tier 0 → Tier 1 → Tier 2.</div></div>`;
    }
    $("nav-view").value = "header";
    await renderInspector();
  } catch (err) {
    $("status-msg").textContent = `Error: ${err.message}`;
  }
}

async function renderInspector() {
  const meta = state.meta;
  if (!meta) return;
  const view = $("nav-view").value;
  const needsCol = view === "filter" || view === "bucket" || view === "posting";
  const needsOrd = view === "filter" || view === "bucket";
  $("nav-col").hidden = !needsCol;
  $("nav-group").hidden = !needsCol;
  $("nav-ord").hidden = !needsOrd;

  const colIdx = Number($("nav-col").value || 0);
  const grpIdx = Number($("nav-group").value || 0);
  const ord = Math.max(0, Number($("nav-ord").value || 0));
  const pane = $("decoded-pane");

  if (view === "header") {
    $("inspect-heading").textContent = "Header (64B) & Dynamic Section Directory";
    const hdrBytes = await meta.view.read(0, 64 + meta.secCount * 24);
    renderHex(hdrBytes, 0);
    const fields = [
      ["Magic", meta.magic, "0:4"],
      ["Version", meta.version, "4:8"],
      ["Flags", meta.flags, "8:12"],
      ["Section Count", meta.secCount, "12:16"],
      ["Source Identity (EOF SHA-256)", meta.sourceId, "16:48"],
      ["Body Size (excl. 4B CRC32C)", `${meta.bodySize.toLocaleString()} B`, "48:56"],
      ["Row Groups (G)", meta.groupCount, "56:60"],
      ["Columns (C)", meta.colCount, "60:64"],
    ];
    let html = `<table class="kv-table"><thead><tr><th>Header Field</th><th>Value</th></tr></thead><tbody>`;
    for (const [k, v, hi] of fields) html += `<tr class="kv-row" data-hi="${hi}"><td>${k}</td><td class="mono">${v}</td></tr>`;
    html += `</tbody></table><table class="kv-table"><thead><tr><th>Section</th><th>Type</th><th>Offset</th><th>Size</th></tr></thead><tbody>`;
    for (const s of meta.sections) {
      const sOff = 64 + s.index * 24;
      html += `<tr class="kv-row" data-hi="${sOff}:${sOff + 24}"><td><span class="leg-dot" style="display:inline-block;background:${s.meta.color};margin-right:6px"></span>${s.meta.name}</td><td class="mono">${s.type}</td><td class="mono">0x${s.offset.toString(16)}</td><td class="mono">${fmtBytes(s.size)}</td></tr>`;
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    bindHighlights(pane);
    return;
  }

  if (view === "columns") {
    $("inspect-heading").textContent = "Columns Catalog (Section 2)";
    const sec = meta.byType.get(2);
    const bytes = await meta.view.read(sec.offset, Math.min(sec.size, 1024));
    renderHex(bytes, sec.offset);
    let html = `<table class="kv-table"><thead><tr><th>Column</th><th>Pipeline</th><th>Seed</th><th>Filters</th><th>Buckets</th><th>Postings</th></tr></thead><tbody>`;
    for (const c of meta.columns) {
      html += `<tr><td class="mono"><b>${c.name}</b></td><td class="mono">${c.pipelineText}</td><td class="mono">${c.seed}</td><td class="mono">${fmtBytes(c.colFilters)}</td><td class="mono">${fmtBytes(c.colBuckets)}</td><td class="mono">${fmtBytes(c.colPostBytes)}</td></tr>`;
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    return;
  }

  const col = meta.columns[colIdx];
  const gv = col.groups[grpIdx];

  if (view === "filter") {
    $("inspect-heading").textContent = `Tier 0 · Split-Block Bloom #${ord} (${col.name}, Group ${grpIdx})`;
    if (!gv.filters) { pane.innerHTML = `<p class="muted">No Bloom blocks in this group.</p>`; renderHex(new Uint8Array(0), 0); return; }
    const idx = Math.min(ord, gv.filters - 1);
    $("nav-ord").max = gv.filters - 1; $("nav-ord").value = idx;
    const off = gv.filterOff + idx * 32;
    const bytes = await meta.view.read(off, 32);
    renderHex(bytes, off);
    let setBits = 0;
    let lanesHtml = "";
    for (let l = 0; l < 8; l++) {
      const w = u32(bytes, l * 4);
      let cells = "";
      for (let b = 0; b < 32; b++) {
        const on = ((w >>> b) & 1) === 1;
        if (on) setBits++;
        cells += `<div class="bit${on ? " on" : ""}"></div>`;
      }
      lanesHtml += `<div class="bloom-lane" data-hi="${l * 4}:${l * 4 + 4}"><div class="bloom-lane-hdr">L${l} · 0x${w.toString(16).padStart(8, "0")}</div><div class="bit-cells">${cells}</div></div>`;
    }
    pane.innerHTML = `<div class="muted">Block ${idx} / ${gv.filters - 1} · Fill: <b>${setBits}/256 bits (${((setBits / 256) * 100).toFixed(1)}%)</b> · 1 cache line (32 B)</div><div class="bloom-grid">${lanesHtml}</div>`;
    bindHighlights(pane);
    return;
  }

  if (view === "bucket") {
    $("inspect-heading").textContent = `Tier 1 · 96B AVX2 Bucket #${ord} (${col.name}, Group ${grpIdx})`;
    if (!gv.buckets) { pane.innerHTML = `<p class="muted">No buckets in this group.</p>`; renderHex(new Uint8Array(0), 0); return; }
    const idx = Math.min(ord, gv.buckets - 1);
    $("nav-ord").max = gv.buckets - 1; $("nav-ord").value = idx;
    const off = gv.bucketOff + idx * 96;
    const bytes = await meta.view.read(off, 96);
    renderHex(bytes, off);
    let boxes = "", used = 0, inl = 0;
    for (let s = 0; s < 16; s++) {
      const fp = u16(bytes, s * 2), ref = u32(bytes, 32 + s * 4);
      let cls = "", tag = `<span class="slot-tag tag-empty">EMPTY</span>`, val = "—";
      if (ref === 0x7fffffff) { used++; cls = " omit"; tag = `<span class="slot-tag tag-omit">OMIT</span>`; val = ">3% rows"; }
      else if ((ref & 0x80000000) !== 0) { used++; inl++; cls = " inline"; tag = `<span class="slot-tag tag-inline">INLINE</span>`; val = `row ${(ref & 0x7fffffff) >>> 0}`; }
      else if (ref !== 0) { used++; cls = " posting"; tag = `<span class="slot-tag tag-post">POST</span>`; val = `off ${ref - 1}`; }
      boxes += `<div class="slot-box${cls}" data-hi="${32 + s * 4}:${36 + s * 4}">${tag}<div>#${s} fp=0x${fp.toString(16).padStart(4, "0")}</div><div class="muted">${val}</div></div>`;
    }
    pane.innerHTML = `<div class="muted">Bucket ${idx} / ${gv.buckets - 1} · Occupancy: <b>${used}/16</b> (${inl} inline K=1) · Probed in 1 AVX2 VPCMPEQW</div><div class="bucket-grid">${boxes}</div>`;
    bindHighlights(pane);
    return;
  }

  if (view === "posting") {
    $("inspect-heading").textContent = `Tier 2 · Postings (${col.name}, Group ${grpIdx})`;
    if (!gv.postBytes) { pane.innerHTML = `<p class="muted">No posting bytes in this group (all unique keys are inlined K=1 in Tier 1!).</p>`; renderHex(new Uint8Array(0), 0); return; }
    const bytes = await meta.view.read(gv.postOff, Math.min(gv.postBytes, 4096));
    renderHex(bytes, gv.postOff);
    let html = `<table class="kv-table"><thead><tr><th>Offset</th><th>Encoding</th><th>Rows</th><th>Row Range</th><th>Sample Rows</th></tr></thead><tbody>`;
    let pos = 0, shown = 0;
    while (pos + 16 <= bytes.length && shown < 24) {
      try {
        const fr = decodePostingFrame(bytes, pos, gv.rows);
        html += `<tr class="kv-row" data-hi="${pos}:${pos + fr.byteLen}"><td class="mono">${pos}</td><td class="mono">${fr.encoding}${fr.width ? ` (w=${fr.width})` : ""}</td><td class="mono">${fr.take}</td><td class="mono">${fr.rows[0]}..${fr.lastRow}</td><td class="mono">${fr.rows.slice(0, 6).join(", ")}${fr.rows.length > 6 ? "…" : ""}</td></tr>`;
        pos += fr.byteLen;
        shown++;
      } catch { break; }
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    bindHighlights(pane);
    return;
  }

  if (view === "pagemap") {
    $("inspect-heading").textContent = "Embedded Parquet PAGE_MAP (Section 6)";
    const sec = meta.byType.get(6);
    if (!sec || !sec.size) { pane.innerHTML = `<p class="muted">No embedded PAGE_MAP section in this file.</p>`; renderHex(new Uint8Array(0), 0); return; }
    const bytes = await meta.view.read(sec.offset, Math.min(sec.size, 4096));
    renderHex(bytes, sec.offset);
    let preview = "";
    try { preview = new TextDecoder().decode(bytes); } catch { preview = "(binary page map)"; }
    pane.innerHTML = `<div class="muted">Size: <b>${fmtBytes(sec.size)}</b> at offset <code>0x${sec.offset.toString(16)}</code> (zero-copy mmap open, 0 Parquet scan)</div><pre class="step-card mono" style="overflow:auto;max-height:360px">${preview.replace(/&/g, "&amp;").replace(/</g, "&lt;")}</pre>`;
  }
}

async function runTrace() {
  const meta = state.meta;
  if (!meta) return;
  const res = await meta.view.traceLookup(meta, Number($("trace-col").value), Number($("trace-group").value), $("trace-key").value, $("trace-hex").checked);
  const cards = [];
  cards.push(`<div class="step-card"><div class="step-title">1 · Pipeline &amp; XXH3-64</div><div class="step-main">${res.hashHex}</div><div class="step-sub">fp16 = 0x${res.fp.toString(16).padStart(4, "0")} · sliced ${res.sliced.length} B</div></div>`);
  if (res.bloom) {
    const b = res.bloom;
    cards.push(`<div class="step-card ${b.hit ? "hit" : "miss"}"><div class="step-title">2 · Tier 0 Bloom (32 B)</div><div class="step-main">${b.hit ? "HIT (8/8 lanes)" : "DEFINITE MISS"}</div><div class="step-sub">Block #${b.blockIdx} @ 0x${b.blockOff.toString(16)} · bits [${b.lanes.map(l => `${l.bit}${l.set ? "✓" : "✗"}`).join(" ")}]</div></div>`);
  }
  if (res.bucket) {
    const bk = res.bucket;
    cards.push(`<div class="step-card ${bk.foundRef ? "hit" : "miss"}"><div class="step-title">3 · Tier 1 Bucket (96 B)</div><div class="step-main">${res.outcome}</div><div class="step-sub">Home bucket #${bk.homeBucket} · probed ${bk.probed.length} bucket(s)</div></div>`);
  }
  cards.push(`<div class="step-card ${res.candidates.length ? "hit" : "miss"}"><div class="step-title">4 · Result (${res.candidates.length} rows)</div><div class="step-main">${res.candidates.length ? res.candidates.slice(0, 12).join(", ") + (res.candidates.length > 12 ? "…" : "") : "0 candidates (Parquet skipped!)"}</div><div class="step-sub">${res.outcome === "INLINE_HIT" ? "Inlined K=1 in Tier 1 — 0 posting bytes read!" : res.postings ? `Decoded ${res.postings.frames.length} posting frame(s)` : "Zero posting I/O"}</div></div>`);
  $("trace-out").innerHTML = cards.join("");
}

window.addEventListener("DOMContentLoaded", () => {
  const loadDemo = () => { const b = demoBytes(); openSource(b, DEMO_NAME, b.length); };
  $("btn-demo").addEventListener("click", loadDemo);
  $("btn-demo-hero").addEventListener("click", loadDemo);
  $("file-input").addEventListener("change", e => {
    const f = e.target.files?.[0];
    if (f) openSource(f, f.name, f.size);
  });
  const dz = $("dropzone");
  dz.addEventListener("dragover", e => { e.preventDefault(); dz.classList.add("dragover"); });
  dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
  dz.addEventListener("drop", e => {
    e.preventDefault(); dz.classList.remove("dragover");
    const f = e.dataTransfer.files?.[0];
    if (f) openSource(f, f.name, f.size);
  });
  $("btn-verify").addEventListener("click", async () => {
    if (!state.meta) return;
    const v = await state.meta.view.verifyCrc(state.meta);
    $("verify-pill").className = `pill ${v.ok ? "pill-ok" : "pill-err"}`;
    $("verify-pill").textContent = v.ok
      ? `CRC32C Valid · 0x${v.computed.toString(16).padStart(8, "0")}`
      : `CRC32C Mismatch (got 0x${v.computed.toString(16)})`;
  });
  $("btn-theme").addEventListener("click", () => {
    const cur = document.documentElement.getAttribute("data-theme");
    document.documentElement.setAttribute("data-theme", cur === "dark" ? "light" : "dark");
  });
  $("trace-form").addEventListener("submit", e => { e.preventDefault(); runTrace(); });
  ["nav-view", "nav-col", "nav-group", "nav-ord"].forEach(id => $(id).addEventListener("change", renderInspector));
});
