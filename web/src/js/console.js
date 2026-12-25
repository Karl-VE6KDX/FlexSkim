// ---------- Console (0.23.0): live waterfall of one slice or IQ stream, drawn from what OctoSkim receives ----------
const CW_SEG = { "160": [1.800, 1.840], "80": [3.500, 3.570], "40": [7.000, 7.045], "30": [10.100, 10.130], "20": [14.000, 14.070],
  "17": [18.068, 18.095], "15": [21.000, 21.070], "12": [24.890, 24.915], "10": [28.000, 28.070], "6": [50.000, 50.100] };
// RTTY sub-bands the RTTY skimmer decodes (rtty.c segments)
const RTTY_SEG = { "160": [1.800, 1.850], "80": [3.570, 3.650], "40": [7.025, 7.100], "30": [10.130, 10.150], "20": [14.0775, 14.150],
  "17": [18.095, 18.110], "15": [21.075, 21.150], "12": [24.910, 24.930], "10": [28.0775, 28.150] };
let rtData = null;
const CX_PALS = {
  ocean: [[0, 4, 10, 22], [.25, 10, 40, 90], [.5, 20, 120, 190], [.7, 80, 210, 240], [.85, 255, 220, 110], [1, 255, 255, 255]],
  classic: [[0, 0, 0, 20], [.2, 0, 0, 140], [.4, 0, 160, 220], [.6, 40, 220, 60], [.8, 255, 230, 0], [1, 255, 40, 20]],
  magma: [[0, 0, 0, 4], [.2, 40, 11, 84], [.4, 101, 21, 110], [.6, 177, 52, 100], [.8, 245, 125, 21], [1, 252, 253, 191]],
  grey: [[0, 5, 6, 8], [1, 255, 255, 255]]
};
let cxView = null, cxSeq = 0, cxGen = -1, cxMeta = null, cxLines = [], cxBusy = false, cxCh = [], cxIq = [], cxNeed = {}, cxNoise = null;
let cxBlackDrag = false; // the Brightness slider is being dragged
let cxLvl = Object.assign({ auto: true, black: -130, range: 45, pal: "ocean", speed: "n" }, JSON.parse(localStorage.getItem("cxLvl") || "{}"));
let cxDrawnBlack = null, cxLut = null, cxLastSide = 0, cxLastNeed = 0;
try { cxView = JSON.parse(localStorage.getItem("cxView") || "null"); } catch (e) { cxView = null; }
const cxVisible = () => !$("tab-console").classList.contains("hidden");

function cxBuildLut() {
  const st = CX_PALS[cxLvl.pal] || CX_PALS.ocean, lut = new Uint8ClampedArray(256 * 4);
  for (let i = 0; i < 256; ++i) {
    const x = i / 255;
    let k = 0;
    while (k < st.length - 2 && x > st[k + 1][0]) k++;
    const a = st[k], b = st[k + 1], f = (x - a[0]) / (b[0] - a[0] || 1);
    for (let c = 0; c < 3; ++c) lut[i * 4 + c] = a[c + 1] + (b[c + 1] - a[c + 1]) * f;
    lut[i * 4 + 3] = 255;
  }
  cxLut = lut;
}
cxBuildLut();
function cxBlack() { return cxLvl.auto && cxNoise !== null ? cxNoise - 3 : cxLvl.black; }
function cxDb(v) { return cxMeta.db_floor + v / cxMeta.db_step; }
function cxKind() { return cxView && cxView.k === "i" ? "iq" : (cxView && cxChFor() && cxChFor().mode !== "WSPR") ? "ft" : "wspr"; }
/// FST4W/FST4 settings of a 630/2200 m slice ({w, fw, f} periods), or null
function cxLfOf(ch) { const k = ch && LF_KEYS[bandOf(ch.dial_mhz)]; return k && cfg ? lfParse(cfg[k]) : null; }
/// The modes a slice runs, for labels: "WSPR+FST4" on a 630/2200 m slice with FST4 on
function cxModes(ch) { const lf = cxLfOf(ch); return lf ? [lf.w && "WSPR", lf.fw && "FST4W", lf.f && "FST4"].filter(Boolean).join("+") : ch.mode; }
function cxChFor() { return cxView && cxView.k === "s" ? cxCh.find(c => c.i === cxView.i) : null; }
function cxIqFor() { return cxView && cxView.k === "i" ? cxIq[cxView.i] : null; }
const cxBandNum = mhz => bandOf(mhz).replace(/m$/, "");

let cxLastTop = -1;
function cxSize() {
  const box = $("cx");
  const top = box.getBoundingClientRect().top + window.scrollY;
  cxLastTop = Math.round(top); // the top this height was measured from: the 1 s check re-fits when it moves
  box.style.height = window.innerWidth > 1000 ? Math.max(520, window.innerHeight - top - 14) + "px" : "";
  let changed = false;
  for (const id of ["cxSpec", "cxWf", "cxOv"]) {
    const c = $(id), w = Math.max(50, Math.round(c.clientWidth)), h = Math.max(50, Math.round(c.clientHeight));
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; changed = true; }
  }
  if (changed) cxRedrawAll();
}
window.addEventListener("resize", () => { if (cxVisible()) cxSize(); });
// Anything above the Console that appears or goes away after load (a notice bar, the getting-started card) moves
// its top; re-fit then so the Console always runs to the bottom of the window.
setInterval(() => {
  if (!cxVisible()) return;
  const t = Math.round($("cx").getBoundingClientRect().top + window.scrollY);
  if (t !== cxLastTop) cxSize();
}, 1000);

