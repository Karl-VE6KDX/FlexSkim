// ---------- Schedule tab: plans and when to switch ----------
// Plans and the schedule are saved on their own (POST /api/config with only the plan keys, which never restarts the
// radio session). Only "Run now" and the schedule itself change what the radio does.
let plans = [], sched = [], schedSun = null, schedSaveTimer = null;
const PLAN_COLORS = ["#4aa3ff", "#f0a040", "#3fb950", "#c678dd", "#2fd6e6", "#e06c75", "#d7ba7d", "#9aa7b4"];
const planColor = name => { const i = plans.findIndex(p => p.name === name); return i < 0 ? "#56606b" : PLAN_COLORS[i % 8]; };
const hmUtc = t => new Date(t * 1000).toISOString().slice(11, 16);
const hmLocal = t => new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
const PLAN_NAME_RE = /^[A-Za-z0-9 _.'\/-]{1,23}$/;
function planParse(text) {
  const t = text.split("|"), [name, f, a, cw, iq] = t;
  const p = { name, freqs: (f || "").split(",").filter(Boolean).map(Number), ants: (a || "").split(",").filter(Boolean), cw_bands: cw || "", iq_rate: +iq || 96000 };
  if (t.length > 6) { p.lf630 = t[5]; p.lf2200 = t[6]; } // its own 630 m / 2200 m modes (0.28.1); older plans follow Settings
  return p;
}
const planText = p => [p.name, p.freqs.map(f => f.toFixed(6)).join(","), p.ants.join(","), p.cw_bands, p.iq_rate]
  .concat(p.lf630 !== undefined ? [p.lf630, p.lf2200 || ""] : []).join("|");
/// A plan's 630 m / 2200 m modes: its own, or Settings' for plans saved before 0.28.1.
const planLf = (p, n) => lfParse(p[LF_KEYS[n]] !== undefined ? p[LF_KEYS[n]] : cfg && cfg[LF_KEYS[n]]);
const cwOf = p => [...new Set((p.cw_bands || "").split(",").map(x => x.trim().split("/")[0].replace(/m$/i, "")).filter(x => CW_BANDS.includes(x)))]; // "20/ANT2" names the band's antenna (0.37.0)
function planGroups(p) {
  const by = {};
  for (const f of p.freqs) {
    const n = bandOf(f), b = n.replace(/m$/, "");
    if (LF_KEYS[n]) { // 630 m / 2200 m: WSPR, FST4W and FST4 share the slice
      const lf = planLf(p, n);
      for (const [on, m] of [[lf.w, "WSPR"], [lf.fw, "FST4W"], [lf.f, "FST4"]]) if (on) (by[m] = by[m] || []).push(b);
      continue;
    }
    const m = modeOfFreq(f); (by[m] = by[m] || []).push(b);
  }
  const g = MODES.concat(["FST4W", "FST4"]).filter(m => by[m]).map(m => [m, by[m]]);
  if (cwOf(p).length) g.push(["CW", cwOf(p)]);
  return g;
}
const planSummary = p => planGroups(p).map(([m, b]) => `${m} ${b.join(", ")}`).join(" · ");
const planSummaryHtml = p => planGroups(p).map(([m, b]) => `<span><b>${m}</b>${b.map(x => esc(x)).join(", ")}</span>`).join("") || `<span>No bands</span>`;
/// True when the running settings are this plan's bands (the user may have changed them in Settings since).
function planMatchesCfg(p) {
  if (!cfg) return false;
  const k = fs => fs.map(f => (+f).toFixed(4)).sort().join(",");
  return k(p.freqs) === k(cfg.freqs || []) && cwOf(p).sort().join(",") === cwOf({ cw_bands: cfg.cw_bands || "" }).sort().join(",");
}
function schedParse(text) {
  return (text || "").split(",").filter(Boolean).map(e => {
    const skip = e[0] === "!"; if (skip) e = e.slice(1); // a time slot switched off: kept, never runs
    const [when, rhs] = e.split(">"), [plan, plan2, n, amp] = (rhs || "").split("|"); // "when>Set 1|Set 2|minutes|amp band" (0.37.0, 0.38.0)
    const m = /^(sunrise|sunset)([+-]\d+)?$/.exec(when), sw = { plan2: plan2 || "", swap: plan2 ? +n || 0 : 0, amp: amp || "" };
    return m ? { kind: m[1], off: +(m[2] || 0), time: "", plan, skip, ...sw } : { kind: "utc", time: when, off: 0, plan, skip, ...sw };
  });
}
const schedText = () => sched.filter(e => e.plan && plans.some(p => p.name === e.plan) && (e.kind !== "utc" || /^\d\d:\d\d$/.test(e.time)))
  .map(e => (e.skip ? "!" : "") + (e.kind === "utc" ? e.time : e.kind + (e.off ? (e.off > 0 ? "+" : "") + e.off : "")) + ">" + e.plan +
    (e.swap && e.plan2 && e.plan2 !== e.plan && plans.some(p => p.name === e.plan2) ? `|${e.plan2}|${e.swap}` : e.amp ? "||" : "") +
    (e.amp ? `|${e.amp}` : "")).join(",");

/// Saves the plans, the schedule and the on/off switch, and nothing else.
async function saveSched(extra) {
  clearTimeout(schedSaveTimer); schedSaveTimer = null;
  const p = new URLSearchParams({ sched: schedText(), sched_on: cfg && cfg.sched_on ? 1 : 0, ...(extra || {}) });
  for (let i = 0; i < MAX_PLAN_SLOTS; ++i) p.set("plan" + (i + 1), plans[i] ? planText(plans[i]) : "");
  $("schedSaved").textContent = "Saving…";
  const r = await post("/api/config", p.toString());
  if (!r.ok) { $("schedSaved").textContent = ""; toast(r.error || "Could not save the schedule"); return false; }
  if (cfg) { cfg.sched = schedText(); cfg.plans = plans.map(x => ({ text: planText(x) })); if (extra && "sched_plan" in extra) cfg.sched_plan = extra.sched_plan; }
  $("schedSaved").textContent = "Saved ✓";
  setTimeout(() => { if ($("schedSaved").textContent === "Saved ✓") $("schedSaved").textContent = ""; }, 4000);
  pollState();
  return true;
}
const saveSchedSoon = () => { clearTimeout(schedSaveTimer); $("schedSaved").textContent = "Unsaved…"; schedSaveTimer = setTimeout(saveSched, 700); };

function renderSchedAll() { renderSchedTop(); renderTimeline(); renderSlots(); renderPlanNote(); refreshBandsLock(); if (!$("tab-sched").classList.contains("hidden")) renderCompare(); }

function renderSchedTop() {
  const sc = schedSun || {}, on = !!(cfg && cfg.sched_on), manage = !!(cfg && cfg.manage_slices);
  const b = $("schedToggle");
  b.classList.toggle("on", on && manage); b.setAttribute("aria-pressed", on && manage ? "true" : "false");
  b.disabled = !canControl || !manage;
  $("schedToggleTxt").textContent = on && manage ? "Schedule on" : "Schedule off";
  let st, sub = "";
  if (!manage) { st = "The schedule needs OctoSkim to open its own slices"; sub = `Settings > Radio: "OctoSkim runs the radio" or "Share the radio with me".`; }
  else if (!sched.length) { st = "No time slots yet"; sub = "Add a time slot or two, tick the bands and antennas for each, then turn the schedule on."; }
  else if (!on) {
    st = "Off: OctoSkim keeps the bands it has" + (cfg.sched_plan && planMatchesCfg(plans.find(p => p.name === cfg.sched_plan) || { freqs: [] }) ? ` (plan ${cfg.sched_plan})` : "");
    sub = schedText() ? "Turn it on to follow the time slots automatically." : `Add a time slot, then turn it on.`;
  } else {
    const ss = sc.slot_sets || [], inSwap = sc.swap_min > 0 && ss[1];
    st = sc.due && sc.due !== sc.plan && !(inSwap && ss.includes(sc.plan)) ? `Switching to ${sc.due} at the next even minute`
      : inSwap ? `Running ${ss[0]}: Set ${sc.set + 1}${sc.swap_next ? `, Set ${2 - sc.set} at ${hmLocal(sc.swap_next)}` : ""}` : `Running ${sc.plan || sc.due || "?"}`;
    sub = sc.next && sc.next !== sc.due ? `Next: ${sc.next} at ${hmLocal(sc.next_t)} your time (${hmUtc(sc.next_t)} UTC${/^sun/.test(sc.next_when || "") ? ", " + (/[+-]/.test(sc.next_when) ? sc.next_when.replace(/([+-])/, " $1") + " min" : sc.next_when) : ""}).` : "No other change due.";
  }
  $("schedStatus").textContent = st; $("schedSub").textContent = sub;
}

/// Plan changes over today (local midnight to midnight), with night shaded and a "now" line.
function schedEvents(t0, t1) {
  const sc = schedSun || {}, ev = [];
  const u0 = Math.floor(t0 / 86400) * 86400;
  for (let d = -2; d <= 2; ++d) sched.forEach((e, i) => {
    if (e.skip || !plans.some(p => p.name === e.plan)) return;
    let t;
    if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); if (!m) return; t = u0 + d * 86400 + (+m[1]) * 3600 + (+m[2]) * 60; }
    else { const base = e.kind === "sunrise" ? sc.sunrise : sc.sunset; if (!base) return; t = base + d * 86400 + e.off * 60; }
    if (t > t0 - 3 * 86400 && t < t1 + 86400) ev.push({ t, plan: e.plan, i, swap: e.swap && e.plan2 ? e.swap : 0 });
  });
  return ev.sort((a, b) => a.t - b.t);
}
function renderTimeline() {
  const day = new Date(); day.setHours(0, 0, 0, 0);
  const t0 = day.getTime() / 1000, t1 = t0 + 86400, now = Date.now() / 1000 + skew;
  const pos = t => ((t - t0) / 86400 * 100).toFixed(3) + "%";
  const sc = schedSun || {}, on = !!(cfg && cfg.sched_on && cfg.manage_slices);
  const ev = schedEvents(t0, t1);
  let html = "";
  if (!ev.length) html = `<div class="empty">No time slots yet: press "+ Add time slot"</div>`;
  else {
    let cur = null;
    for (const e of ev) if (e.t <= t0) cur = e;
    const pts = [{ ...(cur || ev[ev.length - 1]), t: t0 }, ...ev.filter(e => e.t > t0 && e.t < t1)];
    pts.forEach((p, i) => {
      const end = i + 1 < pts.length ? pts[i + 1].t : t1;
      if (i + 1 < pts.length && pts[i + 1].plan === p.plan && pts[i + 1].i === p.i) { pts[i + 1].t = p.t; return; }
      const w = (end - p.t) / 864;
      html += `<div class="seg${p.swap ? " swap" : ""}${p.i === selSlot ? " sel" : ""}" data-slot="${p.i}" style="left:${pos(p.t)};width:${w.toFixed(3)}%;background:${planColor(p.plan)}" title="${esc(p.plan)}: ${hmLocal(p.t)} to ${hmLocal(end)} your time${p.swap ? `, Set 1 and Set 2 swap every ${p.swap} min` : ""}">${w > 5 ? esc(p.plan) : ""}</div>`;
    });
  }
  // night at your grid
  if (sc.sunrise && sc.sunset) {
    const into = t => { while (t < t0) t += 86400; while (t >= t1) t -= 86400; return t; };
    const r = into(sc.sunrise), s = into(sc.sunset);
    const shade = (a, b) => b > a ? `<div class="night" style="left:${pos(a)};width:${((b - a) / 864).toFixed(3)}%"></div>` : "";
    html += r < s ? shade(t0, r) + shade(s, t1) : shade(s, r);
    html += `<div class="sun" style="left:${pos(r)}" title="Sunrise ${hmLocal(r)} your time"></div><div class="sun" style="left:${pos(s)}" title="Sunset ${hmLocal(s)} your time"></div>`;
  }
  html += `<div class="now" style="left:${pos(now)}" title="Now"></div>`;
  $("tl").innerHTML = html;
  $("tl").querySelectorAll(".seg[data-slot]").forEach(s => s.addEventListener("click", () => { selSlot = +s.dataset.slot; selSet = 0; renderSlotsAll(); }));
  $("tl").classList.toggle("off", !on);
  let ax = "";
  for (let h = 0; h <= 24; h += 3) {
    const t = t0 + h * 3600, edge = h === 0 ? "translateX(0)" : h === 24 ? "translateX(-100%)" : "";
    const mn = h % 6 ? " minor" : "", st = `left:${pos(t)};${edge ? "transform:" + edge : ""}`;
    ax += `<span class="l${mn}" style="${st}">${h === 24 ? "24:00" : hmLocal(t)}</span><span class="u${mn}" style="${st}">${hmUtc(t)} UTC</span>`;
  }
  $("tlAxis").innerHTML = ax;
  const used = [...new Set(ev.map(e => e.plan))];
  if (ev.some(e => e.swap)) used.push("");
  $("tlLegend").innerHTML = used.map(n => n ? `<span><i style="background:${planColor(n)}"></i>${esc(n)}</span>` : `<span><i class="swapkey"></i>Swaps between two sets</span>`).join("") +
    (sc.sunrise ? `<span>☀ Sunrise ${hmLocal(sc.sunrise)}, sunset ${hmLocal(sc.sunset)} your time${cfg && cfg.grid ? " at " + esc(cfg.grid) : ""} (yellow lines; night shaded)</span>` : `<span>Sunrise and sunset need your grid (Settings > Reporting)</span>`);
  $("tlNote").textContent = on ? "your time, UTC below" : "Schedule off: this is what it would do";
}


