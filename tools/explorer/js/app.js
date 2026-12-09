import { FidxFileView, u64 } from "./core.js";
import { DEMO_NAME, demoBytes } from "./demo.js";

const $ = id => document.getElementById(id);
let state = { meta: null, hexBytes: new Uint8Array(0), hexBase: 0 };

const VIEW_DOCS = {
  header: "<strong>Header (64 B) + Section Directory (S × 24 B):</strong> Self-describing container with fast EOF Parquet footer identity (&lt;1 ms) and single trailing HW CRC32C.",
  columns: "<strong>Columns Catalog (Section 2):</strong> Sorted lexicographically. Each group stores two 64-bit Ribbon descriptors: <code>RIBBON1</code> (15-bit bit-sliced <code>fp9|blk6</code>) and <code>RIBBON2</code> (64-bit bit-sliced <code>fp2|mask62</code>). <em>Click any column row to inspect its RIBBON1 blocks.</em>",
  fuse1: "<strong>Primary 64-Bit Ribbon (<code>RIBBON1</code>, 1-OS-page contiguous):</strong> Reads 1 contiguous 240-byte window (4× fewer cold page faults than 4-wise Fuse) and computes 15 branchless <code>POPCNT</code> parities. Bits 6..14 = <code>fp9</code> (0.195% FPR); bits 0..5 = exact block <code>0..61</code> (98.4% RG skip!), <code>62</code> = hot, <code>63</code> = <code>RIBBON2</code>.",
  fuse2: "<strong>Secondary Exact 62-Block Ribbon (<code>RIBBON2</code>, u64):</strong> 1-OS-page contiguous 64-bit Ribbon storing <code>(fp2 &lt;&lt; 62) | mask62</code> — exact 1/62 RG block precision (~4.8k rows/block)!",
  pagemap: "<strong>Embedded Parquet PAGE_MAP (Section 6):</strong> Stored inside the same SSD-cached <code>.fidx</code> file so selective Parquet reads know exact page byte offsets in &lt;0.1 ms.",
};

function fmtBytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MiB`;
}

function renderHex(bytes, baseOff, hiStart = -1, hiEnd = -1) {
  state.hexBytes = bytes; state.hexBase = baseOff;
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

async function jumpTo(view, colIdx = null, grpIdx = null) {
  $("nav-view").value = view;
  if (colIdx !== null) $("nav-col").value = String(colIdx);
  if (grpIdx !== null) $("nav-group").value = String(grpIdx);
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
    const kpis = [
      ["Format", `FIDX v${meta.version} (Dual Fuse)`],
      ["File Size", fmtBytes(meta.size)],
      ["Columns", meta.colCount],
      ["Row Groups", `${meta.groupCount} (${totalRows.toLocaleString()} rows)`],
      ["Granularity", "62 Blocks / RG (98.4% skip)"],
      ["Bytes / Col-Row", `${(meta.size / Math.max(1, totalRows * meta.colCount)).toFixed(2)} B`],
    ];
    $("kpi-grid").innerHTML = kpis.map(([l, v]) =>
      `<div class="kpi"><div class="kpi-label">${l}</div><div class="kpi-val">${v}</div></div>`
    ).join("");

    const segs = [
      { label: "HDR", color: "#6366f1", size: 64 + meta.secCount * 24, view: "header" },
      ...meta.sections.map(s => ({
        label: s.meta.name, color: s.meta.color, size: s.size,
        view: s.type === 2 ? "columns" : s.type === 3 ? "fuse1" : s.type === 4 ? "fuse2" : s.type === 6 ? "pagemap" : "header",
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
    $("trace-col").innerHTML = colOpts; $("trace-group").innerHTML = grpOpts;
    $("nav-col").innerHTML = colOpts; $("nav-group").innerHTML = grpOpts;

    const isDemo = meta.columns.some(c => c.name === "o_orderkey") && meta.columns.some(c => c.name === "o_clerk");
    $("trace-presets").hidden = !isDemo;
    if (isDemo) {
      $("trace-col").value = String(meta.columns.findIndex(c => c.name === "o_orderkey"));
      $("trace-key").value = "42";
      await runTrace();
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
  const needsCol = view === "fuse1" || view === "fuse2";
  $("nav-col").hidden = !needsCol;
  $("nav-group").hidden = !needsCol;
  $("ord-stepper").hidden = true;

  const colIdx = Number($("nav-col").value || 0);
  const grpIdx = Number($("nav-group").value || 0);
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
      const target = s.type === 2 ? "columns" : s.type === 3 ? "fuse1" : s.type === 4 ? "fuse2" : s.type === 6 ? "pagemap" : "header";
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
    let html = `<table class="kv-table"><thead><tr><th>Column (click)</th><th>Pipeline</th><th>FUSE1</th><th>FUSE2</th><th>Total</th></tr></thead><tbody>`;
    for (const c of meta.columns) {
      html += `<tr class="kv-row" data-col-jump="${c.index}"><td class="mono"><b>${c.name}</b></td><td class="mono">${c.pipelineText}</td><td class="mono">${fmtBytes(c.colF1)}</td><td class="mono">${fmtBytes(c.colF2)}</td><td class="mono"><b>${fmtBytes(c.colF1 + c.colF2)}</b></td></tr>`;
    }
    html += `</tbody></table>`;
    pane.innerHTML = html;
    pane.querySelectorAll("[data-col-jump]").forEach(r => r.addEventListener("click", () => jumpTo("fuse1", Number(r.dataset.colJump), 0)));
    return;
  }

  const col = meta.columns[colIdx], gv = col.groups[grpIdx];
  if (view === "fuse1" || view === "fuse2") {
    const isF1 = view === "fuse1";
    const desc = isF1 ? gv.f1 : gv.f2;
    const off = isF1 ? gv.f1Off : gv.f2Off;
    const bytesLen = isF1 ? gv.b1 : gv.b2;
    $("inspect-heading").textContent = `${isF1 ? "RIBBON1 (64b 15-bit fp9|blk6)" : "RIBBON2 (64b u64 exact 62-block mask)"} · ${col.name} · Group ${grpIdx}`;
    if (!desc.nblocks) { pane.innerHTML = `<p class="muted">0 bytes in ${isF1 ? "RIBBON1" : "RIBBON2"} for this group${!isF1 ? " (all keys are single-block or hot!)" : ""}.</p>`; renderHex(new Uint8Array(0), 0); return; }
    const slice = await meta.view.read(off, Math.min(bytesLen, 512));
    renderHex(slice, off);
    let cells = "";
    const showWords = Math.min(24, Math.floor(slice.length / 8));
    for (let i = 0; i < showWords; i++) {
      const v = u64(slice, i * 8);
      cells += `<div class="slot-box" data-hi="${i * 8}:${i * 8 + 8}"><div class="muted">w#${i}</div><div>0x${v.toString(16).padStart(16, "0")}</div></div>`;
    }
    pane.innerHTML = `<div class="muted">64-Row Ribbon Blocks: <b>${desc.nblocks} (+1 guard)</b> (${(desc.nblocks * 64).toLocaleString()} rows × ${desc.rBits} bit-planes, blk_bits=${gv.blkBits} = <b>${fmtBytes(bytesLen)}</b>) · Seed: <code>${desc.seed}</code></div><div class="bucket-grid">${cells}</div>`;
    bindHighlights(pane);
    return;
  }

  if (view === "pagemap") {
    $("inspect-heading").textContent = "Embedded Parquet PAGE_MAP (Section 6)";
    const sec = meta.byType.get(6);
    if (!sec || !sec.size) { pane.innerHTML = `<p class="muted">No embedded PAGE_MAP section.</p>`; renderHex(new Uint8Array(0), 0); return; }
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
  cards.push(`<div class="step-card"><div class="step-title">1 · XXH3-64 Hash</div><div class="step-main">${res.hashHex}</div><div class="step-sub">fp9 = 0x${res.fp9.toString(16).padStart(3, "0")} (0.195% FPR) · fp2 = ${res.fp2}</div></div>`);
  if (res.fuse1) {
    const f = res.fuse1;
    cards.push(`<div class="step-card clickable ${f.match ? "hit" : "miss"}" id="trace-f1"><div class="step-title">2 · RIBBON1 1-OS-Page 15-bit →</div><div class="step-main">${f.match ? `fp9 MATCH · blk6 = ${f.blk6}` : "DEFINITE MISS"}</div><div class="step-sub">row=${f.start} (blk ${f.block}) · val=0x${f.val.toString(16).padStart(4, "0")}</div></div>`);
  }
  if (res.fuse2) {
    const f2 = res.fuse2;
    cards.push(`<div class="step-card clickable ${f2.match ? "hit" : "miss"}" id="trace-f2"><div class="step-title">3 · RIBBON2 Exact 62-Block u64 →</div><div class="step-main">${f2.match ? `0x${f2.mask62.toString(16).padStart(16, "0")}` : "RIBBON2 FP2 MISS"}</div><div class="step-sub">row=${f2.start} (blk ${f2.block}) · exact 1/62 RG blocks!</div></div>`);
  }
  const skipPct = res.groupRows ? ((res.groupRows - res.selectedRows) / res.groupRows * 100).toFixed(1) : "100.0";
  const rangeStr = res.ranges.slice(0, 6).map(([s, e]) => `[${s}, ${e})`).join(", ") + (res.ranges.length > 6 ? "…" : "");
  cards.push(`<div class="step-card ${res.selectedRows ? "hit" : "miss"}"><div class="step-title">Result · ${res.outcome} (${res.exactPages ? "exact-page BUCKETS" : "uniform 62-block"})</div><div class="step-main">${res.selectedRows.toLocaleString()} / ${res.groupRows.toLocaleString()} rows (${skipPct}% RG skipped)</div><div class="step-sub">${res.ranges.length ? `Ranges: ${rangeStr}` : "Entire row group skipped (0 Parquet I/O)!"}</div></div>`);
  $("trace-out").innerHTML = cards.join("");
  $("trace-f1")?.addEventListener("click", () => jumpTo("fuse1", colIdx, grpIdx));
  $("trace-f2")?.addEventListener("click", () => jumpTo("fuse2", colIdx, grpIdx));
}

