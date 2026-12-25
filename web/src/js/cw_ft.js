// ---------- CW skimmer ----------
let cwData = null;
async function pollCw() {
  try { const r = await fetch("/api/cw"); if (r.ok) { cwData = (await r.json()).cw; renderCw(); } } catch (e) { }
}
function renderCw() {
  const d = cwData; if (!d) return;
  const bands = [...new Set([...(d.bands || []).map(b => b.band), ...(d.spots || []).map(s => s.band)])];
  const sel = $("cwBand"), cur = sel.value;
  const want = ["", ...bands].join(",");
  if (sel.dataset.opts !== want) {
    sel.innerHTML = '<option value="">All bands</option>' + bands.map(b => `<option value="${esc(b)}">${esc(b)} m</option>`).join("");
    sel.value = bands.includes(cur) ? cur : ""; sel.dataset.opts = want;
  }
  const fb = sel.value, fc = $("cwCall").value.trim().toUpperCase(), cq = $("cwCq").checked;
  let info;
  if (!d.ready) info = "CW decoder off: " + (d.error || "not started");
  else if (!(d.bands || []).length) info = "CW decoder ready. Tick bands in Settings > CW skimmer to start skimming.";
  else info = (d.bands || []).map(b => `${b.band} m: ${b.signals.length} signals, ${b.decode_ms} ms` + (b.dropped ? `, ${b.dropped} samples dropped` : "")).join(" · ");
  const sc = d.scp;
  if (sc) info += " · " + (!sc.on ? "known-calls list off" : sc.calls ? `${sc.calls.toLocaleString()} known calls (${sc.date})` : "known-calls list: " + sc.status);
  $("cwInfo").textContent = info;
  const spots = (d.spots || []).filter(s => (!fb || s.band === fb) && (!fc || s.call.includes(fc)) && (!cq || s.cq));
  $("cwRows").innerHTML = spots.length ? spots.map(s => {
    const t = fmtTime(s.t, false);
    return `<tr><td>${t}</td><td>${esc(s.band)} m</td><td class="num">${s.khz.toFixed(1)}</td><td class="call">${esc(s.call)}${s.known ? ' <span class="dim" title="In the Super Check Partial list">✓</span>' : ""}</td>` +
      `<td class="dim">${s.cq ? "CQ" : ""}</td><td class="num">${s.snr}</td><td class="num">${s.wpm || ""}</td><td class="dim">${esc(s.text)}</td></tr>`;
  }).join("") : '<tr><td colspan="8" class="dim">No CW spots yet. A call is spotted once it has been copied twice.</td></tr>';
  const sigs = [];
  for (const b of d.bands || []) if (!fb || b.band === fb) for (const g of b.signals) if (g.text.replace(/\s/g, "").length >= 4) sigs.push({ band: b.band, ...g });
  $("cwSigs").innerHTML = sigs.length ? sigs.map(g =>
    `<tr><td>${esc(g.band)} m</td><td class="num">${g.khz.toFixed(1)}</td><td class="num">${g.snr}</td><td class="num">${g.wpm || ""}</td>` +
    `<td class="call">${esc(g.call)}</td><td class="dim" style="font-family:ui-monospace,monospace;white-space:pre">${esc(g.text.slice(-70))}</td></tr>`).join("")
    : '<tr><td colspan="6" class="dim">Nothing being copied.</td></tr>';
}
for (const id of ["cwBand", "cwCq"]) $(id).addEventListener("change", renderCw);
$("cwCall").addEventListener("input", renderCw);