// ---------- Time slots: antennas by time (0.37.0, replaces the plan list and "When to switch") ----------
// A time slot is one line of the schedule: when it starts, its band set (Set 1), and optionally a second band set
// that takes turns with the first every few minutes ("when>Set1|Set2|minutes"). Each set is a plan in the settings
// file. The matrix ticks which antennas each band listens on; a band ticked on two antennas runs side by side, one
// receiver per antenna, and WSPRnet gets the better copy of each spot.
const SET_COL = ["#2bb3a3", "#e8b45a"], SWAPS = [0, 4, 6, 8, 10, 12, 16, 20, 30, 60], MAX_PLAN_SLOTS = 16;
const MX_BANDS = ["2200", "630", "160", "80", "60", "40", "30", "20", "17", "15", "12", "10", "6"];
let selSlot = 0, selSet = 0, cmpData = null, cmpAt = 0;
const defAnt = () => (cfg && cfg.antenna) || "ANT1";
const set2Name = name => `${name.slice(0, 17)} set 2`;
const bandRow = b => BANDS.find(x => x[0] === b + "m");
const isLf = b => b === "630" || b === "2200";
const cwTokens = p => (p.cw_bands || "").split(",").map(t => t.trim()).filter(Boolean).map(t => { const [b, a] = t.replace(/m(?=\/|$)/i, "").split("/"); return { b, a: (a || "").toUpperCase() }; }).filter(t => CW_BANDS.includes(t.b));

/// A plan as a matrix: bands -> antennas and modes. Frequencies that aren't on a band chip stay as they are (extra).
function setModel(p) {
  const M = { bands: {}, extra: [], iq_rate: p.iq_rate || 96000, w60: 0, lf630: p.lf630, lf2200: p.lf2200 };
  const band = b => M.bands[b] || (M.bands[b] = { ants: [], m: {}, lf: isLf(b) ? planLf(p, b + "m") : null });
  p.freqs.forEach((f, i) => {
    const ant = p.ants[i] || defAnt(), b = bandKeyOf(f);
    if (!b || !MX_BANDS.includes(b)) { M.extra.push([f, ant]); return; }
    const x = band(b);
    if (!x.ants.includes(ant)) x.ants.push(ant);
    const m = modeOfFreq(f); x.m[m] = true;
    if (b === "60" && m === "WSPR") M.w60 = f;
  });
  for (const t of cwTokens(p)) {
    const x = band(t.b), ant = t.a || x.ants[0] || defAnt();
    if (!x.ants.includes(ant)) x.ants.push(ant);
    x.m.CW = true;
  }
  return M;
}
/// The matrix back to a plan (frequencies in band order, one per mode and antenna; CW bands name their antenna).
function modelPlan(name, M) {
  const freqs = [], ants = [], cw = [];
  for (const b of MX_BANDS) {
    const x = M.bands[b]; if (!x || !x.ants.length) continue;
    const row = bandRow(b);
    for (const ant of x.ants) {
      if (isLf(b)) { if (x.lf && (x.lf.w || x.lf.fw || x.lf.f)) freqs.push(row[1]), ants.push(ant); }
      else MODES.forEach((m, k) => { const f = b === "60" && k === 0 ? (M.w60 || row[1]) : row[k + 1]; if (x.m[m] && f) freqs.push(f), ants.push(ant); });
      if (x.m.CW) cw.push(`${b}/${ant}`);
    }
  }
  for (const [f, a] of M.extra) freqs.push(f), ants.push(a);
  const lfOut = b => M.bands[b] && M.bands[b].lf ? lfText(M.bands[b].lf) : (M[LF_KEYS[b + "m"]] !== undefined ? M[LF_KEYS[b + "m"]] : (cfg && cfg[LF_KEYS[b + "m"]]) || "");
  return { name, freqs, ants, cw_bands: cw.join(","), iq_rate: M.iq_rate, lf630: lfOut("630"), lf2200: lfOut("2200") };
}
const bandOn = (M, b) => !!(M.bands[b] && M.bands[b].ants.length);
const bandHasModes = x => x.lf ? (x.lf.w || x.lf.fw || x.lf.f || x.m.CW) : (x.m.WSPR || x.m.FT8 || x.m.FT4 || x.m.CW);