function cxRowImage(line) {
  const cols = cxMeta.cols, img = new ImageData(cols, 1), d = img.data, black = cxBlack(), span = cxLvl.range;
  for (let i = 0; i < cols; ++i) {
    const db = cxDb(line.v[i]);
    let x = Math.round((db - black) / span * 255);
    x = x < 0 ? 0 : x > 255 ? 255 : x;
    d[i * 4] = cxLut[x * 4]; d[i * 4 + 1] = cxLut[x * 4 + 1]; d[i * 4 + 2] = cxLut[x * 4 + 2]; d[i * 4 + 3] = 255;
  }
  return img;
}
const cxRowCanvas = document.createElement("canvas");
function cxPaintRow(ctx, line, y, W) {
  if (cxRowCanvas.width !== cxMeta.cols) { cxRowCanvas.width = cxMeta.cols; cxRowCanvas.height = 1; }
  cxRowCanvas.getContext("2d").putImageData(cxRowImage(line), 0, 0);
  ctx.imageSmoothingEnabled = cxMeta.cols < W;
  ctx.drawImage(cxRowCanvas, 0, 0, cxMeta.cols, 1, 0, y, W, 1);
}
function cxRedrawAll() {
  const c = $("cxWf"), ctx = c.getContext("2d");
  ctx.fillStyle = "#06090e"; ctx.fillRect(0, 0, c.width, c.height);
  if (!cxMeta || !cxMeta.cols) { cxDrawSpec(); cxDrawOverlay(); return; }
  for (let y = 0; y < Math.min(cxLines.length, c.height); ++y) cxPaintRow(ctx, cxLines[y], y, c.width);
  cxDrawnBlack = cxBlack();
  cxDrawSpec(); cxDrawOverlay();
}
function cxAddLines(lines) {
  const c = $("cxWf"), ctx = c.getContext("2d"), W = c.width, H = c.height;
  for (const l of lines) {
    cxLines.unshift(l);
    if (cxLvl.auto) {
      const s = Array.from(l.v).sort((a, b) => a - b), p = cxDb(s[Math.floor(s.length * 0.2)]);
      cxNoise = cxNoise === null ? p : cxNoise * 0.95 + p * 0.05;
    }
  }
  if (cxLines.length > 1200) cxLines.length = 1200;
  if (cxLvl.auto && cxDrawnBlack !== null && Math.abs(cxBlack() - cxDrawnBlack) > 4) { cxRedrawAll(); return; }
  const n = Math.min(lines.length, H);
  if (n < H) ctx.drawImage(c, 0, 0, W, H - n, 0, n, W, H - n);
  for (let k = 0; k < n; ++k) cxPaintRow(ctx, cxLines[k], k, W);
  if (cxDrawnBlack === null) cxDrawnBlack = cxBlack();
  cxDrawSpec(); cxDrawOverlay();
}