function updatePushdownSim() {
  const N = 65536, K = Number($("sim-k").value), M = Number($("sim-m").value);
  const p = K / N, hitFrac = 1 - Math.pow(1 - p, N / M), estPages = Math.min(M, Math.round(hitFrac * M));
  const push = K * 100 <= M * 69;
  $("sim-k-val").textContent = String(K); $("sim-pct").textContent = `${(p * 100).toFixed(3)}%`; $("sim-m-val").textContent = String(M);
  $("sim-verdict").className = `pill ${push ? "pill-ok" : "pill-err"}`;
  $("sim-verdict").textContent = push ? `PUSH DOWN (${(1 / Math.max(0.01, hitFrac)).toFixed(1)}× I/O reduction)` : "FALL BACK TO SEQUENTIAL SCAN";
  $("sim-out").innerHTML = `Pages touched: <b>${estPages} / ${M} (${(hitFrac * 100).toFixed(1)}%)</b><br>1/1000 rule: ${K * 1000 <= N ? "<span style='color:var(--green)'>PASS</span>" : "<span style='color:var(--rose)'>SKIP</span>"} · Bernoulli M: ${push ? "<span style='color:var(--green)'>PUSH</span>" : "<span style='color:var(--rose)'>SCAN</span>"}`;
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
    const map = { inline: [findCol("o_orderkey"), "42"], miss: [findCol("o_orderkey"), "99999999"], posting: [findCol("o_clerk"), "Clerk#000000007"], omit: [findCol("o_orderpriority"), "1-URGENT"] };
    const [ci, key] = map[btn.dataset.preset];
    if (ci >= 0) { $("trace-col").value = String(ci); $("trace-group").value = "0"; $("trace-key").value = key; $("trace-hex").checked = false; await runTrace(); }
  }));
  ["nav-view", "nav-col", "nav-group"].forEach(id => $(id).addEventListener("change", renderInspector));
  $("sim-k").addEventListener("input", updatePushdownSim);
  $("sim-m").addEventListener("input", updatePushdownSim);
  updatePushdownSim();
});