/// Receivers a plan needs, worked out the way the engine does (plan_iq_inner in main.c): CW bands and bands with two
/// or more modes on one antenna get an IQ stream (4 at most), everything else a slice. Each needs a panadapter,
/// except a CW-only stream that shares its band's slice on the same antenna.
function rxPlan(p) {
  const auto = !cfg || cfg.iq_auto !== false, iq = [], slices = [], taken = [];
  for (const t of cwTokens(p)) {
    if (iq.length >= IQ_MAX) break;
    let ant = t.a || defAnt();
    if (!t.a && isLf(t.b)) { const i = p.freqs.findIndex(f => bandKeyOf(f) === t.b); if (i >= 0) ant = p.ants[i] || defAnt(); }
    iq.push({ band: t.b, ant, cw: true, named: !!t.a, modes: [], set: false });
  }
  p.freqs.forEach((f, i) => {
    const ant = p.ants[i] || defAnt(), b = bandKeyOf(f);
    if (!auto || !b || isLf(b) || !IQ_BANDS.includes(b)) { slices.push({ f, ant, b }); return; }
    const same = p.freqs.filter((g, k) => bandKeyOf(g) === b && (p.ants[k] || defAnt()) === ant).length;
    let q = iq.find(x => x.band === b && x.ant === ant);
    if (!q) { const c = iq.find(x => x.band === b && x.cw && !x.named); if (c && !c.set && !taken.includes(b)) q = c; }
    if (!q && same < 2) { slices.push({ f, ant, b }); return; }
    if (!q) { if (iq.length >= IQ_MAX) { slices.push({ f, ant, b }); return; } q = { band: b, ant, cw: false, modes: [], set: true }; iq.push(q); }
    q.modes.push(modeOfFreq(f)); if (q.cw && !q.set) q.ant = ant; q.set = true; taken.push(b);
  });
  const shared = iq.filter(q => q.cw && !q.modes.length && slices.some(s => s.b === q.band && s.ant === q.ant)).length;
  return { iq, slices, pans: slices.length + iq.length - shared, ants: [...new Set([...slices.map(s => s.ant), ...iq.map(q => q.ant)])] };
}
/// Antennas taken by things outside the band sets: SmartSDR's own slices (shared radio) and the 2 m APRS slice.
function fixedAnts() {
  const a = ((state && state.yours) || []).map(y => y.ant).filter(Boolean);
  if (cfg && cfg.aprs && (!cfg.modules || /aprs/.test(cfg.modules))) a.push(cfg.aprs_ant || "XVTR");
  return [...new Set(a)];
}
/// SCU per antenna on a 6700-style radio: RX_A only on SCU A, RX_B only on SCU B, ANT1/ANT2 on whichever is free.
function scuOf(used) {
  const scus = (cfg && cfg.scus) || 2, scu = {}, letters = "AB".slice(0, scus).split("");
  if (scus >= 2) { if (used.includes("RX_A")) scu.RX_A = "A"; if (used.includes("RX_B")) scu.RX_B = "B"; }
  const free = letters.filter(x => !Object.values(scu).includes(x));
  used.filter(a => !scu[a]).forEach(a => { if (free.length) scu[a] = free.shift(); });
  return { scu, ok: used.length <= scus && used.every(a => scu[a]), scus };
}
function planCheck(p) {
  const r = rxPlan(p), used = [...new Set([...r.ants, ...fixedAnts()])], s = scuOf(used);
  const cw = cwTokens(p).length;
  let why = "";
  if (r.slices.length > MAX_SLICES || r.pans > MAX_PANS) why = `the ${radioName()} has ${MAX_PANS} receivers${keptText()} (one per slice, one per IQ stream)`;
  else if (!s.ok) why = `the ${radioName()} listens on ${s.scus} antenna${s.scus === 1 ? "" : "s"} at once${fixedAnts().length ? ` (${fixedAnts().join(", ")} already in use)` : ""}`;
  else if (cw > IQ_MAX) why = `${IQ_MAX} CW bands at most`;
  else if (p.freqs.length > 16) why = "16 frequencies per set at most";
  return { r, used, scu: s.scu, ok: !why, why };
}
const keptText = () => { const k = (cfg && cfg.keep_slice && cfg.keep_slice !== "none" && !cfg.standalone) ? cfg.keep_slice.length : 0; return k ? ` left after the ${k} kept for you` : ""; };

// ----- Antennas and Amplifier modules (0.38.0) -----
const AMP_BANDS = ["160", "80", "60", "40", "30", "20", "17", "15", "12", "10", "6"];
/// Settings > Antennas: "ANT1=Name|160 80 40|1;..." gives each antenna a name, the bands it hears (empty = all) and
/// whether it goes through the amplifier. Empty when the Antennas module is off.
function antInfo() {
  const out = {};
  if (!cfg || typeof modOn !== "function" || !modOn("antennas")) return out;
  for (const it of (cfg.ant_info || "").split(";")) {
    const m = /^([A-Z0-9_]+)=([^|]*)\|([^|]*)\|?([01]?)$/.exec(it.trim());
    if (m) out[m[1]] = { name: m[2], bands: m[3].split(" ").filter(Boolean), amp: m[4] === "1" };
  }
  return out;
}
const antName = a => (antInfo()[a] || {}).name || "";
const antHears = (a, b) => { const x = antInfo()[a]; return !x || !x.bands.length || x.bands.includes(b); };
/// The band the amplifier is set to: the slot's amp band, else the one in Settings > Amplifier.
function ampBandOf(e) {
  if (typeof modOn !== "function" || !modOn("amp")) return "";
  if (e && e.amp) return e.amp;
  return cfg && +cfg.amp_mhz > 0 ? (bandOf(+cfg.amp_mhz) || "").replace(/m$/, "") : "";
}
/// Warnings for a band set: no slice to carry the amp band, bands on an antenna behind the amp other than the amp's
/// band, bands an antenna isn't marked as hearing. bandsOf(a) lists the bands the set puts on antenna a.
function antWarnings(amp, ants, bandsOf, r, label) {
  const out = [], info = antInfo(), pre = label ? label + ": " : "";
  if (amp && r && !r.slices.some(x => x.b === amp))
    out.push(pre + (r.iq.some(q => q.band === amp) ? `${amp} m comes from an IQ stream, and only a slice can carry the amplifier's band data. Give ${amp} m one mode so it gets a slice, or pick another amp band.`
      : `no ${amp} m band, so the amplifier stays on the band it had.`));
  for (const a of ants) {
    const bs = bandsOf(a), x = info[a]; if (!x || !bs.length) continue;
    const nm = x.name ? `${a} (${x.name})` : a;
    let off = [];
    if (x.amp && amp) { off = bs.filter(b => b !== amp); if (off.length) out.push(pre + `${nm} goes through the amplifier, which only passes ${amp} m: ${off.map(b => b + " m").join(", ")} on it can come out deaf.`); }
    else if (x.amp && typeof modOn === "function" && modOn("amp") && new Set(bs).size > 1) out.push(pre + `${nm} goes through the amplifier: only the band it is set to gets through. Pick an amp band.`);
    const no = bs.filter(b => !antHears(a, b) && !off.includes(b)); if (no.length) out.push(pre + `${nm} isn't marked as hearing ${no.map(b => b + " m").join(", ")}.`);
  }
  return out;
}

// ----- the antenna x band grid (Schedule page and Settings > Bands and slices, 0.37.0) -----
const MODE_MOD = { WSPR: "wspr", FT8: "ft8", FT4: "ft8", w: "wspr", fw: "fst4", f: "fst4", CW: "cw" };
const antNote = a => antName(a) || ({ ANT1: "SCU A or B", ANT2: "SCU A or B", RX_A: "SCU A only", RX_B: "SCU B only" })[a] || "";
/// One row per antenna, one column per band, then the modes of each band that is on. o.head(b) gives the band's
/// [tag, colour, extra html]; o.set picks the colour (Set 1 teal, Set 2 amber).
function mxHtml(cur, o) {
  const ants = antList().filter(a => a !== "XVTR"), on = o.set ? " on2" : " on", dis = o.dis || "";
  for (const b of MX_BANDS) for (const a of (cur.bands[b] || { ants: [] }).ants) if (!ants.includes(a)) ants.push(a);
  const mod = k => typeof modOn === "function" && !(k === "CW" ? modOn("cw") || modOn("rtty") : modOn(MODE_MOD[k])) ? " modoff" : "";
  const head = MX_BANDS.map(b => { const [t, c, x, badge] = o.head(b); return `<div class="mxh"><b>${b} m${badge || ""}</b>${x || ""}<span class="mxtag" style="color:${c}">${t}</span></div>`; }).join("");
  const rows = ants.map(a => `<div class="mxa"><b>${esc(a)}</b><span>${antNote(a)}</span></div>` + MX_BANDS.map(b => {
    const in_ = ((cur.bands[b] || {}).ants || []).includes(a);
    const lab = in_ ? (o.ck.scu[a] && ((cfg && cfg.scus) || 2) > 1 ? "SCU " + o.ck.scu[a] : "On") : "·";
    const deaf = !antHears(a, b) ? " mxno" : "", amp = (antInfo()[a] || {}).amp ? " (through the amplifier)" : "";
    return `<button type="button" class="mxc${in_ ? on : ""}${deaf}" data-b="${b}" data-a="${esc(a)}" aria-pressed="${in_}" aria-label="${b} m on ${esc(a)}" title="${b} m on ${esc(a)}${esc(antName(a) ? " " + antName(a) : "")}${amp}${deaf ? ": not marked as hearing " + b + " m (Settings > Antennas)" : ""}"${dis}>${lab}</button>`;
  }).join("")).join("");
  const modeRow = `<div class="mxa"><b>Modes</b><span>${o.modeSub || ""}</span></div>` + MX_BANDS.map(b => {
    const x = cur.bands[b];
    if (!x || !x.ants.length) return `<div class="mxm"></div>`;
    // fixed rows, so each mode lines up across the bands: WSPR, CW, FT8 / FST4W, FT4 / FST4; then FST4W/FST4 periods (VE6KDX's order)
    const row = bandRow(b), list = isLf(b) ? [["w", "WSPR"], ["fw", "FST4W"], ["f", "FST4"]] : MODES.map((m, k) => row[k + 1] ? [m, m] : [m, null]);
    list.splice(1, 0, ["CW", CW_BANDS.includes(b) ? "CW" : null]);
    const pers = [];
    const cells = list.map(it => {
      const [k, n] = it; // a mode the band doesn't have keeps its row empty, and goes with its module like the rest
      if (!n) return `<button type="button" class="mmode mmgap${mod(k)}" tabindex="-1" aria-hidden="true" disabled>-</button>`;
      const v = k === "CW" ? !!x.m.CW : isLf(b) ? x.lf[k] : !!x.m[k];
      if (isLf(b) && v && LF_PERIODS[k]) pers.push(`<select class="mper${mod(k)}" data-b="${b}" data-m="${k}" title="${n} period in seconds"${dis}>${LF_PERIODS[k].map(s => `<option${s === v ? " selected" : ""}>${s}</option>`).join("")}</select>`);
      return `<button type="button" class="mmode${v ? on : ""}${mod(k)}" data-b="${b}" data-m="${k}" title="${n} on ${b} m"${dis}>${n}</button>`;
    });
    return `<div class="mxm">${cells.join("")}${pers.join("")}</div>`;
  }).join("");
  return `<div class="mx" style="grid-template-columns:110px repeat(${MX_BANDS.length},minmax(58px,1fr))"><div class="mxa"><span>Antenna \\ band</span></div>${head}${rows}${modeRow}</div>`;
}
/// Clicks on a grid made by mxHtml go to edit(fn), fn changing the matrix model.
function mxBind(el, edit) {
  el.querySelectorAll(".mxc").forEach(c => c.addEventListener("click", () => {
    if (c.classList.contains("mxno") && c.getAttribute("aria-pressed") !== "true" &&
        !confirm(`${c.dataset.a}${antName(c.dataset.a) ? " (" + antName(c.dataset.a) + ")" : ""} isn't marked as hearing ${c.dataset.b} m in Settings > Antennas. Use it for ${c.dataset.b} m anyway?`)) return;
    edit(M => toggleCell(M, c.dataset.b, c.dataset.a));
  }));
  el.querySelectorAll(".mmode").forEach(c => c.addEventListener("click", () => edit(M => toggleMode(M, c.dataset.b, c.dataset.m))));
  el.querySelectorAll("select.mper").forEach(c => c.addEventListener("change", () => edit(M => { const x = M.bands[c.dataset.b]; if (x && x.lf) x.lf[c.dataset.m] = +c.value; return M; })));
}