function cxX(mhz, W) { return (mhz - cxMeta.lo_mhz) / (cxMeta.hi_mhz - cxMeta.lo_mhz) * W; }
function cxNiceStep(spanHz, px) {
  const want = spanHz / Math.max(2, px / 110), steps = [1, 2, 5];
  for (let e = 0; e < 8; ++e) for (const s of steps) if (s * 10 ** e >= want) return s * 10 ** e;
  return 1e7;
}
function cxFmtF(mhz, stepHz) {
  if (cxView && cxView.k === "s") return Math.round((mhz - cxMeta.lo_mhz) * 1e6 + (cxChFor() ? (cxMeta.lo_mhz - cxChFor().dial_mhz) * 1e6 : 0)) + " Hz";
  return mhz.toFixed(stepHz >= 1000 ? 3 : stepHz >= 100 ? 4 : 5);
}
function cxSegments() {
  // shaded parts of an IQ stream: the CW segment and the band's FT8, FT4 and WSPR frequencies
  const q = cxIqFor(); if (!q) return [];
  const out = [], seg = CW_SEG[q.band];
  // a part the stream isn't decoding is labelled "(not decoded)" and drawn fainter
  const has = m => new RegExp("\\b" + m + "\\b").test(q.modes || ""), nm = m => has(m) ? m : m + " (not decoded)";
  if (seg) out.push({ lo: seg[0], hi: seg[1], name: nm("CW"), key: "CW", col: "#4cc9f0", off: !has("CW") });
  const rs = RTTY_SEG[q.band];
  if (rs && (has("RTTY") || modOn("rtty"))) out.push({ lo: rs[0], hi: rs[1], name: nm("RTTY"), key: "RTTY", col: "#ff8fc8", off: !has("RTTY") });
  const b = BANDS.find(x => x[0] === q.band + "m");
  if (b) {
    if (b[2]) out.push({ lo: b[2], hi: b[2] + 0.0032, name: nm("FT8"), key: "FT8", col: "#3fd28a", off: !has("FT8") });
    if (b[3]) out.push({ lo: b[3], hi: b[3] + 0.0032, name: nm("FT4"), key: "FT4", col: "#b49cff", off: !has("FT4") });
    if (b[1]) out.push({ lo: b[1] + 0.0013, hi: b[1] + 0.0017, name: nm("WSPR"), key: "WSPR", col: "#ffd166", off: !has("WSPR") });
  }
  return out;
}
function cxDrawSpec() {
  const c = $("cxSpec"), ctx = c.getContext("2d"), W = c.width, H = c.height;
  ctx.fillStyle = "#0a1018"; ctx.fillRect(0, 0, W, H);
  if (!cxMeta || !cxMeta.cols || !cxLines.length) return;
  const spanHz = (cxMeta.hi_mhz - cxMeta.lo_mhz) * 1e6, step = cxNiceStep(spanHz, W);
  // segments (IQ) / passband (WSPR)
  // Segment names go left to right; one that would run into the name before it (FT8 and FT4 sit 3 kHz apart on
  // 80 m) drops to the next line instead of printing on top of it (VE6KDX 24-Dec).
  const rowEnd = [-1e9, -1e9, -1e9];
  let segRows = 1;
  ctx.font = "600 10.5px system-ui, sans-serif";
  for (const s of cxSegments().sort((a, b) => a.lo - b.lo)) {
    const x0 = cxX(s.lo, W), x1 = cxX(s.hi, W);
    if (x1 < 0 || x0 > W) continue;
    ctx.fillStyle = s.col + (s.off ? "0a" : "18"); ctx.fillRect(x0, 0, Math.max(2, x1 - x0), H);
    const tw = ctx.measureText(s.name).width, tx = Math.max(2, Math.min(x0 + 3, W - tw - 2));
    let r = rowEnd.findIndex(e => tx >= e + 6);
    if (r < 0) r = rowEnd.indexOf(Math.min(...rowEnd));
    rowEnd[r] = tx + tw; segRows = Math.max(segRows, r + 1);
    ctx.fillStyle = s.off ? "#6f7f92" : s.col; ctx.fillText(s.name, tx, 12 + r * 12);
  }
  ctx.strokeStyle = "#1d2938"; ctx.lineWidth = 1; ctx.fillStyle = "#5f6f83"; ctx.font = "10px ui-monospace, Consolas, monospace";
  const base = cxView.k === "s" && cxChFor() ? cxChFor().dial_mhz : 0;
  const firstHz = Math.ceil(((cxMeta.lo_mhz - base) * 1e6) / step) * step;
  for (let hz = firstHz; hz <= (cxMeta.hi_mhz - base) * 1e6; hz += step) {
    const mhz = base + hz / 1e6, x = Math.round(cxX(mhz, W)) + .5;
    ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, H); ctx.stroke();
    ctx.fillText(cxView.k === "s" ? hz + " Hz" : mhz.toFixed(step >= 1000 ? 3 : step >= 100 ? 4 : 5), x + 3, H - 5);
  }
  // average of the newest lines, in dB, scaled from the black level
  const n = Math.min(4, cxLines.length), cols = cxMeta.cols, black = cxBlack(), top = black + cxLvl.range + 15, bot = black - 8;
  ctx.beginPath();
  for (let i = 0; i < cols; ++i) {
    let s = 0;
    for (let k = 0; k < n; ++k) s += cxDb(cxLines[k].v[i]);
    const db = s / n, x = (i + .5) / cols * W, y = H - 16 - (db - bot) / (top - bot) * (H - 22);
    if (i) ctx.lineTo(x, y); else ctx.moveTo(x, y);
  }
  ctx.strokeStyle = "#8be3ff"; ctx.lineWidth = 1.3; ctx.stroke();
  ctx.lineTo(W, H); ctx.lineTo(0, H); ctx.closePath();
  const g = ctx.createLinearGradient(0, 0, 0, H); g.addColorStop(0, "rgba(76,201,240,.35)"); g.addColorStop(1, "rgba(76,201,240,0)");
  ctx.fillStyle = g; ctx.fill();
  // what is being copied right now (CW) at the top
  if (cxView.k === "i" && cwData) {
    const q = cxIqFor(), b = q && (cwData.bands || []).find(x => x.band === q.band);
    const boxes = [];
    for (const sg of b ? b.signals : []) {
      if (!sg.call) continue;
      cxLabel(ctx, cxX(sg.khz / 1000, W), 6 + 12 * segRows, sg.call + (sg.wpm ? " " + sg.wpm : ""), "#ffd166", boxes, W, true);
    }
    // RTTY signals being copied (0.38.0), pink, at their mark frequency
    const rb = q && rtData && (rtData.bands || []).find(x => x.band === q.band);
    for (const sg of rb ? rb.signals : []) if (sg.call && sg.q >= 80) cxLabel(ctx, cxX(sg.khz / 1000, W), 6 + 12 * segRows, sg.call + " RTTY", "#ff8fc8", boxes, W, true);
  }
}
function cxColour(call, text, cq) {
  const me = cfg && cfg.call ? cfg.call.toUpperCase() : "";
  if (me && text && (" " + text + " ").includes(" " + me + " ")) return "#ffd166";
  const nd = cxNeed[call];
  if (nd === "new") return "#ff6b6b";
  if (nd) return "#ffa94d";
  if (cq) return "#3fd28a";
  return "#8be3ff";
}
function cxLabel(ctx, x, y, text, col, boxes, W, pole) {
  ctx.font = "700 11px system-ui, sans-serif";
  const w = ctx.measureText(text).width + 10, h = 15;
  let bx = x + 4;
  if (bx + w > W) bx = x - 4 - w;
  for (let tries = 0; tries < 3; ++tries) {
    if (!boxes.some(b => bx < b[0] + b[2] && bx + w > b[0] && y < b[1] + b[3] && y + h > b[1])) break;
    y += h + 2;
    if (tries === 2) return;
  }
  boxes.push([bx, y, w, h]);
  if (pole) { ctx.strokeStyle = col + "88"; ctx.setLineDash([2, 2]); ctx.beginPath(); ctx.moveTo(x, y + h); ctx.lineTo(x, ctx.canvas.height - 18); ctx.stroke(); ctx.setLineDash([]); }
  ctx.fillStyle = col; ctx.beginPath(); ctx.roundRect ? ctx.roundRect(bx, y, w, h, 3) : ctx.rect(bx, y, w, h); ctx.fill();
  ctx.fillStyle = "#0b1520"; ctx.fillText(text, bx + 5, y + 11.5);
  ctx.fillStyle = col; ctx.fillRect(x - 1.5, y + 5, 3, 5);
}
function cxTags() {
  // decodes placed where (frequency) and when (time) they were on the air
  const out = [], ch = cxChFor(), q = cxIqFor();
  if (ch && ch.mode === "WSPR") {
    // WSPR and FST4W (tagged near the end of its own period), plus FST4 on a 630/2200 m slice
    for (const d of decodes) if (d.slice === ch.letter) {
      const p = d.mode ? +d.mode.split("-")[1] || 120 : 120;
      out.push({ mhz: d.freq, t: d.slot + p - 8, text: d.call, col: cxColour(d.call, "", false) });
    }
    const lf = cxLfOf(ch);
    if (lf && lf.f && ftData) for (const r of ftData.decodes || []) if (r.band === cxBandNum(ch.dial_mhz) && r.mode === "FST4")
      out.push({ mhz: r.mhz, t: r.t + lf.f - 3, text: r.call || r.text.split(" ")[0], col: cxColour(r.call, r.text, r.cq) });
  } else if (ch && ftData) {
    const band = cxBandNum(ch.dial_mhz), len = ch.mode === "FT4" ? 5 : 12.6;
    for (const r of ftData.decodes || []) if (r.band === band && r.mode === ch.mode) out.push({ mhz: r.mhz, t: r.t + len + .5, text: r.call || r.text.split(" ")[0], col: cxColour(r.call, r.text, r.cq) });
  } else if (q) {
    if (cwData) for (const s of cwData.spots || []) if (s.band === q.band) out.push({ mhz: s.khz / 1000, t: s.t, text: s.call + (s.wpm ? " " + s.wpm : ""), col: cxColour(s.call, "", s.cq) });
    if (ftData) for (const r of ftData.decodes || []) if (r.band === q.band) out.push({ mhz: r.mhz, t: r.t + (r.mode === "FT4" ? 5.5 : 13.1), text: r.call || r.text.split(" ")[0], col: cxColour(r.call, r.text, r.cq) });
    for (const d of decodes) if (bandOf(d.dial) === q.band + "m" && !cxCh.some(c => c.letter === d.slice)) out.push({ mhz: d.freq, t: d.slot + 112, text: d.call, col: cxColour(d.call, "", false) });
  }
  return out;
}
function cxDrawOverlay() {
  const c = $("cxOv"), ctx = c.getContext("2d"), W = c.width, H = c.height;
  ctx.clearRect(0, 0, W, H);
  $("cxEmpty").classList.toggle("hidden", !!(cxMeta && cxMeta.on && cxLines.length));
  $("cxEmpty").textContent = !cxView ? (cxCh.length || cxIq.length ? "Pick a slice or IQ stream on the left." : "Nothing running: press Start.")
    : cxView.k === "s" ? "Waiting for audio from this slice…" : "Waiting for IQ from this stream…";
  if (!cxMeta || !cxLines.length) return;
  const t0 = cxLines[0].t, lps = cxMeta.lps || 10, kind = cxKind();
  const yOf = t => (t0 - t) * lps;
  // cycle / slot lines with their start times
  const P = kind === "wspr" ? 120 : kind === "ft" ? (cxChFor().mode === "FT4" ? 7.5 : /^APRS/.test(cxChFor().mode) ? 0 : 15) : 60;
  ctx.font = "10px ui-monospace, Consolas, monospace";
  if (P) for (let t = Math.floor(t0 / P) * P; yOf(t) < H; t -= P) {
    const y = Math.round(yOf(t)) + .5;
    ctx.strokeStyle = "rgba(140,170,200,.35)"; ctx.setLineDash([4, 4]); ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(W, y); ctx.stroke(); ctx.setLineDash([]);
    ctx.fillStyle = "rgba(160,185,210,.8)";
    const s = fmtTime(t, P < 60);
    ctx.fillText(s, W - ctx.measureText(s).width - 5, y - 4);
  }
  const boxes = [];
  for (const g of cxTags().sort((a, b) => b.t - a.t)) {
    const x = cxX(g.mhz, W), y = yOf(g.t);
    if (x < -20 || x > W + 20 || y < -8 || y > H) continue;
    cxLabel(ctx, x, Math.max(1, y), g.text, g.col, boxes, W, false);
  }
}

