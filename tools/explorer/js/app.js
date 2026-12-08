import { FidxFileView, u16, u32, decodePostingFrame } from "./core.js";
import { DEMO_NAME, demoBytes } from "./demo.js";

const $ = id => document.getElementById(id);
let state = { meta: null, hexBytes: new Uint8Array(0), hexBase: 0, highlightSlot: -1, highlightPostOff: -1 };

const VIEW_DOCS = {
  header: "<strong>Header (64 B) + Section Directory (S × 24 B):</strong> Self-describing container. The 32-byte Source Identity hashes only Parquet's EOF footer (&lt;1 ms even on 25 GB files). Hover any row to highlight its exact bytes.",
  columns: "<strong>Columns Catalog (Section 2):</strong> Sorted lexicographically for O(log C) binary search. Each column stores its pipeline DSL, XXH3-64 seed, and per-group layout (adaptive <code>REF16</code> vs <code>REF32</code>). <em>Click any column row to jump into its TAGS/REFS buckets.</em>",
  bucket: "<strong>SoA TAGS (32 B) || REFS (32 B or 64 B):</strong> Zero Bloom filter! <code>fp == 0</code> is reserved as the EMPTY sentinel. A miss probes 1 cache line (32 B TAGS) via AVX2 <code>VPCMPEQW</code> and stops at <code>slot[15] == 0</code> without touching REFS. <em>Click any POST slot to jump straight to its posting frame.</em>",
  posting: "<strong>Compact Entropy-Coded Postings (Section 5):</strong> Unique keys (<code>K=1</code>) are inlined in REFS (0 posting bytes). Short lists (<code>2..127</code>) use a 1-byte header + StreamVByte; long lists (<code>≥128</code>) use <code>0x80</code> + 16 B skip header + 4-lane BP128 for frame-skipping <code>fidx_and</code>.",
  pagemap: "<strong>Embedded Parquet PAGE_MAP (Section 6):</strong> Stored inside the same SSD-cached <code>.fidx</code> file so selective Parquet reads know exact page byte offsets in &lt;0.1 ms with zero upfront Parquet scanning.",
};

function fmtBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MiB`;
}

function renderHex(bytes, baseOff, hiStart = -1, hiEnd = -1) {
  state.hexBytes = bytes;
  state.hexBase = baseOff;
  const maxShow = Math.min(bytes.length, 1024);
  $("hex-range").textContent = `Bytes 0x${baseOff.toString(16)}..0x${(baseOff + maxShow).toString(16)} (${bytes.length} B)`;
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
      } else html += "   ";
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

async function jumpTo(view, colIdx = null, grpIdx = null, ord = null, highlightSlot = -1, highlightPostOff = -1) {
  $("nav-view").value = view;
  if (colIdx !== null) $("nav-col").value = String(colIdx);
  if (grpIdx !== null) $("nav-group").value = String(grpIdx);
  if (ord !== null) $("nav-ord").value = String(ord);
  state.highlightSlot = highlightSlot;
  state.highlightPostOff = highlightPostOff;
  await renderInspector();
  $("inspect-heading").scrollIntoView({ behavior: "smooth", block: "nearest" });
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
    $("verify-pill").textContent = `FAST mode · Trailer 0x${meta.expectedCrc.toString(16).padStart(8, "0")}`;

    const totalRows = meta.rows.reduce((a, b) => a + b, 0);
    const ref16Groups = meta.columns.reduce((acc, c) => acc + c.groups.filter(g => g.ref16).length, 0);
    const kpis = [
      ["Format", `FIDX v${meta.version} (SoA)`],
      ["File Size", fmtBytes(meta.size)],
      ["Columns", meta.colCount],
      ["Row Groups", `${meta.groupCount} (${totalRows.toLocaleString()} rows)`],
      ["REF16 Groups", `${ref16Groups} (2 B/ref)`],
      ["Bytes / Row", `${(meta.size / Math.max(1, totalRows * meta.colCount)).toFixed(2)} B/col-row`],
    ];
    $("kpi-grid").innerHTML = kpis.map(([l, v]) =>
      `<div class="kpi"><div class="kpi-label">${l}</div><div class="kpi-val">${v}</div></div>`
    ).join("");

    const segs = [
      { label: "HDR", color: "#6366f1", size: 64 + meta.secCount * 24, view: "header" },
      ...meta.sections.map(s => ({
        label: s.meta.name, color: s.meta.color, size: s.size,
        view: s.type === 2 ? "columns" : (s.type === 3 || s.type === 4) ? "bucket" : s.type === 5 ? "posting" : s.type === 6 ? "pagemap" : "header",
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
    document.querySelectorAll("[data-jump]").forEach(el => el.addEventListener("click", () => jumpTo(el.dataset.jump)));

    const colOpts = meta.columns.map(c => `<option value="${c.index}">${c.name} (${c.pipelineText})</option>`).join("");
    const grpOpts = meta.rows.map((r, g) => `<option value="${g}">Group ${g} (${r.toLocaleString()} rows)</option>`).join("");
    $("trace-col").innerHTML = colOpts;
    $("trace-group").innerHTML = grpOpts;
    $("nav-col").innerHTML = colOpts;
    $("nav-group").innerHTML = grpOpts;

    const isDemo = meta.columns.some(c => c.name === "o_orderkey") && meta.columns.some(c => c.name === "o_clerk");
    $("trace-presets").hidden = !isDemo;
    if (isDemo) {
      $("trace-col").value = String(meta.columns.findIndex(c => c.name === "o_orderkey"));
      $("trace-key").value = "42";
      await runTrace();
    } else {
      $("trace-out").innerHTML = `<div class="step-card"><div class="step-title">Ready</div><div class="step-sub">Enter any key above to trace XXH3-64 → 32B SoA TAGS → REFS → Postings.</div></div>`;
    }
    await jumpTo("header");
  } catch (err) {
    $("status-msg").textContent = `Error: ${err.message}`;
  }
}

async function renderInspector() {
  const meta = state.meta;
  if (!meta) return;
  const view = $("nav-view").value;
  $("view-explainer").innerHTML = VIEW_DOCS[view] || "";
  const needsCol = view === "bucket" || view === "posting";
  $("nav-col").hidden = !needsCol;
  $("nav-group").hidden = !needsCol;
  $("ord-stepper").hidden = view !== "bucket";

  const colIdx = Number($("nav-col").value || 0);
  const grpIdx = Number($("nav-group").value || 0);
  const ord = Math.max(0, Number($("nav-ord").value || 0));
  const pane = $("decoded-pane");

  if (view === "header") {
    $("inspect-heading").textContent = "Header (64B) & Dynamic Section Directory";
    renderHex(await meta.view.read(0, 64 + meta.secCount * 24), 0);
    const fields = [
      ["Magic", meta.magic, "0:4"], ["Version", meta.version, "4:8"],
      ["Flags", meta.flags, "8:12"], ["Section Count", meta.secCount, "12:16"],
      ["Source Identity (EOF SHA-256)", meta.sourceId, "16:48"],
      ["Body Size (excl. 4B CRC32C)", `${meta.bodySize.toLocaleString()} B`, "48:56"],
      ["Row Groups (G)", meta.groupCount, "56:60"], ["Columns (C)", meta.colCount, "60:64"],
    ];
    let html = `<table class="kv-table"><thead><tr><th>Header Field</th><th>Value</th></tr></thead><tbody>`;
    for (const [k, v, hi] of fields) html += `<tr class="kv-row" data-hi="${hi}"><td>${k}</td><td class="mono">${v}</td></tr>`;
    html += `</tbody></table><table class="kv-table"><thead><tr><th>Section (click to inspect)</th><th>Type</th><th>Offset</th><th>Size</th></tr></thead><tbody>`;
    for (const s of meta.sections) {
      const sOff = 64 + s.index * 24;
      const target = s.type === 2 ? "columns" : (s.type === 3 || s.type === 4) ? "bucket" : s.type === 5 ? "posting" : s.type === 6 ? "pagemap" : "header";
      html += `<tr class="kv-row" data-hi="${sOff}:${sOff + 24}" data-sec-jump="${target}"><td><span class="leg-dot" style="display:inline-block;background:${s.meta.color};margin-right:6px"></span><b>${s.meta.name}</b> <span class="muted">(${s.meta.label})</span></td><td class="mono">${s.type}</td><td class="mono">0x${s.offset.toString(16)}</td><td class="mono">${fmtBytes(s.size)}</td></tr>`;
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    bindHighlights(pane);
    pane.querySelectorAll("[data-sec-jump]").forEach(r => r.addEventListener("click", () => jumpTo(r.dataset.secJump)));
    return;
  }

  if (view === "columns") {
    $("inspect-heading").textContent = "Columns Catalog (Section 2)";
    const sec = meta.byType.get(2);
    renderHex(await meta.view.read(sec.offset, Math.min(sec.size, 1024)), sec.offset);
    let html = `<table class="kv-table"><thead><tr><th>Column (click to inspect)</th><th>Pipeline</th><th>Mode</th><th>TAGS</th><th>REFS</th><th>POSTINGS</th></tr></thead><tbody>`;
    for (const c of meta.columns) {
      const r16 = c.groups.filter(g => g.ref16).length;
      html += `<tr class="kv-row" data-col-jump="${c.index}"><td class="mono"><b>${c.name}</b></td><td class="mono">${c.pipelineText}</td><td class="mono">${r16 ? `REF16 (${r16}/${c.groups.length})` : "REF32"}</td><td class="mono">${fmtBytes(c.colTags)}</td><td class="mono">${fmtBytes(c.colRefs)}</td><td class="mono">${fmtBytes(c.colPostBytes)}</td></tr>`;
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    pane.querySelectorAll("[data-col-jump]").forEach(r => r.addEventListener("click", () => jumpTo("bucket", Number(r.dataset.colJump), 0, 0)));
    return;
  }

  const col = meta.columns[colIdx], gv = col.groups[grpIdx];

  if (view === "bucket") {
    $("inspect-heading").textContent = `SoA TAGS (32B) + REFS (${gv.ref16 ? "32B REF16" : "64B REF32"}) · ${col.name} · Group ${grpIdx} · Bucket #${ord}`;
    if (!gv.buckets) { pane.innerHTML = `<p class="muted">No buckets in this group.</p>`; renderHex(new Uint8Array(0), 0); return; }
    const idx = Math.min(ord, gv.buckets - 1);
    $("nav-ord").max = gv.buckets - 1; $("nav-ord").value = idx;
    const tBytes = await meta.view.read(gv.tagOff + idx * 32, 32);
    const refLen = gv.ref16 ? 32 : 64;
    const rBytes = await meta.view.read(gv.refOff + idx * refLen, refLen);
    renderHex(tBytes, gv.tagOff + idx * 32, state.highlightSlot >= 0 ? state.highlightSlot * 2 : -1, state.highlightSlot >= 0 ? state.highlightSlot * 2 + 2 : -1);
    let boxes = "", used = 0, inl = 0;
    for (let s = 0; s < 16; s++) {
      const fp = u16(tBytes, s * 2);
      let cls = s === state.highlightSlot ? " selected" : "", tag = `<span class="slot-tag tag-empty">EMPTY</span>`, val = "fp=0 sentinel", postAttr = "";
      if (fp !== 0) {
        used++;
        if (gv.ref16) {
          inl++; cls += " inline"; tag = `<span class="slot-tag tag-inline">REF16</span>`; val = `row ${u16(rBytes, s * 2)}`;
        } else {
          const ref = u32(rBytes, s * 4);
          if ((ref & 0x40000000) !== 0 && (ref & 0x80000000) === 0) { cls += " omit"; tag = `<span class="slot-tag tag-omit">OMIT</span>`; val = `cnt=${(ref & 0x3fffffff) >>> 0}`; }
          else if ((ref & 0x80000000) !== 0) { inl++; cls += " inline"; tag = `<span class="slot-tag tag-inline">INLINE</span>`; val = `row ${(ref & 0x7fffffff) >>> 0}`; }
          else { cls += " posting"; tag = `<span class="slot-tag tag-post">POST</span>`; val = `off ${ref - 1} →`; postAttr = ` data-post-jump="${ref - 1}"`; }
        }
      }
      boxes += `<div class="slot-box${cls}" data-hi="${s * 2}:${s * 2 + 2}"${postAttr}>${tag}<div>#${s} fp=0x${fp.toString(16).padStart(4, "0")}</div><div class="muted">${val}</div></div>`;
    }
    pane.innerHTML = `<div class="muted">Bucket ${idx}/${gv.buckets - 1} · Occupancy: <b>${used}/16</b> (${inl} inline) · Misses stop at slot 15 == 0 inside this 32 B cache line</div><div class="bucket-grid">${boxes}</div>`;
    bindHighlights(pane);
    pane.querySelectorAll("[data-post-jump]").forEach(el => el.addEventListener("click", () => {
      jumpTo("posting", colIdx, grpIdx, 0, -1, Number(el.dataset.postJump));
    }));
    return;
  }

  if (view === "posting") {
    $("inspect-heading").textContent = `Compact Postings · ${col.name} · Group ${grpIdx}`;
    if (!gv.postBytes) { pane.innerHTML = `<p class="muted">0 posting bytes — every unique key in this group is inlined directly in REFS!</p>`; renderHex(new Uint8Array(0), 0); return; }
    const startOff = state.highlightPostOff >= 0 ? state.highlightPostOff : 0;
    const readLen = Math.min(gv.postBytes - startOff, 4096);
    const bytes = await meta.view.read(gv.postOff + startOff, readLen);
    renderHex(bytes, gv.postOff + startOff);
    let html = `<table class="kv-table"><thead><tr><th>Rel Offset</th><th>Encoding</th><th>Rows</th><th>Row Range</th><th>Decoded Row IDs</th></tr></thead><tbody>`;
    let pos = 0, shown = 0;
    while (pos < bytes.length && shown < 24) {
      try {
        const fr = decodePostingFrame(bytes, pos);
        html += `<tr class="kv-row" data-hi="${pos}:${pos + fr.byteLen}"><td class="mono">${startOff + pos}</td><td class="mono">${fr.encoding}${fr.width ? ` (w=${fr.width})` : ""}</td><td class="mono">${fr.take}</td><td class="mono">${fr.rows[0]}..${fr.lastRow}</td><td class="mono">${fr.rows.slice(0, 8).join(", ")}${fr.rows.length > 8 ? "…" : ""}</td></tr>`;
        pos += fr.byteLen; shown++;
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
    pane.innerHTML = `<div class="muted">Size: <b>${fmtBytes(sec.size)}</b> @ <code>0x${sec.offset.toString(16)}</code></div><pre class="step-card mono" style="overflow:auto;max-height:360px">${new TextDecoder().decode(bytes).replace(/&/g, "&amp;").replace(/</g, "&lt;")}</pre>`;
  }
}

async function runTrace() {
  const meta = state.meta;
  if (!meta) return;
  const colIdx = Number($("trace-col").value), grpIdx = Number($("trace-group").value);
  const res = await meta.view.traceLookup(meta, colIdx, grpIdx, $("trace-key").value, $("trace-hex").checked);
  const cards = [];
  cards.push(`<div class="step-card"><div class="step-title">1 · Pipeline &amp; XXH3-64</div><div class="step-main">${res.hashHex}</div><div class="step-sub">fp16 = 0x${res.fp.toString(16).padStart(4, "0")} (non-zero sentinel)</div></div>`);
  if (res.probe) {
    const p = res.probe;
    const matchedBucket = p.probed.find(b => b.matches.length > 0) || p.probed[0];
    const matchedSlot = matchedBucket.matches.length === 1 ? matchedBucket.matches[0] : -1;
    cards.push(`<div class="step-card clickable ${p.foundRef ? "hit" : "miss"}" id="trace-jump-bucket"><div class="step-title">2 · SoA TAGS Probe (click to inspect →)</div><div class="step-main">${p.foundRef ? "TAG HIT" : "DEFINITE MISS (1 cache line)"}</div><div class="step-sub">Home #${p.homeBucket} · probed ${p.probed.length} block(s) · REFS touched: <b>${p.refsTouched ? "YES" : "NO (0 B!)"}</b></div></div>`);
    const postOff = (p.foundRef && !(p.foundRef & 0xc0000000)) ? (p.foundRef - 1) : -1;
    const subMsg = res.outcome === "OMITTED_HOT_KEY"
      ? `Omitted (>3% of group): exact count=${res.omittedCount} stored in REF32 with 0 posting bytes!`
      : res.outcome.includes("INLINE")
      ? `Inlined K=1 in ${res.ref16 ? "REF16 (2 B)" : "REF32 (4 B)"} — 0 posting I/O!`
      : res.postings
      ? `Decoded ${res.postings.frames.length} compact frame(s) (click to inspect →)`
      : "Parquet row group skipped completely!";
    cards.push(`<div class="step-card ${postOff >= 0 ? "clickable " : ""}${res.candidates.length ? "hit" : "miss"}" id="trace-jump-post"><div class="step-title">3 · Selection Pushdown Result</div><div class="step-main">${res.outcome}: ${res.candidates.length ? res.candidates.slice(0, 10).join(", ") + (res.candidates.length > 10 ? "…" : "") : (res.omittedCount ? `${res.omittedCount} rows (scan RG)` : "0 rows")}</div><div class="step-sub">${subMsg}</div></div>`);
    $("trace-out").innerHTML = cards.join("");
    $("trace-jump-bucket")?.addEventListener("click", () => jumpTo("bucket", colIdx, grpIdx, matchedBucket.bucketIdx, matchedSlot));
    if (postOff >= 0) $("trace-jump-post")?.addEventListener("click", () => jumpTo("posting", colIdx, grpIdx, 0, -1, postOff));
  } else {
    $("trace-out").innerHTML = cards.join("");
  }
}

function updatePushdownSim() {
  const N = 65536;
  const K = Number($("sim-k").value);
  const M = Number($("sim-m").value);
  const p = K / N;
  const rowsPerPage = N / M;
  const hitFrac = 1 - Math.pow(1 - p, rowsPerPage);
  const estPages = Math.min(M, Math.round(hitFrac * M));
  const push = (K * 100 <= M * 69); // Bernoulli ln(2) crossover
  $("sim-k-val").textContent = String(K);
  $("sim-pct").textContent = `${(p * 100).toFixed(3)}%`;
  $("sim-m-val").textContent = String(M);
  $("sim-verdict").className = `pill ${push ? "pill-ok" : "pill-err"}`;
  $("sim-verdict").textContent = push ? `PUSH DOWN (${(1 / Math.max(0.01, hitFrac)).toFixed(1)}× I/O reduction)` : "FALL BACK TO SEQUENTIAL SCAN";
  $("sim-out").innerHTML =
    `Pages touched: <b>${estPages} / ${M} (${(hitFrac * 100).toFixed(1)}%)</b><br>` +
    `1/1000 rule:   ${K * 1000 <= N ? "<span style='color:var(--green)'>PASS (≤ 0.10%)</span>" : "<span style='color:var(--rose)'>SKIP (&gt; 0.10%)</span>"}<br>` +
    `Bernoulli M:   ${push ? "<span style='color:var(--green)'>PASS (K/M ≤ 0.69)</span>" : "<span style='color:var(--rose)'>SCAN (K/M &gt; 0.69)</span>"}`;
}

window.addEventListener("DOMContentLoaded", () => {
  const loadDemo = () => { const b = demoBytes(); openSource(b, DEMO_NAME, b.length); };
  $("btn-demo").addEventListener("click", loadDemo);
  $("btn-demo-hero").addEventListener("click", loadDemo);
  $("file-input").addEventListener("change", e => { const f = e.target.files?.[0]; if (f) openSource(f, f.name, f.size); });
  const dz = $("dropzone");
  dz.addEventListener("dragover", e => { e.preventDefault(); dz.classList.add("dragover"); });
  dz.addEventListener("dragleave", () => dz.classList.remove("dragover"));
  dz.addEventListener("drop", e => { e.preventDefault(); dz.classList.remove("dragover"); const f = e.dataTransfer.files?.[0]; if (f) openSource(f, f.name, f.size); });
  $("btn-verify").addEventListener("click", async () => {
    if (!state.meta) return;
    const v = await state.meta.view.verifyCrc(state.meta);
    $("verify-pill").className = `pill ${v.ok ? "pill-ok" : "pill-err"}`;
    $("verify-pill").textContent = v.ok ? `CRC32C Valid · 0x${v.computed.toString(16).padStart(8, "0")}` : `CRC32C Mismatch`;
  });
  $("btn-theme").addEventListener("click", () => {
    document.documentElement.setAttribute("data-theme", document.documentElement.getAttribute("data-theme") === "dark" ? "light" : "dark");
  });
  $("trace-form").addEventListener("submit", e => { e.preventDefault(); runTrace(); });
  document.querySelectorAll("[data-preset]").forEach(btn => btn.addEventListener("click", async () => {
    if (!state.meta) return;
    const findCol = name => state.meta.columns.findIndex(c => c.name === name);
    const map = {
      inline: [findCol("o_orderkey"), "42"],
      miss: [findCol("o_orderkey"), "99999999"],
      posting: [findCol("o_clerk"), "Clerk#000000007"],
      omit: [findCol("o_orderpriority"), "1-URGENT"],
    };
    const [ci, key] = map[btn.dataset.preset];
    if (ci >= 0) { $("trace-col").value = String(ci); $("trace-group").value = "0"; $("trace-key").value = key; $("trace-hex").checked = false; await runTrace(); }
  }));
  ["nav-view", "nav-col", "nav-group", "nav-ord"].forEach(id => $(id).addEventListener("change", () => { state.highlightSlot = -1; state.highlightPostOff = -1; renderInspector(); }));
  $("ord-prev").addEventListener("click", () => { const v = Math.max(0, Number($("nav-ord").value) - 1); $("nav-ord").value = String(v); state.highlightSlot = -1; renderInspector(); });
  $("ord-next").addEventListener("click", () => { const mx = Number($("nav-ord").max || 999999); const v = Math.min(mx, Number($("nav-ord").value) + 1); $("nav-ord").value = String(v); state.highlightSlot = -1; renderInspector(); });
  $("sim-k").addEventListener("input", updatePushdownSim);
  $("sim-m").addEventListener("input", updatePushdownSim);
  updatePushdownSim();
});