// ----- slots on screen -----
const slotEntries = () => sched.map((e, i) => ({ e, i, min: slotMinute(e) })).sort((a, b) => a.min - b.min);
function slotMinute(e) { // minutes after 00:00 UTC, for ordering the tabs
  if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); return m ? +m[1] * 60 + +m[2] : 0; }
  const sc = schedSun || {}, base = e.kind === "sunrise" ? sc.sunrise : sc.sunset;
  return base ? (((Math.floor((base + e.off * 60) / 60)) % 1440) + 1440) % 1440 : (e.kind === "sunrise" ? 360 : 1080) + e.off;
}
function shortWhen(e) { // for the slot buttons: "23:00 UTC", "Sunset", "Sunrise +30"
  if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); if (!m) return e.time; const d = new Date(); d.setUTCHours(+m[1], +m[2], 0, 0); return `${hmLocal(d / 1000)}`; }
  const sc = schedSun || {}, base = e.kind === "sunrise" ? sc.sunrise : sc.sunset;
  return `${e.kind === "sunrise" ? "Sunrise" : "Sunset"}${e.off ? ` ${e.off > 0 ? "+" : "−"}${Math.abs(e.off)}` : ""}${base ? " " + hmLocal(base + e.off * 60) : ""}`;
}
function whenText(e) {
  if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); if (!m) return ""; const d = new Date(); d.setUTCHours(+m[1], +m[2], 0, 0); return `${e.time} UTC (${hmLocal(d / 1000)} your time)`; }
  const sc = schedSun || {}, base = e.kind === "sunrise" ? sc.sunrise : sc.sunset;
  const rel = `${e.kind === "sunrise" ? "Sunrise" : "Sunset"}${e.off ? ` ${e.off > 0 ? "+" : "−"} ${Math.abs(e.off)} min` : ""}`;
  return base ? `${rel} (today ${hmLocal(base + e.off * 60)} your time)` : rel;
}
/// The slot's start and end today (or the run that is on now), from the same events the timeline uses.
function slotSpan(i) {
  const now = Date.now() / 1000 + skew, ev = schedEvents(now - 86400, now + 2 * 86400);
  let pick = -1;
  for (let k = 0; k < ev.length; ++k) if (ev[k].i === i && (ev[k].t <= now || pick < 0)) { pick = k; if (ev[k].t > now) break; }
  if (pick < 0) return null;
  let end = null;
  for (let k = pick + 1; k < ev.length; ++k) if (ev[k].plan !== ev[pick].plan || ev[k].i !== i) { end = ev[k].t; break; }
  return { t0: ev[pick].t, t1: end || ev[pick].t + 86400 };
}
/// Turn start times inside a slot: Set 1 from the start, then a swap every N minutes from the first even minute.
function slotTurns(t0, t1, swap, max) {
  const out = [{ t: t0, set: 0 }];
  if (!swap) return out;
  const even = Math.ceil(t0 / 120) * 120;
  for (let k = 1; out.length < max; ++k) { const t = even + k * swap * 60; if (t >= t1) break; out.push({ t, set: k % 2 }); }
  return out;
}

function slotPlans(e) {
  const p1 = plans.find(p => p.name === e.plan), p2 = e.swap ? plans.find(p => p.name === e.plan2) : null;
  return [p1, p2];
}
function renderSlots() {
  const ents = slotEntries();
  if (selSlot >= sched.length) selSlot = Math.max(0, sched.length - 1);
  const sc = schedSun || {};
  $("slotTabs").innerHTML = ents.map(({ e, i }) => {
    const live = cfg && cfg.sched_on && sc.slot === i;
    return `<button type="button" class="slottab${i === selSlot ? " on" : ""}${e.skip ? " skip" : ""}" data-slot="${i}" style="border-left-color:${planColor(e.plan)}" title="${esc(whenText(e))}. ${e.skip ? "Switched off: never runs" : e.swap ? `Swaps every ${e.swap} min` : "One band set"}"><b>${esc(e.plan)}</b><span>${esc(shortWhen(e))}</span>${live ? `<span class="badge">On now</span>` : e.skip ? `<span class="badge off">Off</span>` : ""}${e.swap && !e.skip ? `<span>⇄ ${e.swap} min</span>` : ""}</button>`;
  }).join("") + `<button type="button" class="slottab add" id="slotAdd"${!canControl || plans.length >= MAX_PLAN_SLOTS || sched.length >= 12 ? " disabled" : ""}>+ Time slot</button>`;
  $("slotTabs").querySelectorAll("[data-slot]").forEach(b => b.addEventListener("click", () => { selSlot = +b.dataset.slot; selSet = 0; renderSlotsAll(); }));
  $("slotAdd").addEventListener("click", addSlot);
  $("slotEd").classList.toggle("hidden", !sched.length);
  $("slotNone").classList.toggle("hidden", !!sched.length);
  if (sched.length) renderSlotEd();
  renderLoose();
}
function renderSlotsAll() { renderSlots(); renderTimeline(); }