function cxRenderRail() {
  const sl = state && state.slices ? state.slices : [];
  let h = '<div class="cxRl">SLICES</div>';
  if (!cxCh.length) h += '<div class="cxR2" style="padding:4px">No slices running.</div>';
  for (const c of cxCh) {
    const s = sl.find(x => x.letter === c.letter) || {};
    const on = cxView && cxView.k === "s" && cxView.i === c.i;
    const fill = s.last_fill !== undefined && s.packets ? s.last_fill : null;
    h += `<button class="cxSl${on ? " on" : ""}" data-k="s" data-i="${c.i}"><span class="cxFl">${esc(c.letter)}</span><span class="cxSi"><span class="cxR1"><b>${esc(bandOf(c.dial_mhz))}</b><span class="f">${c.dial_mhz.toFixed(4)}</span><span class="cxMd">${esc(cxModes(c))}</span></span>` +
      `<span class="cxMb"><i style="width:${fill === null ? 0 : Math.min(100, fill)}%"></i></span></span></button>`;
  }
  if (cxIq.length) {
    h += '<div class="cxRl" style="margin-top:6px">IQ STREAMS</div>';
    cxIq.forEach((q, i) => {
      const on = cxView && cxView.k === "i" && cxView.i === i, half = q.rate_set * 0.46 / 1e6;
      h += `<button class="cxSl${on ? " on" : ""}" data-k="i" data-i="${i}"><span class="cxFl iq">IQ</span><span class="cxSi"><span class="cxR1"><b>${esc(q.band)}m</b><span class="f">${(q.centre_mhz - half).toFixed(3)}–${(q.centre_mhz + half).toFixed(3)}</span></span>` +
        `<span class="cxR2"><span>${esc(q.modes || "starting")}${q.ant_radio || q.ant ? " · " + esc((q.ant_radio || q.ant).replace("_", " ")) : ""}</span><span>${q.rate_set / 1000} kHz</span></span></span></button>`;
    });
  }
  const ys = (state && state.yours) || [];
  if (ys.length) {
    h += '<div class="cxRl" style="margin-top:6px">' + (state && state.mflex === 1 ? "SMARTSDR" : "YOURS") + '</div>';
    for (const y of ys)
      h += `<div class="cxSl yourSl" title="${y.kept ? "Kept for you" : "Your slice"}: OctoSkim leaves it alone"><span class="cxFl">${esc(y.letter)}</span><span class="cxSi"><span class="cxR1"><b>${esc(bandOf(+y.mhz) || "")}</b><span class="f">${(+y.mhz).toFixed(4)}</span><span class="cxMd">${esc(y.mode)}</span></span>` +
        `<span class="cxR2"><span>${y.kept ? "kept for you" : "yours"}</span></span></span></div>`;
  }
  $("cxRail").innerHTML = h;
}
$("cxRail").addEventListener("click", e => {
  const b = e.target.closest(".cxSl"); if (!b) return;
  cxSetView({ k: b.dataset.k, i: +b.dataset.i });
});
function cxSetView(v) {
  cxView = v; localStorage.setItem("cxView", JSON.stringify(v));
  cxSeq = 0; cxGen = -1; cxQ = []; cxLines = []; cxNoise = null; cxDrawnBlack = null; cxMeta = null;
  cxRedrawAll(); cxRenderRail(); cxRenderSide(); cxPoll();
}
function cxZoom(lo, hi) { cxSetView(Object.assign({}, cxView, { lo, hi })); }
function cxRenderHead() {
  const ch = cxChFor(), q = cxIqFor(), sl = state && state.slices ? state.slices : [];
  let chips = "";
  if (ch) {
    const s = sl.find(x => x.letter === ch.letter) || {};
    $("cxName").textContent = `Slice ${ch.letter} · ${bandOf(ch.dial_mhz)}`;
    $("cxFreq").textContent = ch.dial_mhz.toFixed(6).replace(/(\d{3})$/, " $1");
    $("cxTag").textContent = [cxModes(ch), s.ant, s.dax ? "DAX audio " + s.dax : ""].filter(Boolean).join(" · ");
    if (ch.mode === "WSPR") {
      const cur = cxView.lo === undefined ? "300" : String(cxView.hi - cxView.lo);
      const lf = cxLfOf(ch);
      chips = [["200", 1400, 1600], ["300", 1350, 1650], ["1000", 1000, 2000]].concat(lf && lf.f ? [["2700", 200, 2900, "FST4 200-2900"]] : []).map(([n, lo, hi, lbl]) =>
        `<button data-lo="${lo}" data-hi="${hi}" class="${cur === n ? "on" : ""}">${lbl || n + " Hz"}</button>`).join("");
    } else if (!/^APRS/.test(ch.mode)) chips = '<span class="lg" style="background:#3fd28a;color:#06231a">CQ</span><span class="lg" style="background:#ff6b6b;color:#2a0808">New one</span><span class="lg" style="background:#ffa94d;color:#2a1500">New band/mode</span><span class="lg" style="background:#ffd166;color:#2a1d00">Calling you</span>';
  } else if (q) {
    const half = q.rate_set * 0.46 / 1e6;
    $("cxName").textContent = `IQ · ${q.band}m`;
    $("cxFreq").textContent = `${(q.centre_mhz - half).toFixed(3)}–${(q.centre_mhz + half).toFixed(3)}`;
    $("cxTag").textContent = [q.rate_set / 1000 + " kHz", q.modes].filter(Boolean).join(" · ");
    const whole = cxView.lo === undefined;
    chips = `<button data-lo="" data-hi="" class="${whole ? "on" : ""}">Whole stream</button>` + cxSegments().map(s => {
      const pad = s.key === "CW" ? 0.001 : s.key === "WSPR" ? 0.0003 : 0.0004;
      const lo = Math.round((s.lo - pad - q.centre_mhz) * 1e6), hi = Math.round((s.hi + pad - q.centre_mhz) * 1e6);
      return `<button data-lo="${lo}" data-hi="${hi}" class="${!whole && cxView.lo === lo ? "on" : ""}">${s.key}</button>`;
    }).join("");
  } else { $("cxName").textContent = "Console"; $("cxFreq").textContent = ""; $("cxTag").textContent = ""; }
  if ($("cxChips").dataset.h !== chips) { $("cxChips").innerHTML = chips; $("cxChips").dataset.h = chips; }
}
$("cxChips").addEventListener("click", e => {
  const b = e.target.closest("button[data-lo]"); if (!b) return;
  if (b.dataset.lo === "") { const v = { k: cxView.k, i: cxView.i }; cxSetView(v); } else cxZoom(+b.dataset.lo, +b.dataset.hi);
});
// Click the waterfall of a whole IQ stream to zoom on that spot (12 kHz); click again for the whole stream.
for (const id of ["cxOv", "cxSpec"]) $(id).addEventListener("click", e => {
  const q = cxIqFor(); if (!q || !cxMeta) return;
  if (cxView.lo !== undefined) { cxSetView({ k: cxView.k, i: cxView.i }); return; }
  const r = e.target.getBoundingClientRect(), mhz = cxMeta.lo_mhz + (e.clientX - r.left) / r.width * (cxMeta.hi_mhz - cxMeta.lo_mhz);
  const off = Math.round((mhz - q.centre_mhz) * 1e6);
  cxZoom(off - 6000, off + 6000);
});