// ---------- RTTY skimmer (0.38.0) ----------
async function pollRtty() {
  try { const r = await fetch("/api/rtty"); if (r.ok) { rtData = (await r.json()).rtty; renderRtty(); } } catch (e) { }
}
function renderRtty() {
  const d = rtData; if (!d) return;
  const bands = [...new Set([...(d.bands || []).map(b => b.band), ...(d.spots || []).map(s => s.band)])];
  const sel = $("rtBand"), cur = sel.value, want = ["", ...bands].join(",");
  if (sel.dataset.opts !== want) {
    sel.innerHTML = '<option value="">All bands</option>' + bands.map(b => `<option value="${esc(b)}">${esc(b)} m</option>`).join("");
    sel.value = bands.includes(cur) ? cur : ""; sel.dataset.opts = want;
  }
  const fb = sel.value, fc = $("rtCall").value.trim().toUpperCase(), cq = $("rtCq").checked;
  $("rtInfo").textContent = !(d.bands || []).length
    ? (modOn("cw") || modOn("rtty") ? "Not skimming. RTTY is decoded on the CW bands' IQ streams: tick bands (CW mode) and press Start." : "")
    : d.bands.map(b => `${b.band} m ${b.lo_khz.toFixed(1)}-${b.hi_khz.toFixed(1)} kHz: ${b.signals.length} signals` + (b.dropped ? `, ${b.dropped} samples dropped` : "")).join(" · ");
  const spots = (d.spots || []).filter(s => (!fb || s.band === fb) && (!fc || s.call.includes(fc)) && (!cq || s.cq));
  $("rtRows").innerHTML = spots.length ? spots.map(s =>
    `<tr><td>${fmtTime(s.t, false)}</td><td>${esc(s.band)} m</td><td class="num">${s.khz.toFixed(1)}</td><td class="call">${esc(s.call)}${s.known ? ' <span class="dim" title="In the Super Check Partial list">✓</span>' : ""}</td>` +
    `<td class="dim">${s.cq ? "CQ" : ""}${s.rev ? ' <span title="Sent with mark and space swapped">rev</span>' : ""}</td><td class="num">${s.snr}</td><td class="dim">${esc(s.text)}</td></tr>`).join("")
    : '<tr><td colspan="7" class="dim">No RTTY spots yet. A call is spotted once it has been copied twice after CQ or DE.</td></tr>';
  const sigs = [];
  for (const b of d.bands || []) if (!fb || b.band === fb) for (const g of b.signals) if (g.text.replace(/\s/g, "").length >= 4) sigs.push({ band: b.band, ...g });
  $("rtSigs").innerHTML = sigs.length ? sigs.map(g =>
    `<tr class="${g.q < 80 ? "dimrow" : ""}"><td>${esc(g.band)} m</td><td class="num">${g.khz.toFixed(1)}</td><td class="num">${g.snr}</td>` +
    `<td class="num" title="Characters that ended with a good stop bit">${g.q}%</td><td class="call">${esc(g.call)}</td>` +
    `<td class="dim" style="font-family:ui-monospace,monospace;white-space:pre">${esc(g.text.slice(-70))}</td></tr>`).join("")
    : '<tr><td colspan="6" class="dim">Nothing being copied.</td></tr>';
}
for (const id of ["rtBand", "rtCq"]) $(id).addEventListener("change", renderRtty);
$("rtCall").addEventListener("input", renderRtty);

// ---------- FT8 / FT4 ----------
let ftData = null;
async function pollFt() {
  try { const r = await fetch("/api/ftx"); if (r.ok) { ftData = await r.json(); renderFt(); } } catch (e) { }
}
function renderFt() {
  const d = ftData; if (!d) return;
  if (!$("tab-ftbands").classList.contains("hidden")) renderFtCards();
  const list = d.decodes || [];
  const bands = [...new Set([...(d.bands || []).map(b => b.band), ...list.map(x => x.band)])];
  const sel = $("ftBand"), cur = sel.value, want = bands.join(",");
  if (sel.dataset.opts !== want) {
    sel.innerHTML = '<option value="">All bands</option>' + bands.map(b => `<option value="${esc(b)}">${esc(b)} m</option>`).join("");
    sel.value = bands.includes(cur) ? cur : ""; sel.dataset.opts = want;
  }
  const fb = sel.value, fm = $("ftMode").value, fc = $("ftCall").value.trim().toUpperCase(), cq = $("ftCq").checked;
  $("ftInfo").textContent = !d.enabled && !(d.bands || []).length ? "FT8/FT4 off (pick FT8 or FT4 for a slice under Settings > Bands and slices)"
    : (d.bands || []).length ? (d.bands.map(b => `${b.band} m: ${b.modes}`).join(" · ") + ` · ${d.total.toLocaleString()} decodes so far · showing the last 2 cycles`)
    : "No FT8 or FT4 bands yet: pick FT8 or FT4 for a slice under Settings > Bands and slices, or tick CW skimmer bands";
  const rows = list.filter(x => (!fb || x.band === fb) && (!fm || x.mode === fm) && (!fc || x.text.includes(fc)) && (!cq || x.cq)).slice(0, 500);
  $("ftRows").innerHTML = rows.length ? rows.map(x => {
    const t = fmtTime(x.t, true);
    const km = cfg && cfg.grid && x.grid ? distKm(cfg.grid, x.grid) : null;
    const msg = esc(x.text).replace(esc(x.call), `<span class="call">${esc(x.call)}</span>`);
    return `<tr><td>${t}</td><td>${esc(x.band)} m</td><td>${x.mode}</td><td class="num">${x.snr}</td><td class="num">${x.dt.toFixed(1)}</td>` +
      `<td class="num">${x.mhz.toFixed(6)}</td><td>${msg}</td><td class="num">${km != null ? Math.round(km).toLocaleString() : ""}</td></tr>`;
  }).join("") : '<tr><td colspan="8" class="dim">No FT8/FT4 decodes yet. They come in every 15 s (FT8) and 7.5 s (FT4).</td></tr>';
}
for (const id of ["ftBand", "ftMode", "ftCq"]) $(id).addEventListener("change", renderFt);
$("ftCall").addEventListener("input", renderFt);