function renderSlotEd() {
  const e = sched[selSlot], [p1, p2] = slotPlans(e);
  if (!p1) { $("slotEd").innerHTML = `<p class="sub">This slot's band set "${esc(e.plan)}" is missing.</p>`; return; }
  if (!e.swap) selSet = 0;
  const P = [p1, p2], M = P.map(p => p ? setModel(p) : { bands: {}, extra: [] });
  const cur = M[selSet], other = e.swap ? M[1 - selSet] : { bands: {} };
  const chk = P.map(p => p ? planCheck(p) : null), ck = chk[selSet];
  const span = slotSpan(selSlot), sc = schedSun || {};
  const dis = canControl ? "" : " disabled";
  // band headers: two-part bar (in Set 1 / in Set 2) and the automatic tag
  const key = (m, b) => ((m.bands[b] || {}).ants || []).slice().sort().join("+");
  const tag = b => {
    if (((cur.bands[b] || {}).ants || []).length > 1) return ["SIDE BY SIDE", "#c9a6ff"];
    if (!e.swap || (!bandOn(M[0], b) && !bandOn(M[1], b))) return ["", ""];
    if (!bandOn(M[1], b)) return ["SET 1 ONLY", SET_COL[0]];
    if (!bandOn(M[0], b)) return ["SET 2 ONLY", SET_COL[1]];
    return key(M[0], b) === key(M[1], b) ? ["STAYS", "var(--text)"] : ["MOVES ANT", SET_COL[1]];
  };
  const head = b => {
    const [t, c] = tag(b), in1 = bandOn(M[0], b), in2 = e.swap && bandOn(M[1], b);
    const q = ck.r.iq.find(y => y.band === b);
    const iq = q ? `<span class="mxiq" title="${b} m comes from one IQ stream${q.ant ? " on " + esc(q.ant) : ""}: ${esc([...q.modes, q.cw ? "CW" : ""].filter(Boolean).join(", "))}">IQ</span>` : "";
    return [t, c, `<span class="bar2" title="${in1 && in2 ? "In both sets" : in1 ? "Set 1 only" : in2 ? "Set 2 only" : "Not used"}"><i class="${in1 ? "h1" : ""}"></i><i class="${in2 ? "h2" : ""}"></i></span>`, iq];
  };
  const grid = mxHtml(cur, { ck, set: selSet, dis, head, modeSub: "this set" });
  // turns
  const now = Date.now() / 1000 + skew, allDay = span && span.t1 - span.t0 >= 86400 - 60;
  let turns = span ? slotTurns(span.t0, span.t1, e.swap, 400) : [{ t: 0, set: 0 }];
  const curTurn = span && now >= span.t0 && now < span.t1 ? Math.max(0, turns.findIndex((t, k) => k + 1 >= turns.length || turns[k + 1].t > now)) : 0;
  const moreTurns = turns.length - curTurn > 10;
  turns = turns.slice(curTurn, curTurn + 10);
  const turnHtml = e.swap ? turns.map(t => `<div class="turn s${t.set + 1}${t.set !== selSet ? " dim" : ""}"><b>Set ${t.set + 1}</b><span>${t.t ? hmLocal(t.t) : ""}</span></div>`).join("") : "";
  const turnNote = e.swap ? `Set 1 and Set 2 take turns every ${e.swap} minutes${span && !allDay ? ` from ${hmLocal(span.t0)} until ${hmLocal(span.t1)} your time` : ", all day"}. Turns change on an even minute, in the gap between WSPR slots, so each set gets ${e.swap / 2} whole WSPR slot${e.swap === 2 ? "" : "s"} a turn, the changed bands included.${moreTurns ? ` The ${curTurn ? "next" : "first"} 10 turns are shown.` : ""}`
    : "This slot runs one band set the whole time. Pick a swap time to add a second set that takes turns with it.";
  // the three summary cards
  const r = ck.r, nb = MX_BANDS.filter(b => bandOn(cur, b)).length;
  const scuTxt = ck.used.length ? ck.used.map(a => ((cfg && cfg.scus) || 2) > 1 && ck.scu[a] ? `${a} on SCU ${ck.scu[a]}` : a).join(" · ") : "No antenna in use";
  const scuNote = !ck.ok && ck.why.includes("antenna") ? `Too many antennas: ${ck.why}.` : `${radioName() === "radio" ? "The radio" : "The " + radioName()} listens on ${(cfg && cfg.scus) || 2} antenna${((cfg && cfg.scus) || 2) === 1 ? "" : "s"} at once, one per SCU.${fixedAnts().length ? ` ${fixedAnts().join(", ")} is taken by ${(state && state.yours && state.yours.length) ? "your SmartSDR slices" : "APRS"}.` : ""}`;
  const rxTxt = `${r.pans} of ${MAX_PANS} in use`;
  const rxNote = ck.ok || ck.why.includes("antenna") ? `${nb} band${nb === 1 ? "" : "s"}: ${r.slices.length} slice${r.slices.length === 1 ? "" : "s"}${r.iq.length ? ` + ${r.iq.length} IQ stream${r.iq.length === 1 ? "" : "s"} (${r.iq.map(q => `${q.band} m${q.ant !== defAnt() || r.ants.length > 1 ? " " + q.ant : ""}`).join(", ")})` : ""}.${keptText() ? " Slices you keep are not counted." : ""}` : `Too many: ${ck.why}.`;
  let swTxt = "No swap", swNote = "Bands stay put for the whole slot.", swWarn = "";
  if (e.swap && p2) {
    const both = MX_BANDS.filter(b => bandOn(M[0], b) && bandOn(M[1], b) && key(M[0], b) === key(M[1], b) && JSON.stringify(M[0].bands[b].m) === JSON.stringify(M[1].bands[b].m));
    const ch = MX_BANDS.filter(b => (bandOn(M[0], b) || bandOn(M[1], b)) && !both.includes(b));
    const r1 = chk[0].r, r2 = chk[1].r;
    swTxt = `${ch.length} band${ch.length === 1 ? "" : "s"} change, ${both.length} stay`;
    swNote = `On air through every swap: ${both.map(b => b + " m").join(", ") || "none"}. Swapped: ${ch.filter(b => bandOn(M[0], b)).join(", ") || "none"} ⇄ ${ch.filter(b => bandOn(M[1], b)).join(", ") || "none"}.`;
    if (r1.slices.length !== r2.slices.length || r1.iq.length !== r2.iq.length)
      swWarn = `Set 1 needs ${r1.slices.length} slices + ${r1.iq.length} IQ, Set 2 ${r2.slices.length} + ${r2.iq.length}. With different counts every swap sets the radio up again (about 10 seconds without decoding). With the same counts, OctoSkim just retunes the receivers that change.`;
  }
  const sum = `<span class="ms${ck.why.includes("antenna") ? " warn" : ""}" title="${esc(scuNote)}">${esc(scuTxt)}</span>
    <span class="ms${!ck.ok && !ck.why.includes("antenna") ? " warn" : ""}" title="${esc(rxNote)}" style="${ck.ok ? "color:var(--ok)" : ""}"><b>${rxTxt.replace(" in use", "")}</b> receivers</span>
    <span class="ms" title="${esc(swNote)}">${esc(e.swap && p2 ? swTxt + " at each swap" : "No swap: bands stay put all slot")}</span>`;
  const ampB = ampBandOf(e), antWarn = [];
  for (let k = 0; k < (e.swap && p2 ? 2 : 1); ++k) {
    const m = M[k], ants = [...new Set(Object.values(m.bands).flatMap(x => x.ants))];
    antWarn.push(...antWarnings(ampB, ants, a => MX_BANDS.filter(b => ((m.bands[b] || {}).ants || []).includes(a)), e.amp ? chk[k].r : null, e.swap && p2 ? `Set ${k + 1}` : ""));
  }
  const iqSel = `<select id="slIq" title="IQ stream width for this set"${dis}>${[192000, 96000, 48000, 24000].map(v => `<option value="${v}"${v === (+P[selSet].iq_rate || 96000) ? " selected" : ""}>${v / 1000} kHz</option>`).join("")}</select>`;
  const nameOk = sched.filter(x => x.plan === e.plan).length > 1 ? `<div class="sub">This band set is also used by another time slot: changes here change both.</div>` : "";
  $("slotEd").innerHTML = `
    <div class="slhead">
      <label>Slot <input id="slName" maxlength="23" value="${esc(e.plan)}"${dis}></label>
      <label title="${esc(whenText(e))}${span && !allDay ? `, until ${hmLocal(span.t1)}` : span ? ", the only slot: runs all day" : ""}">Starts <select id="slKind"${dis}><option value="utc"${e.kind === "utc" ? " selected" : ""}>At UTC</option><option value="sunrise"${e.kind === "sunrise" ? " selected" : ""}>Sunrise</option><option value="sunset"${e.kind === "sunset" ? " selected" : ""}>Sunset</option></select></label>
      ${e.kind === "utc" ? `<input id="slTime" value="${esc(e.time || "00:00")}" placeholder="hh:mm" maxlength="5" style="width:64px" title="UTC time, 24-hour (e.g. 23:30)"${dis}>`
        : `<span><input id="slOff" type="number" min="-720" max="720" step="5" value="${e.off}" style="width:64px" title="Minutes after; a minus sign for before (e.g. -60)"${dis}> <span class="sub">min</span></span>`}
      <label title="${esc(turnNote)}">Swap <select id="slSwap"${dis}>${(SWAPS.includes(e.swap || 0) ? SWAPS : SWAPS.concat([e.swap]).sort((a, b) => a - b)).map(m => `<option value="${m}"${m === (e.swap || 0) ? " selected" : ""}>${m ? "every " + m + " min" : "No swap"}</option>`).join("")}</select></label>
      ${typeof modOn === "function" && modOn("amp") ? `<label title="The band the amplifier is set to in this slot. OctoSkim makes that band's slice the transmit slice, so the band data follows it.">Amp <select id="slAmp"${dis}><option value=""${e.amp ? "" : " selected"}>leave as is</option>${AMP_BANDS.map(b => `<option value="${b}"${b === e.amp ? " selected" : ""}>${b} m</option>`).join("")}</select></label>` : ""}
      <span class="chips">${[0, 1].map(k => `<button type="button" class="pchip${k === selSet ? " on" + (k ? "2" : "") : ""}" data-set="${k}"${k && !e.swap ? " disabled title=\"Pick a swap time first\"" : ""}>Set ${k + 1}${k && !e.swap ? " (off)" : ""}</button>`).join("")}</span>
      <span class="spacer" style="flex:1"></span>
      <button type="button" class="sw-btn small${e.skip ? "" : " on"}" id="slOnOff" aria-pressed="${!e.skip}" title="${e.skip ? "Switched off: this slot never runs and the slot before it carries on. Its bands are kept." : "Switch this slot off without losing its bands"}"${dis}><span class="sw"><i></i></span>${e.skip ? "Slot off" : "Slot on"}</button>
      <button type="button" class="small" id="slRun" title="Put this set's bands on the radio now"${dis}>Run set ${selSet + 1} now</button>
      <button type="button" class="small danger" id="slDel" title="Delete this time slot"${dis}>Delete</button>
    </div>${nameOk}
    ${e.swap ? `<div class="turns" title="${esc(turnNote)}">${turnHtml}</div>` : ""}
    <div class="mxwrap">${grid}
      <div class="mxtools">${sum}<span class="spacer" style="flex:1"></span><label class="sub">IQ width ${iqSel}</label><button type="button" class="small" id="slCopy" title="Fill this set with the bands OctoSkim runs now"${dis}>Copy what's running</button>${e.swap ? `<button type="button" class="small" id="slDup"${dis}>Copy Set ${2 - selSet} into Set ${selSet + 1}</button>` : ""}<button type="button" class="small" id="slClear"${dis}>Clear set</button><button type="button" class="qhelp" id="slLeg" title="What the colours and tags mean" aria-expanded="false">?</button></div>
      ${swWarn ? `<div class="sub" style="color:var(--warn);margin-top:6px">${esc(swWarn)}</div>` : ""}
      ${antWarn.length ? `<div class="sub antwarn" id="slAntWarn">${antWarn.map(w => `<div>${esc(w)}</div>`).join("")}</div>` : ""}
      <div class="mxlegend hidden" id="slLegend"><span><span class="bar2"><i class="h1"></i><i class="h2"></i></span><b>STAYS</b> in both sets, on air the whole time</span><span><span class="bar2"><i class="h1"></i><i></i></span><b>SET 1 ONLY</b></span><span><span class="bar2"><i></i><i class="h2"></i></span><b>SET 2 ONLY</b></span><span><b>SIDE BY SIDE</b>: one band on two antennas (WSPRnet gets the better copy)</span><span><b>MOVES ANT</b>: the band changes antenna at each swap</span><span><span class="mxiq">IQ</span> the band comes from one IQ stream (its modes and CW together) instead of a slice per mode</span><span>Hover the summary for details. ${esc(scuNote)}</span></div>
    </div>`;
  const ed = $("slotEd");
  mxBind(ed, editSet);
  ed.querySelectorAll("[data-set]").forEach(c => c.addEventListener("click", () => { selSet = +c.dataset.set; renderSlotEd(); }));
  $("slSwap").addEventListener("change", () => setSwap(+$("slSwap").value));
  if ($("slAmp")) $("slAmp").addEventListener("change", () => { e.amp = $("slAmp").value; renderSlotsAll(); saveSched(); });
  $("slLeg").addEventListener("click", () => { const l = $("slLegend"); l.classList.toggle("hidden"); $("slLeg").setAttribute("aria-expanded", !l.classList.contains("hidden")); });
  $("slName").addEventListener("change", () => renameSlot($("slName").value.trim()));
  $("slKind").addEventListener("change", () => { e.kind = $("slKind").value; if (e.kind === "utc" && !e.time) e.time = "00:00"; renderSlotsAll(); saveSchedSoon(); });
  if ($("slTime")) $("slTime").addEventListener("change", () => {
    const m = /^(\d{1,2}):?(\d{2})$/.exec($("slTime").value.trim());
    if (!m || +m[1] > 23 || +m[2] > 59) { toast("UTC time as hh:mm, 24-hour (e.g. 06:30)"); $("slTime").value = e.time; return; }
    e.time = m[1].padStart(2, "0") + ":" + m[2]; renderSlotsAll(); saveSchedSoon();
  });
  if ($("slOff")) $("slOff").addEventListener("change", () => { e.off = Math.max(-720, Math.min(720, Math.round(+$("slOff").value || 0))); renderSlotsAll(); saveSchedSoon(); });
  $("slRun").addEventListener("click", () => runPlan(plans.indexOf(P[selSet])));
  $("slDel").addEventListener("click", deleteSlot);
  $("slOnOff").addEventListener("click", () => {
    e.skip = !e.skip;
    if (!schedText().split(",").some(x => x && x[0] !== "!") && cfg && cfg.sched_on) { e.skip = false; toast("At least one time slot has to stay on while the schedule is on"); return; }
    renderSlotsAll(); saveSched(); toast(e.skip ? `"${e.plan}" is off: it keeps its bands but never runs` : `"${e.plan}" is on again`);
  });
  $("slCopy").addEventListener("click", () => cfg && editSet(() => setModel({ freqs: cfg.freqs || [], ants: cfg.ants || [], cw_bands: cfg.cw_bands || "", iq_rate: +cfg.iq_rate || 96000, lf630: cfg.lf630 || "", lf2200: cfg.lf2200 || "" }), true));
  if ($("slDup")) $("slDup").addEventListener("click", () => editSet(() => setModel(P[1 - selSet]), true));
  $("slClear").addEventListener("click", () => editSet(M => { M.bands = {}; M.extra = []; return M; }, true));
  $("slIq").addEventListener("change", () => editSet(M => { M.iq_rate = +$("slIq").value; return M; }));
}