let cxAprs = {}, cxAprsAt = 0;
async function cxAprsFetch() { // at most every 5 s while the Console shows the APRS slice
  if (Date.now() - cxAprsAt < 5000) return;
  cxAprsAt = Date.now();
  try { const r = await fetch("/api/aprs?seq=0"); if (r.ok) { cxAprs = await r.json(); cxRenderSide(); } } catch (e) { }
}
function cxRenderSide() {
  const ch = cxChFor(), q = cxIqFor(), now = Date.now() / 1000 + skew, sl = state && state.slices ? state.slices : [];
  let th = "", rows = "", title = "Decodes", sub = "", stats = [];
  if (ch && /^APRS/.test(ch.mode)) { // an APRS slice (2 m, or HF since 0.30.0): its last packets
    cxAprsFetch();
    const hf = ch.mode === "APRS HF", mine = p => hf ? p.band && p.band !== "2m" : !p.band || p.band === "2m";
    const pk = (cxAprs.packets || []).filter(mine).slice(-60).reverse();
    title = `${hf ? "HF APRS" : "APRS"}, ${ch.dial_mhz.toFixed(hf ? 4 : 3)} MHz`; sub = "packets, newest first";
    th = `<tr><th>${tzLabel()}</th><th>From</th><th>Packet</th></tr>`;
    rows = pk.map(p => `<tr><td>${fmtTime(p.t, true)}</td><td>${esc(p.src)}</td><td class="m">${esc(p.raw.slice(p.raw.indexOf(":") + 1))}</td></tr>`).join("");
    const hour = (cxAprs.packets || []).filter(p => p.t > now - 3600 && mine(p)), lvl = hf ? (cxAprs.hf || {}).level_db : cxAprs.level_db;
    stats = [["Packets, last hour", hour.length], ["Stations heard", (cxAprs.stations || []).filter(mine).length], ["Audio level", lvl !== undefined && lvl > -150 ? lvl.toFixed(0) + " dBFS" : "–"]];
  } else if (ch && ch.mode === "WSPR") {
    const mine = decodes.filter(d => d.slice === ch.letter).slice(-200).reverse();
    const lf = cxLfOf(ch);
    title = [(!lf || lf.w) && "WSPR", lf && lf.fw && "FST4W", lf && lf.f && "FST4"].filter(Boolean).join(" + ") + `, ${bandOf(ch.dial_mhz)}`; sub = "newest first";
    th = `<tr><th>${tzLabel()}</th><th>Call</th><th>Grid</th><th class="n">dB</th><th class="n">km</th></tr>`;
    rows = mine.slice(0, 60).map(d => `<tr><td>${hhmm(d.slot)}</td><td class="c" style="color:${cxColour(d.call, "", false)}">${esc(d.call)}</td><td>${esc(d.grid || "")}</td><td class="n">${d.snr}</td><td class="n">${d.km === null || d.km === undefined ? "" : d.km.toLocaleString()}</td></tr>`).join("");
    if (lf && lf.f && ftData) { // FST4 QSO messages on the same slice
      const f4 = (ftData.decodes || []).filter(r => r.band === cxBandNum(ch.dial_mhz) && r.mode === "FST4").slice(0, 40);
      if (f4.length) rows = `<tr><td colspan="5" class="sec">FST4-${lf.f}</td></tr>` + f4.map(r => `<tr class="${r.cq ? "cq" : ""}"><td>${hhmm(r.t)}</td><td colspan="3" class="m" style="color:${cxColour(r.call, r.text, r.cq)}">${esc(r.text)}</td><td class="n">${r.snr}</td></tr>`).join("") +
        (rows ? `<tr><td colspan="5" class="sec">${lf.w && lf.fw ? "WSPR and FST4W" : lf.fw ? "FST4W" : "WSPR"}</td></tr>` + rows : "");
    }
    const hour = mine.filter(d => d.slot > now - 3600), s = sl.find(x => x.letter === ch.letter) || {};
    const far = hour.reduce((m, d) => d.km > (m ? m.km : -1) ? d : m, null);
    stats = [["This slot", s.last_slot ? s.last_decodes : "–"], ["Last hour", hour.length], ["Furthest, last hour", far ? far.km.toLocaleString() + " km" : "–"], ["Audio, last slot", s.last_slot ? (s.last_fill ?? 0).toFixed(0) + "%" : "–"]];
  } else if (ch) {
    const band = cxBandNum(ch.dial_mhz), list = ftData ? (ftData.decodes || []).filter(r => r.band === band && r.mode === ch.mode) : [];
    const last = list.length ? Math.max(...list.map(r => r.t)) : 0, cyc = list.filter(r => r.t === last);
    title = `${ch.mode}, ${bandOf(ch.dial_mhz)}`; sub = last ? "cycle " + fmtTime(last, true) : "";
    th = '<tr><th class="n">dB</th><th class="n">Hz</th><th>Message</th></tr>';
    rows = list.slice(0, 80).map(r => {
      const col = cxColour(r.call, r.text, r.cq), cls = col === "#ff6b6b" ? "nw" : col === "#ffd166" ? "me" : r.cq ? "cq" : "";
      return `<tr class="${cls}"><td class="n">${r.snr}</td><td class="n">${Math.round((r.mhz - ch.dial_mhz) * 1e6)}</td><td class="m">${esc(r.text)}</td></tr>`;
    }).join("");
    const h = ftData && (ftData.hist || []).find(x => x.band === band && x.mode === ch.mode), s = sl.find(x => x.letter === ch.letter) || {};
    stats = [["This cycle", cyc.length], ["Last hour", h ? h.decodes_hour : "–"], ["Stations, last hour", h ? h.calls_hour : "–"], ["Audio", s.packets ? (s.last_fill ?? 0).toFixed(0) + "%" : "–"]];
  } else if (q && !/\bCW\b/.test(q.modes || "")) {
    // An IQ stream that isn't skimming CW: list what it does decode (FT8/FT4 and WSPR inside its range).
    const half = (q.rate_set || 48000) / 2e6 * 0.92, lo = q.centre_mhz - half, hi = q.centre_mhz + half;
    const ft = ftData ? (ftData.decodes || []).filter(r => r.band === q.band && r.mhz >= lo && r.mhz <= hi) : [];
    const ws = decodes.filter(d => d.freq >= lo && d.freq <= hi && !(cxCh || []).some(c => c.letter === d.slice)).slice(-100);
    const all = ft.map(r => ({ t: r.t, mode: r.mode, call: r.call }))
      .concat(ws.map(d => ({ t: d.slot, mode: "WSPR", call: d.call })));
    // Laid out like a WSPR slice: a section per FT mode (time, message, dB), then WSPR (call, grid, dB, km).
    title = `${q.modes || "Decodes"}, ${q.band}m`; sub = "newest first";
    th = `<tr><th>${tzLabel()}</th><th>Call</th><th>Grid</th><th class="n">dB</th><th class="n">km</th></tr>`;
    const ftModes = [...new Set(ft.map(r => r.mode))].sort();
    rows = ftModes.map(m => `<tr><td colspan="5" class="sec">${esc(m)}</td></tr>` + ft.filter(r => r.mode === m).sort((x, y) => y.t - x.t).slice(0, 40).map(r =>
      `<tr class="${r.cq ? "cq" : ""}"><td>${hhmm(r.t)}</td><td colspan="3" class="m" style="color:${cxColour(r.call, r.text, r.cq)}">${esc(r.text)}</td><td class="n">${r.snr}</td></tr>`).join("")).join("");
    if (ws.length) rows += (rows ? '<tr><td colspan="5" class="sec">WSPR</td></tr>' : "") + ws.slice().reverse().slice(0, 60).map(d =>
      `<tr><td>${hhmm(d.slot)}</td><td class="c" style="color:${cxColour(d.call, "", false)}">${esc(d.call)}</td><td>${esc(d.grid || "")}</td><td class="n">${d.snr}</td><td class="n">${d.km === null || d.km === undefined ? "" : d.km.toLocaleString()}</td></tr>`).join("");
    const hour = all.filter(r => r.t > now - 3600), calls = new Set(hour.map(r => r.call).filter(Boolean));
    stats = [["Decodes, last hour", hour.length], ["Stations, last hour", calls.size], ["WSPR, last hour", hour.filter(r => r.mode === "WSPR").length], ["IQ lost, per min", q.lost_per_min ?? "–"]];
  } else if (q) {
    const spots = cwData ? (cwData.spots || []).filter(s => s.band === q.band) : [], b = cwData && (cwData.bands || []).find(x => x.band === q.band);
    title = `CW skimmer, ${q.band}m`; sub = "spots, newest first";
    th = `<tr><th>${tzLabel()}</th><th>Call</th><th class="n">kHz</th><th class="n">WPM</th><th></th></tr>`;
    rows = spots.slice(0, 80).map(s => `<tr class="${cxColour(s.call, "", false) === "#ff6b6b" ? "nw" : ""}"><td>${hhmm(s.t)}</td><td class="c" style="color:${cxColour(s.call, "", s.cq)}">${esc(s.call)}</td><td class="n">${s.khz.toFixed(1)}</td><td class="n">${s.wpm || ""}</td><td>${s.cq ? "CQ" : ""}</td></tr>`).join("");
    const hour = spots.filter(s => s.t > now - 3600), fast = hour.reduce((m, s) => (s.wpm || 0) > (m ? m.wpm : 0) ? s : m, null);
    stats = [["CW spots, last hour", hour.length], ["Being copied now", b ? b.signals.filter(g => g.call).length : "–"], ["Fastest, last hour", fast ? fast.wpm + " WPM " + fast.call : "–"], ["IQ lost, per min", q.lost_per_min ?? "–"]];
  }
  $("cxListT").textContent = title; $("cxListS").textContent = sub; $("cxTh").innerHTML = th;
  $("cxRows").innerHTML = rows || `<tr><td colspan="5" style="color:#6f7f92;font-family:inherit;white-space:normal">${cxView ? "Nothing decoded here yet." : ""}</td></tr>`;
  $("cxStats").innerHTML = stats.map(([k, v]) => `<div class="cxSt"><span>${esc(k)}</span><b>${esc(String(v))}</b></div>`).join("");
  const m = cxMeta;
  $("cxMeters").innerHTML = m && m.on ? `<div>Waterfall <b>${m.lps} lines/s</b> · FFT <b>${m.fft}</b> · <b>${m.bin_hz < 10 ? m.bin_hz.toFixed(2) : Math.round(m.bin_hz)} Hz</b> per bin</div>` +
    `<div>Noise <b>${cxNoise === null ? "–" : cxNoise.toFixed(0) + " dB"}</b> · black level <b>${cxBlack().toFixed(0)} dB</b></div>` +
    (state && state.upload && state.upload.enabled ? `<div>WSPRnet <b>${state.upload.sent.toLocaleString()}</b> sent</div>` : "") +
    (state && state.psk && state.psk.enabled ? `<div>PSKReporter <b>${(state.psk.sent || 0).toLocaleString()}</b> sent</div>` : "") : "<div>Waterfall off</div>";
  if (cxLvl.auto) cxShowBlack(); // the slider follows the Auto black level
  cxRenderHead();
}