// FT8/FT4 Bands view: one card per FT8/FT4 slice, plus one per CW IQ stream that also decodes FT8/FT4.
function renderFtCards() {
  const d = ftData || { bands: [], decodes: [] };
  const list = d.decodes || [];
  const who = x => x ? ` <span class="who">${esc(x.call)}</span>` : "";
  const stats = (band, mode, cycle) => {
    const rows = list.filter(x => x.band === band && (!mode || x.mode === mode));
    const newest = rows.reduce((m, x) => Math.max(m, x.t), 0);
    // A slice's cycle is 15 s (FT4: two 7.5 s halves); without one, the newest decode time.
    const last = cycle ? rows.filter(x => x.t >= cycle && x.t < cycle + 15) : rows.filter(x => x.t === newest);
    const best = last.reduce((a, x) => a === null || x.snr > a.snr ? x : a, null);
    const withKm = last.map(x => ({ ...x, km: cfg && cfg.grid && x.grid ? distKm(cfg.grid, x.grid) : null })).filter(x => x.km != null);
    const far = withKm.reduce((a, x) => a === null || x.km > a.km ? x : a, null);
    return { newest, n: last.length, cq: last.filter(x => x.cq).length, best, far };
  };
  const kvStats = st => {
    const t = st.cycle || st.newest, n = st.cycle ? st.cycleN : st.n;
    return `
        <span>Last cycle</span><span>${t ? fmtTime(t, true) + " · " + n + (n === 1 ? " decode" : " decodes") : "waiting for the first cycle"}</span>
        <span>Calling CQ</span><span>${t ? st.cq : "-"}</span>
        <span>Strongest</span><span>${st.best ? st.best.snr + " dB" + who(st.best) : "-"}</span>
        ${st.far ? `<span>Furthest</span><span>${Math.round(st.far.km).toLocaleString()} km${who(st.far)}</span>` : ""}`;
  };
  const link = `<a href="#ft8" onclick="ftSub='decodes';showFtSub(true);return false">Decodes</a>`;
  // Activity bars, 2 minutes each over the last hour, FT8 and FT4 stacked in two shades (kept by OctoSkim).
  const hist = (band, mode) => (d.hist || []).filter(h => h.band === band && (!mode || h.mode === mode));
  const spark = hs => {
    const n = 30, f8 = hs.find(h => h.mode === "FT8") || hs.find(h => h.mode === "FST4"), f4 = hs.find(h => h.mode === "FT4");
    const at = (h, i) => h ? h.counts[i] || 0 : 0;
    const peak = Math.max(1, ...Array.from({ length: n }, (_, i) => at(f8, i) + at(f4, i)));
    const bars = Array.from({ length: n }, (_, i) => {
      const a = at(f8, i), b = at(f4, i), tot = a + b, t = (d.hist_t0 || 0) + i * 120;
      const tip = `${hhmm(t)}: ${[f8 ? a + " " + f8.mode : "", f4 ? b + " FT4" : ""].filter(Boolean).join(", ")}`;
      if (!tot) return `<i class="z" style="height:3%" title="${tip}"></i>`;
      const h = Math.max(8, 100 * tot / peak);
      return `<i class="st" style="height:${h}%" title="${tip}">${a ? `<b style="height:${100 * a / tot}%"></b>` : ""}${b ? `<b class="f4" style="height:${100 * b / tot}%"></b>` : ""}</i>`;
    }).join("");
    const legend = f8 && f4 ? ` title="Decodes per 2 minutes, last hour: FT8 cyan, FT4 violet"` : ` title="Decodes per 2 minutes, last hour"`;
    return `<div class="spark"${legend}>${bars}</div>`;
  };
  const hourRows = hs => !hs.length ? `
        <span>Decodes, last hour</span><span>0</span>
        <span>Stations, last hour</span><span>0</span>` : `
        <span>Decodes, last hour</span><span>${hs.reduce((a, h) => a + h.decodes_hour, 0).toLocaleString()}${hs.length > 1 ? ` <span class="sub">(${hs.map(h => h.decodes_hour + " " + h.mode).join(", ")})</span>` : ""}</span>
        <span>Stations, last hour</span><span>${hs.reduce((a, h) => a + h.calls_hour, 0).toLocaleString()}</span>`;
  const cards = [];
  for (const s of (state ? state.slices : []).filter(s => (s.mode || modeOfFreq(s.dial_mhz)) !== "WSPR")) {
    const band = bandOf(s.dial_mhz).replace(/m$/, ""), mode = s.mode || modeOfFreq(s.dial_mhz);
    // The slice's own last cycle (also when it decoded nothing); the stats come from the messages of that cycle.
    const st = stats(band, mode, s.last_slot || 0);
    if (s.last_slot) { st.cycle = s.last_slot; st.cycleN = s.last_decodes; }
    cards.push([s.dial_mhz, `<div class="card cxc">
      ${cardTop({ letter: s.src ? "IQ" : s.letter, iq: !!s.src, band: band + "m", mode, mhz: s.dial_mhz, ok: !!s.audio, fill: s.last_fill ?? null,
        tot: st.cycle || st.newest ? (st.cycle ? st.cycleN : st.n) + " last cycle" : "",
        detail: [s.src ? esc(s.src) + " stream" : "DAX audio " + (s.dax || "-"), s.ant ? esc(s.ant.replace("_", " ")) : ""].filter(Boolean).join(" · ") })}
      ${spark(hist(band, mode))}
      <div class="kv">${kvStats(st)}${hourRows(hist(band, mode))}
        <span>Messages</span><span>${link}</span>
      </div></div>`]);
  }
  for (const b of (d.bands || []).filter(b => b.source === "iq" && b.modes)) {
    const st = stats(b.band, "");
    // the stream's audio figure comes with its WSPR part (state.slices "IQ 80m"); an FT-only stream has none
    const iqs = (state ? state.slices : []).find(x => x.src === "IQ " + b.band + "m");
    cards.push([300 / parseFloat(b.band), `<div class="card cxc">
      ${cardTop({ letter: "IQ", iq: true, band: b.band + "m", mode: "FT8/FT4", ok: iqs ? !!iqs.audio : true, fill: iqs ? iqs.last_fill ?? null : undefined, tot: st.newest ? st.n + " last cycle" : "", detail: "From the IQ stream · " + esc(b.modes) })}
      ${spark(hist(b.band, ""))}
      <div class="kv">${kvStats(st)}${hourRows(hist(b.band, ""))}
        <span>Messages</span><span>${link}</span>
      </div></div>`]);
  }
  for (const b of (d.bands || []).filter(b => b.source === "lf")) { // FST4 on a 630/2200 m slice (0.26.0)
    const st = stats(b.band, "FST4");
    const m = /Slice (\w), ([\d.]+) MHz, (FST4-\d+)/.exec(b.modes) || [];
    const lfs = (state ? state.slices : []).find(x => x.letter === m[1] && !x.src); // same slice as the band's WSPR
    cards.push([m[2] ? +m[2] : 300 / parseFloat(b.band), `<div class="card cxc">
      ${cardTop({ letter: m[1] || "?", band: b.band + "m", mode: m[3] || "FST4", mhz: m[2] ? +m[2] : 0, ok: lfs ? !!lfs.audio : true, fill: lfs ? lfs.last_fill ?? null : undefined, tot: st.newest ? st.n + " last period" : "", detail: "Same slice as WSPR" })}
      ${spark(hist(b.band, "FST4"))}
      <div class="kv">${kvStats(st).replace("Last cycle", "Last period").replace("waiting for the first cycle", "waiting for the first period")}${hourRows(hist(b.band, "FST4"))}
        <span>Messages</span><span>${link}</span>
      </div></div>`]);
  }
  // Lowest band first, slices and IQ streams mixed, as on the Settings grid (VE6KDX 18-Dec)
  $("ftCards").innerHTML = cards.sort((a, b) => a[0] - b[0]).map(c => c[1]).join("") || `<p class="count">No FT8 or FT4 bands right now. Pick FT8 or FT4 for a band under Settings > Bands and slices, or tick CW skimmer bands with "Also decode FT8 and FT4" on.</p>`;
}
let ftSub = localStorage.getItem("ftSub") || "bands";
function showFtSub(on) {
  $("ftSub").classList.toggle("hidden", !on);
  $("tab-ftbands").classList.toggle("hidden", !on || ftSub !== "bands");
  $("tab-ft8").classList.toggle("hidden", !on || ftSub !== "decodes");
  document.querySelectorAll("#ftSub button").forEach(x => x.classList.toggle("on", x.dataset.sub === ftSub));
  if (on) pollFt();
}
document.querySelectorAll("#ftSub button").forEach(b => b.addEventListener("click", () => {
  ftSub = b.dataset.sub; localStorage.setItem("ftSub", ftSub); showFtSub(true);
}));