/// Changes the set being edited through its matrix model; refuses what the radio can't run.
function editSet(fn, replace) {
  const e = sched[selSlot], name = selSet ? e.plan2 : e.plan, k = plans.findIndex(p => p.name === name);
  if (k < 0) return;
  const M = setModel(plans[k]), out = fn(M) || M;
  if (replace) out.iq_rate = out.iq_rate || plans[k].iq_rate;
  const p = modelPlan(name, out);
  const ck = planCheck(p);
  if (!ck.ok) { toast(`No room: ${ck.why}`); return; }
  if (!p.freqs.length && !cwTokens(p).length && !replace) { toast("A set needs at least one band"); }
  plans[k] = p;
  renderSlotsAll(); saveSchedSoon();
}
function toggleCell(M, b, a) {
  let x = M.bands[b];
  if (x && x.ants.includes(a)) { x.ants = x.ants.filter(y => y !== a); if (!x.ants.length) delete M.bands[b]; return M; }
  if (!x) { // a new band: the modes it has in Settings, else WSPR
    x = M.bands[b] = { ants: [], m: {}, lf: isLf(b) ? lfParse(cfg && cfg[LF_KEYS[b + "m"]]) : null };
    const row = bandRow(b), have = (cfg && cfg.freqs || []).filter(f => bandKeyOf(f) === b);
    if (!isLf(b)) { for (const f of have) x.m[modeOfFreq(f)] = true; if (!have.length) x.m.WSPR = true; }
    if (b === "60" && row) M.w60 = M.w60 || row[1];
  }
  x.ants.push(a);
  return M;
}
function toggleMode(M, b, m) {
  const x = M.bands[b]; if (!x) return M;
  if (m === "CW") x.m.CW = !x.m.CW;
  else if (isLf(b)) x.lf[m] = x.lf[m] ? 0 : (m === "w" ? true : m === "fw" ? 120 : 60);
  else x.m[m] = !x.m[m];
  if (!bandHasModes(x)) delete M.bands[b];
  return M;
}
function setSwap(m) {
  const e = sched[selSlot];
  if (m && !e.plan2) {
    let n = set2Name(e.plan);
    if (!plans.some(p => p.name === n)) {
      if (plans.length >= MAX_PLAN_SLOTS) { toast(`${MAX_PLAN_SLOTS} band sets at most`); return; }
      const p1 = plans.find(p => p.name === e.plan);
      plans.push({ ...p1, name: n, freqs: p1.freqs.slice(), ants: p1.ants.slice() });
    }
    e.plan2 = n;
  }
  e.swap = m;
  if (!m) selSet = 0; else if (!e.swapSeen) { selSet = 1; e.swapSeen = true; }
  renderSlotsAll(); saveSched();
}
function renameSlot(name) {
  const e = sched[selSlot], old = e.plan;
  if (name === old) return;
  if (!PLAN_NAME_RE.test(name) || /\|/.test(name)) { toast("A name: letters, digits, spaces and - _ . ' / (23 at most)"); renderSlotEd(); return; }
  if (plans.some(p => p.name === name)) { toast(`There is already a band set called ${name}`); renderSlotEd(); return; }
  const extra = {}, ren = (a, b) => { const p = plans.find(x => x.name === a); if (p) p.name = b; sched.forEach(x => { if (x.plan === a) x.plan = b; if (x.plan2 === a) x.plan2 = b; }); if (cfg && cfg.sched_plan === a) extra.sched_plan = b; };
  ren(old, name);
  if (e.plan2 === set2Name(old) && !plans.some(p => p.name === set2Name(name))) ren(e.plan2, set2Name(name));
  renderSlotsAll(); saveSched(extra);
}
function addSlot(fromPlan) {
  if (plans.length >= MAX_PLAN_SLOTS && !fromPlan) { toast(`${MAX_PLAN_SLOTS} band sets at most`); return; }
  if (sched.length >= 12) { toast("12 time slots at most"); return; }
  let name = typeof fromPlan === "string" ? fromPlan : "";
  if (!name) {
    for (let k = 1; ; ++k) { name = `Slot ${k}`; if (!plans.some(p => p.name === name)) break; }
    const base = cfg ? { freqs: (cfg.freqs || []).slice(), ants: (cfg.ants || []).slice(), cw_bands: cfg.cw_bands || "", iq_rate: +cfg.iq_rate || 96000, lf630: cfg.lf630 || "", lf2200: cfg.lf2200 || "" } : { freqs: [], ants: [], cw_bands: "", iq_rate: 96000 };
    plans.push({ name, ...base });
  }
  const used = new Set(sched.map(slotMinute));
  let h = 12; while (used.has(h * 60) && h < 23) ++h;
  sched.push({ kind: "utc", time: String(h).padStart(2, "0") + ":00", off: 0, plan: name, plan2: "", swap: 0 });
  selSlot = sched.length - 1; selSet = 0;
  renderSlotsAll(); saveSched();
  toast(typeof fromPlan === "string" ? `${name} is now a time slot at ${sched[selSlot].time} UTC` : `New time slot at ${sched[selSlot].time} UTC, starting from the bands running now`);
}
function deleteSlot() {
  const e = sched[selSlot];
  const others = sched.filter((x, i) => i !== selSlot);
  const gone = [e.plan, e.plan2].filter(n => n && !others.some(x => x.plan === n || x.plan2 === n));
  if (!confirm(`Delete time slot "${e.plan}"?` + (gone.length ? `\n\nIts band set${gone.length > 1 ? "s" : ""} (${gone.join(", ")}) go${gone.length > 1 ? "" : "es"} too.` : ""))) return;
  sched.splice(selSlot, 1);
  plans = plans.filter(p => !gone.includes(p.name));
  if (!schedText() && cfg && cfg.sched_on) { cfg.sched_on = false; toast("No time slots left, so the schedule is off"); }
  selSlot = 0; selSet = 0;
  renderSchedAll(); saveSched();
}
/// Band sets kept from older versions (or a set 2 after "No swap") that no time slot uses.
function renderLoose() {
  const used = new Set(sched.flatMap(e => [e.plan, e.swap ? e.plan2 : ""]));
  const loose = plans.map((p, i) => ({ p, i })).filter(x => !used.has(x.p.name));
  $("looseCard").classList.toggle("hidden", !loose.length);
  $("looseList").innerHTML = loose.map(({ p, i }) => `<div class="plan" style="border-left-color:${PLAN_COLORS[i % 8]}"><div class="ptop"><b>${esc(p.name)}</b>
    <span class="pbtn"><button type="button" class="small" data-lslot="${i}"${!canControl ? " disabled" : ""}>Add as time slot</button><button type="button" class="small" data-lrun="${i}"${!canControl ? " disabled" : ""}>Run now</button><button type="button" class="small danger" data-ldel="${i}"${!canControl ? " disabled" : ""}>Delete</button></span></div>
    <div class="psum">${planSummaryHtml(p)}</div></div>`).join("");
  $("looseList").querySelectorAll("[data-lslot]").forEach(b => b.addEventListener("click", () => addSlot(plans[+b.dataset.lslot].name)));
  $("looseList").querySelectorAll("[data-lrun]").forEach(b => b.addEventListener("click", () => runPlan(+b.dataset.lrun)));
  $("looseList").querySelectorAll("[data-ldel]").forEach(b => b.addEventListener("click", () => {
    const p = plans[+b.dataset.ldel];
    if (!confirm(`Delete band set "${p.name}"?`)) return;
    plans.splice(+b.dataset.ldel, 1); sched.forEach(e => { if (e.plan2 === p.name) e.plan2 = ""; });
    renderSchedAll(); saveSched();
  }));
}