async function cxPoll() {
  if (cxBusy || !cxVisible()) return;
  cxBusy = true;
  try {
    const v = cxView, p = new URLSearchParams({ since: cxSeq, sp: cxLvl.speed || "n" });
    if (v) { p.set("k", v.k); p.set("i", v.i); if (v.lo !== undefined) { p.set("lo", v.lo); p.set("hi", v.hi); } }
    const r = await (await fetch("/api/wf?" + p)).json();
    if (v !== cxView) return; // the view changed while this was on its way
    const chKey = JSON.stringify(r.ch) + JSON.stringify((r.iq || []).map(q => [q.band, q.centre_mhz, q.rate_set, q.modes]));
    cxCh = r.ch || []; cxIq = r.iq || [];
    if ($("cxRail").dataset.k !== chKey) { $("cxRail").dataset.k = chKey; cxRenderRail(); }
    const valid = v && (v.k === "s" ? cxCh.some(c => c.i === v.i) : v.i < cxIq.length);
    if (!valid) {
      const nv = cxCh.length ? { k: "s", i: cxCh[0].i } : cxIq.length ? { k: "i", i: 0 } : null;
      if (nv && JSON.stringify(nv) !== JSON.stringify(v)) { cxBusy = false; cxSetView(nv); return; }
    }
    const w = r.wf;
    if (w.gen !== cxGen) { cxGen = w.gen; cxQ = []; cxLines = []; cxNoise = null; cxDrawnBlack = null; cxMeta = w; cxRedrawAll(); }
    cxMeta = w;
    const lines = [];
    for (const [seq, t, b64] of w.lines || []) {
      const s = atob(b64), a = new Uint8Array(s.length);
      for (let i = 0; i < s.length; ++i) a[i] = s.charCodeAt(i);
      lines.push({ seq, t, v: a });
      cxSeq = seq;
    }
    if (w.seq < cxSeq) cxSeq = w.seq;
    if (lines.length) cxQueue(lines); else if (!cxQ.length) cxDrawOverlay();
  } catch (e) { } finally { cxBusy = false; }
  const now = Date.now();
  if (now - cxLastSide > 2500) {
    cxLastSide = now;
    const k = cxKind();
    const lfq = cxLfOf(cxChFor());
    if (k !== "wspr" || (lfq && lfq.f)) pollFt(); // FST4 messages of a 630/2200 m slice come with the FT8/FT4 data
    if (k === "iq") { try { const r = await fetch("/api/cw"); if (r.ok) cwData = (await r.json()).cw; } catch (e) { } }
    if (k === "iq" && modOn("rtty")) { try { const r = await fetch("/api/rtty"); if (r.ok) rtData = (await r.json()).rtty; } catch (e) { } }
    cxRenderSide();
  }
  if (now - cxLastNeed > 20000) {
    cxLastNeed = now;
    try {
      const d = await (await fetch("/api/spots?age=30&limit=2000&src=here")).json();
      const m = {};
      for (const s of d.spots || []) if (s.need) m[s.call] = m[s.call] === "new" ? "new" : s.need;
      cxNeed = m;
    } catch (e) { }
  }
}
// Smooth play-out: lines arrive in batches every quarter second; hold them in a short queue and paint them one at a
// time at the waterfall's line rate. The queue depth starts at 0.3 s and grows (to 1.5 s) only when batches arrive
// late (Wi-Fi), shrinking back after 30 s without a gap. If the queue gets far behind (tab hidden), it catches up.
let cxQ = [], cxCredit = 0, cxDepth = 0.3, cxLastT = 0, cxLastUnder = 0, cxStarved = false, cxLastPaint = 0;
function cxQueue(lines) {
  cxQ.push(...lines);
  const lps = (cxMeta && cxMeta.lps) || 8;
  if (cxQ.length > lps * (cxDepth + 3)) { cxAddLines(cxQ.splice(0, cxQ.length - Math.ceil(lps * cxDepth))); cxCredit = 0; }
}
function cxPlay(ts) {
  requestAnimationFrame(cxPlay);
  const dt = cxLastT ? Math.min(0.25, (ts - cxLastT) / 1000) : 0;
  cxLastT = ts;
  if (!cxQ.length) {
    cxCredit += dt * ((cxMeta && cxMeta.lps) || 8);
    if (!cxStarved && cxCredit > 1.3 && ts - cxLastPaint < 3000) { // a line is overdue: batches are arriving late
      cxStarved = true;
      cxDepth = Math.min(1.5, cxDepth + 0.15);
      cxLastUnder = ts;
    }
    cxCredit = Math.min(cxCredit, 1);
    cxGlide(ts - cxLastPaint < 3000 ? cxCredit : 0); // keep sliding toward the line that is due
    return;
  }
  const lps = (cxMeta && cxMeta.lps) || 8, target = Math.max(1, lps * cxDepth);
  if (cxStarved && cxQ.length < target) return; // refill to the target depth before playing again
  cxStarved = false;
  if (ts - cxLastUnder > 30000 && cxDepth > 0.3) { cxDepth = Math.max(0.3, cxDepth - 0.05); cxLastUnder = ts; }
  const adj = Math.max(0.6, Math.min(1.6, 1 + 0.5 * (cxQ.length - target) / target)); // drift toward the target
  cxCredit += dt * lps * adj;
  const n = Math.min(cxQ.length, Math.floor(cxCredit));
  if (n > 0) { cxCredit -= n; cxLastPaint = ts; cxAddLines(cxQ.splice(0, n)); }
  cxGlide(Math.min(1, cxCredit));
}
// Between lines, slide the waterfall down by the fraction of a line that has passed, so slow waterfalls (WSPR slices
// at 1-4 lines/s) glide instead of stepping a pixel at a time. When the next line is painted the picture moves down
// one pixel and the slide resets to 0, so nothing jumps.
let cxGlideY = -1;
function cxGlide(f) {
  const lps = (cxMeta && cxMeta.lps) || 8, y = lps >= 10 ? 0 : Math.round(f * 20) / 20;
  if (y === cxGlideY) return;
  cxGlideY = y;
  $("cxWf").style.transform = $("cxOv").style.transform = y ? `translateY(${y}px)` : "";
}
requestAnimationFrame(cxPlay);

