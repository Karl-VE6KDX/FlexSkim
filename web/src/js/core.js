"use strict";
// WSPR dial frequencies (USB/DIGU), MHz
// Dial frequencies per band: WSPR, FT8, FT4 (0 = no FT4 frequency on that band). Same table as src/ftx.c.
const BANDS = [ // BANDS[4][1], 60m WSPR, follows the wspr60 setting (setWspr60)
  ["2200m", 0.1360, 0, 0], ["630m", 0.4742, 0, 0],
  ["160m", 1.8366, 1.840, 0], ["80m", 3.5686, 3.573, 3.575], ["60m", 5.2872, 5.357, 0], ["40m", 7.0386, 7.074, 7.0475],
  ["30m", 10.1387, 10.136, 10.140], ["20m", 14.0956, 14.074, 14.080], ["17m", 18.1046, 18.100, 18.104],
  ["15m", 21.0946, 21.074, 21.140], ["12m", 24.9246, 24.915, 24.919], ["10m", 28.1246, 28.074, 28.180], ["6m", 50.293, 50.313, 50.318]
];
const MODES = ["WSPR", "FT8", "FT4"];
/// "WSPR" / "FT8" / "FT4" for a dial frequency (OctoSkim decides a slice's mode from its frequency the same way).
function modeOfFreq(f) {
  for (const b of BANDS) { if (Math.abs(f - b[2]) < 0.0002) return "FT8"; if (b[3] && Math.abs(f - b[3]) < 0.0002) return "FT4"; }
  return "WSPR";
}
let lastNoteKey = "";
let MAX_SLICES = 8;
let canControl = true, isLocal = true; // false on other devices in view-only mode (see checkControl)
const radioName = () => (cfg && cfg.radio_model) || "radio";
const $ = id => document.getElementById(id);

function bandOf(mhz) {
  const ranges = [["2200m",.1357,.1378],["630m",.472,.479],["160m",1.8,2],["80m",3.5,4],["60m",5.25,5.45],["40m",7,7.3],
    ["30m",10.1,10.15],["20m",14,14.35],["17m",18.068,18.168],["15m",21,21.45],["12m",24.89,24.99],["10m",28,29.7],["6m",50,54]];
  for (const [n, lo, hi] of ranges) if (mhz >= lo && mhz <= hi) return n;
  return mhz.toFixed(3);
}

function gridToLatLon(g) {
  if (!g || g.length < 4) return null;
  g = g.toUpperCase();
  const A = "A".charCodeAt(0);
  let lon = (g.charCodeAt(0) - A) * 20 - 180 + (+g[2]) * 2;
  let lat = (g.charCodeAt(1) - A) * 10 - 90 + (+g[3]);
  if (g.length >= 6 && /[A-X]{2}/.test(g.slice(4, 6))) {
    lon += (g.charCodeAt(4) - A) * (5 / 60) + 2.5 / 60;
    lat += (g.charCodeAt(5) - A) * (2.5 / 60) + 1.25 / 60;
  } else { lon += 1; lat += 0.5; }
  if (isNaN(lat) || isNaN(lon)) return null;
  return [lat, lon];
}

function distKm(a, b) {
  const p = gridToLatLon(a), q = gridToLatLon(b);
  if (!p || !q) return null;
  const r = Math.PI / 180, dlat = (q[0] - p[0]) * r, dlon = (q[1] - p[1]) * r;
  const h = Math.sin(dlat / 2) ** 2 + Math.cos(p[0] * r) * Math.cos(q[0] * r) * Math.sin(dlon / 2) ** 2;
  return Math.round(12742 * Math.asin(Math.sqrt(h)));
}