/// The antenna comparison from side-by-side and moving bands (last hour of WSPR decodes).
async function renderCompare(force) {
  const now = Date.now();
  if (force || now - cmpAt > 30000) {
    cmpAt = now;
    try { cmpData = await (await fetch("/api/compare")).json(); } catch (e) { cmpData = null; }
  }
  const c = (cmpData && cmpData.compare) || [];
  $("cmpCard").classList.toggle("hidden", !c.length && !(cmpData && cmpData.merged));
  $("cmpBody").innerHTML = c.length ? `<table class="res"><thead><tr><th>Band</th><th>Antennas</th><th>Stations</th><th>Heard on both</th><th>Only on one</th><th>SNR on both</th><th>Same slot</th></tr></thead><tbody>` +
    c.map(x => `<tr><td>${esc(x.band)} m</td><td>${esc(x.a)} / ${esc(x.b)}</td><td>${x.stations_a} / ${x.stations_b}</td><td>${x.both}</td><td>${x.only_a} / ${x.only_b}</td>
      <td>${x.both ? `${x.diff > 0 ? esc(x.a) + " +" + x.diff : x.diff < 0 ? esc(x.b) + " +" + (-x.diff) : "even"} dB` : "–"}</td><td>${x.same_slot ? `${x.same_slot} spots, ${x.same_diff > 0 ? esc(x.a) + " +" + x.same_diff : x.same_diff < 0 ? esc(x.b) + " +" + (-x.same_diff) : "even"} dB` : "–"}</td></tr>`).join("") + `</tbody></table>`
    : `<p class="sub">No band has run on two antennas in the last hour.</p>`;
  $("cmpMerged").textContent = cmpData && cmpData.merged ? `${cmpData.merged} duplicate WSPR spot${cmpData.merged === 1 ? "" : "s"} merged (the better copy went to WSPRnet).` : "";
}
async function runPlan(i) {
  const p = plans[i], on = !!(cfg && cfg.sched_on);
  if (!p) return;
  let q = `Run band set "${p.name}" now?\n\nOctoSkim re-opens its slices on these bands, so decoding pauses for a few seconds.`;
  if (on) q += `\n\nThe schedule will be turned off, or it would switch back at the next even minute. Turn it on again when you want it.`;
  if (dirty) q += `\n\nUnsaved changes on the Settings page will be dropped.`;
  if (!confirm(q)) return;
  const r = await post("/api/plan/run", new URLSearchParams({ name: p.name, sched_off: on ? 1 : 0 }).toString());
  if (!r.ok) { toast(r.error || "Could not start the band set"); return; }
  clearDirty(); await loadConfig();
  toast(state && state.want_run ? `${p.name} is starting` : `${p.name} set: press Start to skim`);
  pollState();
}

$("schedToggle").addEventListener("click", async () => {
  if (!cfg) return;
  const on = !cfg.sched_on;
  if (on && !schedText()) { toast(`Add a time slot first`); return; }
  cfg.sched_on = on;
  renderSchedAll();
  if (!(await saveSched())) { cfg.sched_on = !on; renderSchedAll(); return; }
  toast(on ? "Schedule on: OctoSkim follows the time slots by itself" : "Schedule off: OctoSkim keeps the bands it has");
});

/// The schedule went on or off: Bands and slices and the CW bands become shown-only, or editable again.
function refreshBandsLock() {
  const k = schedDrives(), shown = sel => { const x = document.querySelector(sel); return x ? x.disabled : k; };
  if (typeof bandsM !== "undefined" && bandsM && shown("#bandGrid .mxc") !== (k || canControl === false)) updateBandCount();
  if (shown("#cwGrid label:not(.off) input") !== k && $("cwGrid").children.length) renderCwGrid();
}
/// The note at the top of Settings > Bands and slices (and CW skimmer) when the schedule or a band set put the bands there.
function renderPlanNote() {
  const el = $("planNote"), sp = cfg && cfg.sched_plan, p = plans.find(x => x.name === sp), lock = schedDrives();
  ["extra", "antenna", "iq_rate"].forEach(id => $(id).disabled = lock || canControl === false);
  $("cwSchedNote").classList.toggle("hidden", !lock);
  if (lock) {
    const sc = schedSun || {}, sw = sc.swap_min > 0 && sc.swap_next;
    const nxt = sw ? ` Its other set takes over at ${hmLocal(sc.swap_next)} your time (turns every ${sc.swap_min} minutes); this page follows.`
      : sc.next && sc.next_t ? ` It changes by itself at ${hmLocal(sc.next_t)} your time (${esc(sc.next)}).` : "";
    el.innerHTML = `<b>The schedule is on</b>, so it picks the bands: below is ${sp ? `band set <b>${esc(sp)}</b>, ` : ""}what runs now.${nxt} To change the bands, edit the time slot on the Schedule page, or turn the schedule off there to pick them here. <button type="button" class="small" data-go="sched">Edit on the Schedule page</button>`;
    el.classList.remove("hidden");
    return;
  }
  if (!sp || !p || !cfg.manage_slices) { el.classList.add("hidden"); return; }
  el.innerHTML = `These are band set <b>${esc(sp)}</b>'s bands${planMatchesCfg(p) ? "" : ", changed since"}. Time slots are kept on the <a href="#sched" data-go="sched">Schedule</a> page.`;
  el.classList.remove("hidden");
}

document.querySelectorAll('input[name="usemode"]').forEach(r => r.addEventListener("change", showMode));
$("keepBox").addEventListener("change", showMode);
$("mfToggle").addEventListener("click", () => setMf(!mfOn()));
$("useNote").addEventListener("click", e => { const a = e.target.closest("a[data-sec]"); if (a) { e.preventDefault(); showSec(a.dataset.sec); } });
$("extra").addEventListener("input", updateBandCount);
$("antenna").addEventListener("change", updateBandCount);

let dirty = false;
function markDirty(e) {
  if (e && e.target && e.target.dataset && e.target.dataset.local) return; // kept by the browser, not the settings file
  dirty = true; $("saveBar").classList.add("dirty"); $("saveMsg").textContent = "Unsaved changes: press Save and apply (Start also saves them).";
  const fs = e && e.target && e.target.closest ? e.target.closest("fieldset[data-sec]") : null;
  if (fs) { const b = document.querySelector(`#setNav [data-sec="${fs.dataset.sec}"]`); if (b) b.classList.add("chg"); }
}
function clearDirty() {
  dirty = false; $("saveBar").classList.remove("dirty");
  document.querySelectorAll("#setNav .chg").forEach(b => b.classList.remove("chg"));
}
// Settings: one section at a time, picked from the side menu (remembered on this device).
let setSec = localStorage.getItem("setSec") || "radio";
function showSec(sec) {
  if (sec === "adv") sec = "perf"; // Advanced was split in 0.35.0
  if (!document.querySelector(`#form fieldset[data-sec="${sec}"]`)) sec = "radio";
  setSec = sec; localStorage.setItem("setSec", sec);
  document.querySelectorAll("#form fieldset[data-sec]").forEach(f => f.classList.toggle("hidden", f.dataset.sec !== sec));
  document.querySelectorAll("#setNav [data-sec]").forEach(b => b.classList.toggle("on", b.dataset.sec === sec));
  if (sec === "ag") pollAgLive();
  // A new section starts at its top: one left scrolled half-way down a long section hid its first settings under the header
  const f = document.querySelector(`#form fieldset[data-sec="${sec}"]`), hdr = document.getElementById("topbar");
  if (f && f.getBoundingClientRect().top < (hdr ? hdr.getBoundingClientRect().bottom : 0)) window.scrollTo(0, Math.max(0, window.scrollY + f.getBoundingClientRect().top - (hdr ? hdr.offsetHeight : 0) - 12));
}
document.querySelectorAll("#setNav [data-sec]").forEach(b => b.addEventListener("click", () => {
  showSec(b.dataset.sec);
  history.replaceState(null, "", "#settings/" + b.dataset.sec);
}));
showSec(setSec);