function cxLoop() { cxPoll().finally(() => setTimeout(cxLoop, cxVisible() ? 250 : 1000)); }

function cxCtlInit() {
  $("cxSpeed").value = cxLvl.speed || "n";
  $("cxAuto").checked = cxLvl.auto; $("cxRange").value = cxLvl.range; $("cxPal").value = cxLvl.pal;
  cxShowBlack();
  $("cxStart").checked = localStorage.getItem("startPage") === "console";
}
// Brightness slider: right = brighter = lower black level (slider value = -black dB). It always works: moving it
// switches Auto level off (0.24.1 disabled it while Auto was on, so it looked stuck). With Auto on it follows the noise.
function cxShowBlack() { if (!cxBlackDrag) $("cxBlack").value = -Math.round(cxBlack()); }
function cxCtlChange(e) {
  const id = e && e.target ? e.target.id : "";
  if (id === "cxAuto") {
    cxLvl.auto = $("cxAuto").checked;
    if (!cxLvl.auto && cxNoise !== null) cxLvl.black = Math.round(cxNoise - 3); // start manual where Auto was
  } else if (id === "cxBlack") {
    cxLvl.auto = false; $("cxAuto").checked = false;
    cxLvl.black = -(+$("cxBlack").value);
  }
  cxLvl.range = +$("cxRange").value; cxLvl.pal = $("cxPal").value;
  localStorage.setItem("cxLvl", JSON.stringify(cxLvl));
  cxBuildLut(); cxCtlInit(); cxRedrawAll();
}
for (const id of ["cxAuto", "cxBlack", "cxRange", "cxPal"]) $(id).addEventListener("input", cxCtlChange);
$("cxAuto").addEventListener("change", cxCtlChange);
$("cxBlack").addEventListener("pointerdown", () => { cxBlackDrag = true; });
window.addEventListener("pointerup", () => { cxBlackDrag = false; });
$("cxSpeed").addEventListener("change", () => {
  cxLvl.speed = $("cxSpeed").value; localStorage.setItem("cxLvl", JSON.stringify(cxLvl));
  if (cxView) cxSetView(cxView); // new line rate: start the waterfall again
});
$("cxStart").addEventListener("change", () => { localStorage.setItem("startPage", $("cxStart").checked ? "console" : "wspr"); if ($("startPage")) $("startPage").value = localStorage.getItem("startPage"); });
cxCtlInit();
$("startPage").value = localStorage.getItem("startPage") === "console" ? "console" : "wspr";
$("startPage").addEventListener("change", () => { localStorage.setItem("startPage", $("startPage").value); cxCtlInit(); });

// Times in lists: UTC or local (0.30.0), kept by this browser.
$("timeZone").value = tzLocal ? "local" : "utc";
$("timeZone").addEventListener("change", () => {
  tzLocal = $("timeZone").value === "local";
  localStorage.setItem("timeZone", tzLocal ? "local" : "utc");
  tzApply();
  for (const f of [typeof renderTable === "function" && renderTable, typeof renderCards === "function" && renderCards, typeof renderCw === "function" && renderCw,
    typeof renderFt === "function" && renderFt, typeof renderFtCards === "function" && renderFtCards, typeof renderSpots === "function" && renderSpots,
    typeof renderAlInline === "function" && renderAlInline, typeof apPackets === "function" && apPackets])
    if (f) try { f(); } catch (e) { /* that page has not loaded its data yet */ }
  toast(`Times now in ${tzLocal ? "your local time" : "UTC"}`);
});
tzApply();