// Times in tables: UTC (default) or this device's local time (Settings > Appearance, 0.30.0; kept per browser).
let tzLocal = localStorage.getItem("timeZone") === "local";
function fmtTime(t, secs) {
  const d = new Date(t * 1000);
  if (!tzLocal) return d.toISOString().slice(11, secs ? 19 : 16);
  const p = n => String(n).padStart(2, "0");
  return p(d.getHours()) + ":" + p(d.getMinutes()) + (secs ? ":" + p(d.getSeconds()) : "");
}
function hhmm(t) { return fmtTime(t, false); }
function tzLabel() { return tzLocal ? "Local" : "UTC"; }
function tzApply() { document.querySelectorAll(".tmH").forEach(th => { th.textContent = tzLabel(); }); }
function toast(t) { const el = $("toast"); el.textContent = t; el.classList.add("show"); setTimeout(() => el.classList.remove("show"), 2500); }
// Optional password for other devices (0.28.0): the token from /api/login is kept per device and sent with every change.
const authHeader = () => { const t = localStorage.getItem("fsToken"); return t ? { "X-OctoSkim-Token": t } : {}; };
function askPassword(why) {
  return new Promise(done => {
    const dlg = $("pwDlg"), inp = $("pwIn");
    $("pwMsg").textContent = why && why !== "Password needed" ? why : "";
    inp.value = ""; dlg.classList.remove("hidden"); setTimeout(() => inp.focus(), 50);
    const close = ok => { dlg.classList.add("hidden"); $("pwForm").onsubmit = null; $("pwCancel").onclick = null; done(ok); };
    $("pwCancel").onclick = () => close(false);
    $("pwForm").onsubmit = async ev => {
      ev.preventDefault();
      let r, j;
      try { r = await fetch("/api/login", { method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded" }, body: "pw=" + encodeURIComponent(inp.value) }); j = await r.json(); }
      catch (e) { $("pwMsg").textContent = "Couldn't reach OctoSkim."; return; }
      if (!r.ok || !j.ok) { $("pwMsg").textContent = j.error || "Wrong password"; inp.select(); return; }
      if (j.token) localStorage.setItem("fsToken", j.token);
      if (typeof checkControl === "function") checkControl();
      close(true);
    };
  });
}
// Every change goes through here. A refusal (View only, wrong password) or a lost connection is shown, never silent.
async function post(path, body) {
  let r;
  try {
    r = await fetch(path, { method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded", ...authHeader() }, body: body || "" });
  } catch (e) { toast("Couldn't reach OctoSkim. Is it still running?"); return { ok: false, error: "network" }; }
  const j = await r.json().catch(() => ({ ok: r.ok }));
  if (r.status === 401 && !post.retry) { // password needed (0.28.0): ask once, then try again
    if (await askPassword(j.error)) { post.retry = true; try { return await post(path, body); } finally { post.retry = false; } }
    return { ok: false, error: "password" };
  }
  if (!r.ok) toast(j.error || `OctoSkim refused this (HTTP ${r.status}).`);
  return j;
}

// ---------- state ----------
let cfgLoading = false, lastSunKey = "";
let state = null, cfg = null, decodes = [], lastId = 0, newIds = new Set(), sortKey = "slot", sortDir = -1, skew = 0;

async function pollState() {
  try {
    const s = await (await fetch("/api/state")).json();
    state = s;
    skew = s.now - Date.now() / 1000;
    renderHeader();
    if (typeof renderGs === "function") renderGs();
    { const pg = Object.entries(s.preamp || {}); $("rfgNow").textContent = pg.length ? "Now: " + pg.map(([a, g]) => `${a} ${g > 0 ? "+" : ""}${g} dB`).join(", ") + "." : ""; }
    if (!$("tab-bands").classList.contains("hidden")) renderCards();
    if (s.last_id < lastId) { decodes = []; lastId = 0; } // history cleared
    if (s.last_id > lastId) pollDecodes();
  } catch (e) {
    $("runmsg").textContent = "Lost contact with OctoSkim. Is it still running?";
    $("runmsg").className = "msg err";
    setDot("dotRadio", "bad");
  }
}

async function pollDecodes() {
  const r = await (await fetch("/api/decodes?since=" + lastId + "&limit=5000")).json();
  if (r.decodes.length) {
    const first = lastId === 0;
    for (const d of r.decodes) {
      d.band = bandOf(d.dial);
      d.km = cfg && cfg.grid ? distKm(cfg.grid, d.grid) : null;
      if (!first) newIds.add(d.id);
      decodes.push(d);
    }
    if (decodes.length > 20000) decodes = decodes.slice(-20000);
    lastId = r.last_id;
    renderBandFilter();
    renderTable();
    setTimeout(() => { newIds.clear(); }, 3000);
  }
}

function setDot(id, cls) { $(id).className = "dot " + (cls || ""); }

function renderHeader() {
  const s = state;
  if (s.max_slices && cfg && (s.max_slices !== RADIO_SLICES || s.radio_model !== cfg.radio_model)) {
    RADIO_SLICES = s.max_slices; cfg.radio_model = s.radio_model; cfg.max_slices = s.max_slices;
    renderKeepBox(); applyBudget();
    updateBandCount();
    $("sliceHint").textContent = `The ${radioName()} has ${RADIO_SLICES} slices and ${RADIO_SLICES} panadapters in total, including any you keep for yourself.`;
  }
  if (s.version) { $("ver").textContent = "v" + s.version; $("verFoot").textContent = "v" + s.version; }
  if (s.profiles !== undefined && s.profiles !== profileList && cfg) { profileList = s.profiles; renderProfiles($("stop_profile").value); }
  const model = s.radio_model ? s.radio_model + ` · ${s.max_slices} slices` : "";
  $("station").textContent = [model, s.station ? (s.mflex === 1 ? "own station (multiFLEX)" : s.station.startsWith("OctoSkim") ? "own station" : "following " + s.station) : ""].filter(Boolean).join(" · ");
  const runCls = { running: "ok", connecting: "warn", reconnecting: "warn", error: "bad", stopped: "" }[s.run];
  setDot("dotRadio", runCls);
  $("txtRadio").textContent = { running: "Running", connecting: "Connecting", reconnecting: "Reconnecting", error: "Problem", stopped: "Stopped" }[s.run] || s.run;
  const audioOk = s.slices.filter(x => x.audio).length;
  setDot("dotAudio", s.slices.length ? (audioOk === s.slices.length ? "ok" : audioOk ? "warn" : "bad") : "");
  $("txtAudio").textContent = s.slices.length ? `Audio ${audioOk}/${s.slices.length}` : "Audio";
  if (s.radio_temp) {
    const c = s.radio_temp.c;
    $("pillTemp").classList.remove("hidden");
    setDot("dotTemp", c < 55 ? "ok" : c < 70 ? "warn" : "bad");
    $("txtTemp").textContent = `${s.radio_temp.name === "PATEMP" ? "PA" : s.radio_temp.name} ${c.toFixed(0)}°C / ${(c * 9 / 5 + 32).toFixed(0)}°F`;
  } else $("pillTemp").classList.add("hidden");
  const u = s.upload;
  if (!u.enabled) { setDot("dotNet", ""); $("txtNet").textContent = "WSPRnet off"; }
  else if (!u.available) { setDot("dotNet", "bad"); $("txtNet").textContent = "WSPRnet: no curl"; }
  else { setDot("dotNet", u.failed && !u.sent ? "bad" : u.failed ? "warn" : "ok"); $("txtNet").textContent = `WSPRnet ${u.sent} sent` + (u.failed ? `, ${u.failed} failed` : "") + (u.queued ? `, ${u.queued} queued` : ""); }
  // WSPRnet pill only where it means something: hidden while running with no WSPR slices.
  $("pillNet").classList.toggle("hidden", s.wspr_slices === 0);
  const pk = s.psk;
  $("pillPsk").classList.toggle("hidden", !pk || !pk.enabled);
  if (pk && pk.enabled) {
    setDot("dotPsk", pk.fail_run ? (pk.sent ? "warn" : "bad") : "ok");
    $("txtPsk").textContent = `PSKReporter ${pk.sent.toLocaleString()} sent` + (pk.fail_run ? ", sending failed" : "");
    $("pillPsk").title = (pk.last_ok ? `Last batch sent ${new Date(pk.last_ok * 1000).toISOString().slice(11, 16)} UTC. ` : "Nothing sent yet: reports go out in batches every 5 minutes. ") + `${pk.waiting} waiting.`;
  }
  // Share the radio as a second station (0.34.1): green when OctoSkim is its own multiFLEX station, amber when the
  // radio refused and OctoSkim fell back to SmartSDR's station.
  $("pillMf").classList.toggle("hidden", !s.mflex);
  if (s.mflex) {
    setDot("dotMf", s.mflex === 1 ? "ok" : "warn");
    $("txtMf").textContent = s.mflex === 1 ? "multiFLEX" : "multiFLEX off";
    $("pillMf").title = s.mflex === 1 ? "OctoSkim is its own station next to SmartSDR: its panadapters stay out of SmartSDR's window and your SmartSDR slices are left alone."
      : "The radio refused OctoSkim a station of its own, so it joined your SmartSDR station (its panadapters show in SmartSDR). Turn on multiFLEX in SmartSDR: Settings > Radio Setup.";
  }
  const sc = s.sched;
  $("pillPlan").classList.toggle("hidden", !sc || !sc.on || !sc.plan);
  if (sc && sc.on && sc.plan) {
    const ss = sc.slot_sets || [], sw = sc.swap_min > 0 && ss[1] && ss.includes(sc.plan);
    $("txtPlan").textContent = sw ? `${ss[0]}: Set ${sc.set + 1}` + (sc.swap_next ? ` → Set ${2 - sc.set} ${hmLocal(sc.swap_next)}` : "")
      : `${sc.plan}` + (sc.next && sc.next !== sc.plan ? ` → ${sc.next} ${hmLocal(sc.next_t)}` : "");
    $("pillPlan").title = (sw ? `Time slot ${ss[0]}, Set ${sc.set + 1} on now; the sets swap every ${sc.swap_min} min. ` : `Band set in use. `) +
      `Next time slot: ${sc.next ? sc.next + " at " + hmLocal(sc.next_t) + " your time, " + hmUtc(sc.next_t) + " UTC" : "none"}. Click for the Schedule.`;
  }
  schedSun = sc;
  const noteKey = sc ? `${sc.on}/${sc.swap_next}/${sc.next_t}` : "";
  if (cfg && noteKey !== lastNoteKey) { lastNoteKey = noteKey; renderPlanNote(); } // the next turn's time in Bands and slices
  // The schedule switched plans: show the new bands in Settings (unless something there is being edited).
  if (cfg && sc && sc.plan !== (cfg.sched_plan || "") && !dirty && !cfgLoading && !schedSaveTimer) { cfgLoading = true; loadConfig().finally(() => { cfgLoading = false; }); }
  // Sun times or the plan in use changed (or arrived after the page loaded): redraw the whole Schedule page, unless
  // something on it is being edited.
  const sunKey = sc ? [sc.sunrise, sc.sunset, sc.plan, sc.on].join("|") : "";
  const editing = document.activeElement && document.activeElement.closest && document.activeElement.closest("#tab-sched") && /INPUT|SELECT/.test(document.activeElement.tagName);
  if (sunKey !== lastSunKey && !editing) { lastSunKey = sunKey; renderSchedAll(); }
  else if (!$("tab-sched").classList.contains("hidden")) { renderSchedTop(); renderTimeline(); renderCompare(); } // compare: every 30 s at most
  const tn = s.telnet;
  $("pillTn").classList.toggle("hidden", !tn || !tn.enabled);
  if (tn && tn.enabled) {
    setDot("dotTn", tn.clients ? "ok" : "");
    $("txtTn").textContent = `Telnet ${tn.clients} connected`;
    $("pillTn").title = `Spot port ${tn.port}: RBN Aggregator, loggers and cluster nodes connect here`;
  }
  // A band that was decoding well and has had nothing for an hour (0.37.0): wrong antenna, preamp or amp band?
  const quiet = s.run === "running" ? (s.slices || []).filter(x => x.quiet_min) : [];
  const qtxt = quiet.map(x => `${bandOf(x.dial_mhz)} ${x.mode || ""}`.trim() + ` (none for ${x.quiet_min >= 120 ? (x.quiet_min / 60).toFixed(1).replace(/\.0$/, "") + " h" : x.quiet_min + " min"}, ${x.quiet_before} the hour before)`).join(", ");
  // Antennas + Amplifier modules (0.38.0): bands on an antenna behind the amp that the amp won't pass, and an amp band
  // no slice can carry
  let antw = [];
  if (s.run === "running" && cfg && typeof antWarnings === "function") {
    const a = s.amp || {}, amp = modOn("amp") && a.mhz > 0 ? (bandOf(+a.mhz) || "").replace(/m$/, "") : "";
    const fs = cfg.freqs || [], as = cfg.ants || [], on = {};
    fs.forEach((f, k) => { const b = bandKeyOf(+f) || (bandOf(+f) || "").replace(/m$/, ""), an = as[k] || cfg.antenna || "ANT1"; if (b) (on[an] = on[an] || new Set()).add(b); });
    antw = antWarnings(amp, Object.keys(on), an => [...on[an]], null, "");
    if (amp && !a.slice && a.note) antw.unshift(`Amplifier: ${a.note}`);
  }
  { const a = s.amp || {}; $("ampNow").textContent = a.mhz > 0 ? (a.slice ? `Now: slice ${a.slice} on ${bandOf(+a.mhz)} is the transmit slice, so the amplifier is on ${bandOf(+a.mhz)}.` : `Now: ${a.note || "waiting for the radio"}`) : s.run === "running" ? "Now: no transmit slice set by OctoSkim." : ""; }
  $("runmsg").textContent = (s.message || "") + (quiet.length ? ` · Gone quiet: ${qtxt}. Check the antenna, preamp and amplifier band, or the band has closed.` : "") + antw.map(w => " · " + w).join("");
  $("runmsg").className = "msg " + (s.run === "error" ? "err" : s.run === "running" ? (antw.length ? "err" : quiet.length || /Left out|refused/.test(s.message || "") ? "warn" : "run") : "");
  const b = $("btnRun");
  b.textContent = s.want_run ? "Stop" : "Start";
  b.className = (s.want_run ? "danger" : "primary") + (canControl ? "" : " hidden");
}

function tickClock() {
  const now = Date.now() / 1000 + skew;
  $("utc").textContent = new Date(now * 1000).toISOString().slice(11, 19);
  // Time to the next decodes of each mode running. WSPR decodes come a few seconds after second 114 of each even-minute
  // slot, FT8/FT4 about a second after each 15 s / 7.5 s cycle ends.
  const until = (period, at) => { let l = (at - (now % period) + 2 * period) % period; return l; };
  const fmt = l => Math.floor(l / 60) + ":" + String(Math.floor(l % 60)).padStart(2, "0");
  const st = state || {}, running = st.run === "running";
  let modes = [];
  if (!running || st.wspr_slices !== 0) modes.push(["WSPR", until(120, 116)]);
  if (running && st.ft8_on) modes.push(["FT8", until(15, 1)]);
  if (running && st.ft4_on) modes.push(["FT4", until(7.5, 1)]);
  // FST4 / FST4W on 630/2200 m: decodes about 2 s after each period ends (periods start on the hour)
  if (running && st.lf_modes) for (const m of st.lf_modes.split(",")) { const p = +m.split("-")[1]; if (p) modes.push([m, until(p, 2)]); }
  if (window.innerWidth < 700 && modes.length > 1) { // phone: only the mode of the page you're on
    const tab = (document.querySelector("#mainNav button.on, #mainNav button.active") || {}).dataset?.tab;
    const keep = tab === "ft8" ? modes.filter(m => /^FT|^FST4-/.test(m[0])) : modes.filter(m => m[0] === "WSPR" || m[0].startsWith("FST4W"));
    if (keep.length) modes = keep;
  }
  const html = modes.length > 1 || (modes[0] && modes[0][0] !== "WSPR")
    ? " &nbsp;·&nbsp; next " + modes.map(([m, l]) => `${m} <b>${fmt(l)}</b>`).join(" · ")
    : modes.length ? ` &nbsp;·&nbsp; next WSPR decodes in <b>${fmt(modes[0][1])}</b>` : "";
  if ($("nextWrap").innerHTML !== html) $("nextWrap").innerHTML = html;
}

// ---------- decodes table ----------
function renderBandFilter() {
  const sel = $("fBand"), cur = sel.value;
  const bands = [...new Set(decodes.map(d => d.band))].sort((a, b) => parseFloat(b) - parseFloat(a));
  const want = ["", ...bands].join("|");
  if (sel.dataset.v === want) return;
  sel.dataset.v = want;
  sel.innerHTML = '<option value="">All bands</option>' + bands.map(b => `<option>${b}</option>`).join("");
  sel.value = cur;
}

function esc(s) { return String(s).replace(/[&<>"]/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c])); }

function filtered() {
  const band = $("fBand").value, q = $("fCall").value.trim().toUpperCase(), age = +$("fAge").value;
  const now = Date.now() / 1000 + skew;
  let rows = decodes.filter(d =>
    (!band || d.band === band) &&
    (!q || d.call.includes(q) || d.grid.toUpperCase().includes(q)) &&
    (!age || d.slot >= now - age * 60 - 125));
  if ($("fUnique").checked) {
    const best = new Map();
    for (const d of rows) {
      const k = d.call + "|" + d.band, b = best.get(k);
      if (!b || d.slot > b.slot || (d.slot === b.slot && d.snr > b.snr)) best.set(k, d);
    }
    rows = [...best.values()];
  }
  const k = sortKey;
  rows.sort((a, b) => {
    let x = a[k], y = b[k];
    if (k === "band") { x = parseFloat(a.dial); y = parseFloat(b.dial); }
    if (x === null || x === undefined) return 1;
    if (y === null || y === undefined) return -1;
    return (x < y ? -1 : x > y ? 1 : 0) * sortDir || (b.id - a.id);
  });
  return rows;
}

function renderTable() {
  const rows = filtered();
  const shown = rows.slice(0, 1500);
  $("rows").innerHTML = shown.map(d => `<tr class="${newIds.has(d.id) ? "new" : ""}">
    <td>${hhmm(d.slot)}</td><td>${d.band}${d.mode ? ` <span class="lfmode" title="Decoded as ${d.mode}">${d.mode}</span>` : ""}</td><td class="num">${d.snr}</td><td class="num">${d.dt.toFixed(1)}</td>
    <td class="num">${d.freq.toFixed(6)}</td><td class="num">${d.drift}</td>
    <td class="call ${d.reported ? "" : "dim"}" title="${d.reported ? "" : "Hashed callsign not resolved yet; not reported"}">${esc(d.call)}</td>
    <td>${esc(d.grid)}</td><td class="num">${d.dbm ?? ""}</td><td class="num">${d.km ?? ""}</td></tr>`).join("") ||
    `<tr><td colspan="10" class="dim" style="text-align:center;padding:24px">${decodes.length ? "No decodes match the filters" : "No decodes yet. They appear about 2 minutes after OctoSkim starts, at each even UTC minute."}</td></tr>`;
  const stations = new Set(rows.map(d => d.call)).size;
  $("count").textContent = `${rows.length} decode${rows.length === 1 ? "" : "s"}, ${stations} station${stations === 1 ? "" : "s"}` + (rows.length > shown.length ? ` (showing ${shown.length})` : "");
}

document.querySelectorAll("th[data-k]").forEach(th => th.addEventListener("click", () => {
  const k = th.dataset.k;
  if (sortKey === k) sortDir = -sortDir; else { sortKey = k; sortDir = (k === "call" || k === "grid" || k === "band") ? 1 : -1; }
  renderTable();
}));
["fBand", "fAge", "fUnique"].forEach(id => $(id).addEventListener("change", renderTable));
$("fCall").addEventListener("input", renderTable);
$("btnClear").addEventListener("click", async () => {
  if (!confirm("Clear the decode history kept by OctoSkim?")) return;
  await post("/api/clear"); decodes = []; lastId = 0; renderTable(); toast("History cleared");
});

// ---------- band cards ----------
// Card header in the Console's style (0.27.0): slice letter badge, band, frequency in mono, mode chip, audio meter.
const fmtMhz = mhz => mhz.toFixed(6).replace(/(\d{3})$/, " $1");
function cardTop({ letter, iq, band, mode, mhz, tot, fill, detail, ok }) {
  return `<div class="cch"><span class="cxFl ${iq ? "iq" : ""}${ok === false ? " off" : ""}" title="${ok === false ? "No audio" : ""}">${esc(letter)}</span>
    <div class="cci"><div class="cxR1"><b>${esc(band)}</b>${mhz ? `<span class="f">${fmtMhz(mhz)}</span>` : ""}</div>
    <div class="ccs">${String(mode).split(" + ").map(m => `<span class="cxMd">${esc(m)}</span>`).join("")}</div><div class="ccd">${detail || "&nbsp;"}</div></div>${tot ? `<span class="tot">${tot}</span>` : ""}</div>` +
    (fill === undefined ? "" : `<span class="cxMb" title="Audio captured, last cycle: ${fill == null ? "-" : fill.toFixed(0) + "%"}"><i style="width:${fill == null ? 0 : Math.min(100, fill)}%"></i></span>`);
}
function renderCards() {
  if (!state) return;
  const now = Date.now() / 1000 + skew;
  if (!state.slices.length) { $("cards").innerHTML = '<p class="count">No slices are being skimmed right now.</p>'; return; }
  const wsprSlices = state.slices.filter(s => (s.mode || modeOfFreq(s.dial_mhz)) === "WSPR");
  if (!wsprSlices.length) { $("cards").innerHTML = `<p class="count">No WSPR slices right now. Your FT8 and FT4 slices are on the <a href="#ft8" onclick="ftSub='bands';document.querySelector('#mainNav [data-tab=ft8]').click();return false">FT8/FT4 tab</a>.</p>`; return; }
  const pick = (arr, f, better) => arr.reduce((a, d) => (a === null || better(f(d), f(a))) ? d : a, null);
  const who = d => d ? ` <span class="who">${esc(d.call)}</span>` : "";
  $("cards").innerHTML = wsprSlices.slice().sort((a, b) => a.dial_mhz - b.dial_mhz).map(s => { // lowest band first
    const band = bandOf(s.dial_mhz);
    const hour = decodes.filter(d => d.band === band && d.slot >= now - 3600);
    const calls = new Set(hour.map(d => d.call)).size;
    const best = pick(hour, d => d.snr, (x, y) => x > y);
    const worst = pick(hour, d => d.snr, (x, y) => x < y);
    const avg = hour.length ? (hour.reduce((t, d) => t + d.snr, 0) / hour.length) : null;
    const withKm = hour.filter(d => d.km != null);
    const far = pick(withKm, d => d.km, (x, y) => x > y);
    const near = pick(withKm, d => d.km, (x, y) => x < y);
    const withPwr = hour.filter(d => d.dbm != null && d.km != null && d.km > 0);
    const qrp = pick(withPwr.filter(d => d.dbm <= 30), d => d.dbm, (x, y) => x < y);
    // km per watt: the classic WSPR "best DX for the power" figure
    const kmw = pick(withPwr, d => d.km / Math.pow(10, (d.dbm - 30) / 10), (x, y) => x > y);
    const kmwVal = kmw ? Math.round(kmw.km / Math.pow(10, (kmw.dbm - 30) / 10)) : 0;
    // decodes per 2-minute cycle over the last hour (30 bars)
    const slot0 = Math.floor(now / 120) * 120 - 29 * 120;
    const bars = Array(30).fill(0);
    hour.forEach(d => { const i = Math.round((d.slot - slot0) / 120); if (i >= 0 && i < 30) bars[i]++; });
    const peak = Math.max(1, ...bars);
    const spark = bars.map((n, i) => `<i style="height:${n ? Math.max(8, 100 * n / peak) : 3}%" class="${n ? "" : "z"}" title="${hhmm(slot0 + i * 120)}: ${n} decode${n === 1 ? "" : "s"}"></i>`).join("");
    const lf = LF_KEYS[band] && cfg ? lfParse(cfg[LF_KEYS[band]]) : null;
    const modeTag = lf ? [lf.w && "WSPR", lf.fw && "FST4W-" + lf.fw, lf.f && "FST4-" + lf.f].filter(Boolean).join(" + ") : "WSPR";
    return `<div class="card cxc">
      ${cardTop({ letter: s.src ? "IQ" : s.letter, iq: !!s.src, band, mode: modeTag, mhz: s.dial_mhz, ok: !!s.audio, fill: s.last_fill ?? null,
        tot: `${calls} station${calls === 1 ? "" : "s"}`,
        detail: [s.src ? esc(s.src) + " stream" : "DAX audio " + (s.dax || "-"), s.ant ? esc(s.ant.replace("_", " ")) : ""].filter(Boolean).join(" · ") })}
      <div class="spark" title="Decodes per cycle, last hour">${spark}</div>
      <div class="kv">
        <span>Last cycle</span><span>${s.last_slot ? hhmm(s.last_slot) + " · " + s.last_decodes + (s.last_decodes === 1 ? " decode" : " decodes") : "waiting"}</span>
        <span>Decodes, last hour</span><span>${hour.length}</span>${s.quiet_min ? `
        <span style="color:var(--warn)">Gone quiet</span><span style="color:var(--warn)" title="It decoded ${s.quiet_before} in the hour before. Check its antenna, preamp and amplifier band, or the band has closed.">none for ${s.quiet_min} min</span>` : ""}
        <span>Strongest</span><span>${best ? best.snr + " dB" + who(best) : "-"}</span>
        <span>Weakest</span><span>${worst ? worst.snr + " dB" + who(worst) : "-"}</span>
        <span>Average SNR</span><span>${avg === null ? "-" : avg.toFixed(1) + " dB"}</span>
        ${far ? `<span>Furthest</span><span>${far.km.toLocaleString()} km${who(far)}</span>` : ""}
        ${near ? `<span>Closest</span><span>${near.km.toLocaleString()} km${who(near)}</span>` : ""}
        ${qrp ? `<span>Lowest power</span><span>${qrp.dbm} dBm (${fmtW(qrp.dbm)})${who(qrp)}</span>` : ""}
        ${kmw ? `<span>Best km per watt</span><span>${kmwVal.toLocaleString()}${who(kmw)}</span>` : ""}
      </div></div>`;
  }).join("");
}
function fmtW(dbm) {
  const w = Math.pow(10, (dbm - 30) / 10);
  return w >= 1 ? (+w.toPrecision(2)) + " W" : (+(w * 1000).toPrecision(2)) + " mW";
}


// Height of the fixed header + tabs, for the settings side menu and jump targets below it (0.29.4).
(function () {
  const tb = document.getElementById("topbar");
  if (!tb) return;
  const set = () => document.documentElement.style.setProperty("--topH", tb.offsetHeight + "px");
  set();
  if (window.ResizeObserver) new ResizeObserver(set).observe(tb);
  else window.addEventListener("resize", set);
})();