// CW skimmer bands: tick up to 4. The hidden #cw_bands keeps the "20,17,15,10" text the settings file uses.
const CW_BANDS = ["2200", "630", "160", "80", "40", "30", "20", "17", "15", "12", "10", "6"], CW_MAX = 4;
// A token may name the band's antenna ("20/ANT2", from a time slot's matrix, 0.37.0): kept as it is.
function cwTokensRaw() { return $("cw_bands").value.split(",").map(x => x.trim()).filter(Boolean); }
function cwPicked() { return [...new Set(cwTokensRaw().map(x => x.split("/")[0].replace(/m$/i, "")).filter(x => CW_BANDS.includes(x)))]; }
// Amber note when IQ streams and WSPR slices are both on: measured on VE6KDX's 6700 (13-Dec), 8 slices + 4 IQ streams at
// 96 kHz lost ~15% of the audio in 85 ms blocks and WSPR fell from 25-30 decodes a slot to about 2; 8 slices + 1 IQ
// stream kept 99%.
function cwLoadWarn() {
  const el = $("cwWarn"); if (!el) return;
  const pl = bandsM ? formPlan() : { iq: cwPicked().map(b => ({ band: b, cw: true, modes: [] })), slices: [] };
  const iq = pl.iq.length;
  const fs = pl.slices.slice(0, MAX_SLICES).map(x => x.f);
  const nw = fs.filter(f => modeOfFreq(f) === "WSPR").length;
  const wide = +$("iq_rate").value >= 192000;
  let w = "";
  if (iq && fs.length >= 8 && (iq >= 2 || wide)) w = `${fs.length} slices + ${iq} IQ stream${iq === 1 ? "" : "s"}${wide ? " at 192 kHz" : ""}: expect the radio to drop audio${nw ? `, and the ${nw} WSPR slice${nw === 1 ? "" : "s"} to decode little (WSPR needs about 99% audio)` : ""}.`;
  else if (iq && wide && fs.length > 4) w = `192 kHz with ${fs.length} slices is a lot for the radio: try 96 kHz if audio drops.`;
  else if (iq && fs.length >= 8 && nw) w = `${fs.length} slices + 1 IQ stream is fine on a 6700 (99% audio measured). More IQ streams will cost WSPR decodes.`;
  el.textContent = w;
  el.style.color = /fine/.test(w) ? "var(--muted)" : "var(--warn)";
}
function renderCwGrid() {
  const picked = cwPicked(), lock = schedDrives();
  $("cwGrid").innerHTML = CW_BANDS.map(b => {
    const on = picked.includes(b), off = !on && picked.length >= CW_MAX;
    return `<label class="band${on ? " on" : ""}${off ? " off" : ""}" data-cw="${b}"><input type="checkbox"${on ? " checked" : ""}${off || lock ? " disabled" : ""}> ${b}m</label>`;
  }).join("");
  $("cwCount").textContent = picked.length ? `${picked.length} of ${CW_MAX} bands: ${picked.map(b => b + " m").join(", ")}` : `No CW skimming (tick up to ${CW_MAX} bands)`;
  cwLoadWarn();
  $("cwGrid").querySelectorAll("input").forEach(inp => inp.addEventListener("change", () => {
    const b = inp.closest("[data-cw]").dataset.cw;
    const key = t => t.split("/")[0].replace(/m$/i, "");
    let p = cwTokensRaw().filter(t => CW_BANDS.includes(key(t)) && key(t) !== b);
    if (inp.checked && new Set(p.map(key)).size < CW_MAX) p.push(b);
    p.sort((x, y) => +key(y) - +key(x)); // low bands first, like the WSPR grid
    $("cw_bands").value = p.join(",");
    renderCwGrid(); markDirty();
    if (bandsM) renderBandGrid(freqsFromForm(true), antsFromForm(true)); // the CW band shows in the Bands and slices matrix too
  }));
}
$("form").addEventListener("input", markDirty);
$("iq_rate").addEventListener("change", cwLoadWarn);
$("iq_auto").addEventListener("change", () => { updateBandCount(); cwLoadWarn(); });
$("form").addEventListener("change", markDirty);
$("wspr60").addEventListener("change", wspr60Changed);
$("grid").addEventListener("change", wspr60Changed); // Auto follows the grid
$("form").addEventListener("submit", e => { e.preventDefault(); saveSettings(); });
async function saveSettings(opt) {
  opt = opt || {};
  const manage = $("mManage").checked;
  const freqs = freqsFromForm();
  const aprsOn = $("aprs").checked;
  const lock = schedDrives(); // the schedule picks the bands: send none, so a swap since this page loaded is kept
  if (!opt.setup && manage && !lock && !freqs.length && !cwPicked().length && !aprsOn && !(+$("aprs_hf").value)) { showSec("bands"); $("saveMsg").textContent = freqsFromForm(true).length ? "No band is left for the modules that are on (the ticked bands belong to switched-off modules). Tick a band here, or switch a module back on." : "Pick at least one band, or a CW skimmer band."; return false; }
  if (manage && !lock && !antCheck().ok) { $("saveMsg").textContent = `The ${radioName()} can listen on ${antCheck().scus} antenna(s) at once (${antCheck().used.join(", ")}). ` + (aprsOn ? `APRS needs ${$("aprs_ant").value} for itself, so put the HF bands on one antenna, or turn APRS off.` : "Use fewer different antennas."); return false; }
  if (manage && !lock) {
    // Slices and IQ streams each need a panadapter; bands in an IQ stream take no slice (0.20.0).
    const pl = formPlan();
    const hfMhz = +$("aprs_hf").value, hfIq = hfMhz && pl.iq.some(x => x.band + "m" === bandOf(hfMhz));
    const ap = (aprsOn ? 1 : 0) + (hfMhz && !hfIq ? 1 : 0);
    if (pl.slices.length + ap > MAX_SLICES || pl.pans + ap > MAX_PANS) { $("saveMsg").textContent = `Too many for the ${radioName()}: ${pl.slices.length} slices${ap ? ` + ${ap} APRS slice${ap > 1 ? "s" : ""}` : ""} + ${pl.iq.length} IQ streams need ${pl.pans + ap} panadapters, ${keptLetters().length ? `only ${MAX_PANS} are left after the ${keptLetters().length} kept for you (Settings > Radio)` : `it has ${MAX_PANS}`}. Untick a band or two.`; return false; }
    if (freqs.length > 16) { $("saveMsg").textContent = "Tick 16 modes at most."; return false; }
  }
  const p = new URLSearchParams({
    host: $("host").value.trim(), station: $("stationIn").value.trim(), slices: $("slices").value.trim(),
    call: $("call").value.trim(), grid: $("grid").value.trim(), upload: $("upload").checked ? 1 : 0,
    psk: $("psk").checked ? 1 : 0, telnet_port: $("telnet_on").checked ? (+$("telnet_port").value || 7300) : 0,
    wsjtx_udp: $("wsjtx_on").checked ? ($("wsjtx_udp").value.trim() || "127.0.0.1:2237") : "",
    cluster: [...document.querySelectorAll(".clHost")].map(el => el.value.trim()).filter(Boolean).join(","), log_detail: $("log_detail").checked ? 1 : 0, save_wspr: $("save_wspr").value, wspr_deep: +$("wspr_deep").value, ftx_depth: +$("ftx_depth").value, wspr60: $("wspr60").value, cluster_call: $("cluster_call").value.trim().toUpperCase(), cluster_pan: $("cluster_pan").value,
    spot_color: $("spot_color").checked ? 1 : 0, adif_path: $("adif_path").value.trim(), lotw_path: $("lotw_path").value.trim(),
    n1mm_port: $("n1mm_on").checked ? (+$("n1mm_port").value || 12060) : 0,
    first_dax: $("first_dax").value, gain: $("gain").value, wspr_threads: +$("wspr_threads").value,
    autostart: $("autostart").checked ? 1 : 0, manage_slices: manage ? 1 : 0, antenna: $("antenna").value, keep_slice: useMode() === "share" ? (keptLetters() || "none") : (cfg.keep_slice || "none"), multiflex: mfOn() ? 1 : 0, stop_profile: $("stop_profile").value, standalone: $("standalone").checked ? 1 : 0, narrow_filter: $("narrow_filter").checked ? 1 : 0, mute_slices: $("mute_slices").checked ? 1 : 0, slice_agc: $("slice_agc").value, dsp_off: $("dsp_off").checked ? 1 : 0, wnb: $("wnb").checked ? 1 : 0, rfgain: rfgainFromForm(), light_display: $("light_display").checked ? 1 : 0, pan_zoom_khz: +$("pan_zoom_khz").value, remote_control: $("remote_control").checked ? 1 : 0, amp_mhz: $("amp_mhz").value || "0", cw_bands: $("cw_bands").value.replace(/m/gi, "").replace(/\s+/g, ""), iq_rate: $("iq_rate").value, iq_auto: $("iq_auto").checked ? 1 : 0, scp: $("scp").checked ? 1 : 0, ftx: $("ftx").checked ? 1 : 0,
    freqs: freqsFromForm(true).map(f => f.toFixed(6)).join(","), ants: antsFromForm(true).join(","),
    modules: modulesText(), setup_done: opt.setup || cfg.setup_done ? 1 : 0,
    lf630: lfToken("630m"), lf2200: lfToken("2200m"),
    aprs: aprsOn ? 1 : 0, aprs_mhz: $("aprs_mhz").value, aprs_hf: $("aprs_hf").value, aprs_ant: $("aprs_ant").value, igate: $("igate").checked ? 1 : 0,
    igate_call: $("igate_call").value.trim().toUpperCase(), igate_server: $("igate_server").value.trim() || "rotate.aprs2.net:14580",
    igate_beacon: $("igate_beacon").checked ? 1 : 0, igate_comment: $("igate_comment").value.trim(), position: $("position").value.trim(),
    ag: $("ag").checked ? 1 : 0, ag_host: $("ag_host").value.trim(), ag_map: [["A", $("agA").value], ["B", $("agB").value]].filter(([, v]) => v).map(([p, v]) => p + "=" + v).join(","),
    ant_info: antInfoFromForm()
  });
  if (lock) ["freqs", "ants", "cw_bands", "iq_rate", "lf630", "lf2200", "extra"].forEach(k => p.delete(k));
  const r = await post("/api/config", p.toString());
  $("saveMsg").textContent = r.ok ? (r.warning || (r.applied === "live" ? "Saved and applied. Nothing had to restart."
    : r.applied === "restart" ? "Saved. Setting up the slices again with the new settings…" : "Saved.")) : (r.error || "Could not save");
  if (r.ok) { clearDirty(); await loadConfig(); await checkControl(); decodes.forEach(d => d.km = cfg.grid ? distKm(cfg.grid, d.grid) : null); toast(r.applied === "live" ? "Applied without restarting" : "Settings applied"); }
  return r.ok;
}

