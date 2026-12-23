// ---------- Schedule tab: plans and when to switch ----------
// Plans and the schedule are saved on their own (POST /api/config with only the plan keys, which never restarts the
// radio session). Only "Run now" and the schedule itself change what the radio does.
let plans = [], sched = [], schedSun = null, peIdx = -1, peCw = [], schedSaveTimer = null;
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
const cwOf = p => (p.cw_bands || "").split(",").map(x => x.trim().replace(/m$/i, "")).filter(x => CW_BANDS.includes(x));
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
    const [when, plan] = e.split(">");
    const m = /^(sunrise|sunset)([+-]\d+)?$/.exec(when);
    return m ? { kind: m[1], off: +(m[2] || 0), time: "", plan } : { kind: "utc", time: when, off: 0, plan };
  });
}
const schedText = () => sched.filter(e => e.plan && plans.some(p => p.name === e.plan) && (e.kind !== "utc" || /^\d\d:\d\d$/.test(e.time)))
  .map(e => (e.kind === "utc" ? e.time : e.kind + (e.off ? (e.off > 0 ? "+" : "") + e.off : "")) + ">" + e.plan).join(",");

/// Saves the plans, the schedule and the on/off switch, and nothing else.
async function saveSched(extra) {
  clearTimeout(schedSaveTimer);
  const p = new URLSearchParams({ sched: schedText(), sched_on: cfg && cfg.sched_on ? 1 : 0, ...(extra || {}) });
  for (let i = 0; i < 8; ++i) p.set("plan" + (i + 1), plans[i] ? planText(plans[i]) : "");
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

function renderSchedAll() { renderSchedTop(); renderTimeline(); renderPlanList(); renderSched(); renderPlanNote(); }

function renderSchedTop() {
  const sc = schedSun || {}, on = !!(cfg && cfg.sched_on), manage = !!(cfg && cfg.manage_slices);
  const b = $("schedToggle");
  b.classList.toggle("on", on && manage); b.setAttribute("aria-pressed", on && manage ? "true" : "false");
  b.disabled = !canControl || !manage;
  $("schedToggleTxt").textContent = on && manage ? "Schedule on" : "Schedule off";
  let st, sub = "";
  if (!manage) { st = "The schedule needs OctoSkim to open its own slices"; sub = `Settings > Radio: "OctoSkim runs the radio" or "Share the radio with me".`; }
  else if (!plans.length) { st = "No plans yet"; sub = "Make a plan or two, add when to switch between them, then turn the schedule on."; }
  else if (!on) {
    st = "Off: OctoSkim keeps the bands it has" + (cfg.sched_plan && planMatchesCfg(plans.find(p => p.name === cfg.sched_plan) || { freqs: [] }) ? ` (plan ${cfg.sched_plan})` : "");
    sub = schedText() ? "Turn it on to switch plans automatically." : `Add a change under "When to switch", then turn it on.`;
  } else {
    st = sc.due && sc.due !== sc.plan ? `Switching to ${sc.due} at the next even minute` : `Running plan ${sc.plan || sc.due || "?"}`;
    sub = sc.next && sc.next !== sc.due ? `Next: ${sc.next} at ${hmLocal(sc.next_t)} your time (${hmUtc(sc.next_t)} UTC${/^sun/.test(sc.next_when || "") ? ", " + (/[+-]/.test(sc.next_when) ? sc.next_when.replace(/([+-])/, " $1") + " min" : sc.next_when) : ""}).` : "No other change due.";
  }
  $("schedStatus").textContent = st; $("schedSub").textContent = sub;
}

/// Plan changes over today (local midnight to midnight), with night shaded and a "now" line.
function schedEvents(t0, t1) {
  const sc = schedSun || {}, ev = [];
  const u0 = Math.floor(t0 / 86400) * 86400;
  for (let d = -2; d <= 2; ++d) for (const e of sched) {
    if (!plans.some(p => p.name === e.plan)) continue;
    let t;
    if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); if (!m) continue; t = u0 + d * 86400 + (+m[1]) * 3600 + (+m[2]) * 60; }
    else { const base = e.kind === "sunrise" ? sc.sunrise : sc.sunset; if (!base) continue; t = base + d * 86400 + e.off * 60; }
    if (t > t0 - 3 * 86400 && t < t1 + 86400) ev.push({ t, plan: e.plan });
  }
  return ev.sort((a, b) => a.t - b.t);
}
function renderTimeline() {
  const day = new Date(); day.setHours(0, 0, 0, 0);
  const t0 = day.getTime() / 1000, t1 = t0 + 86400, now = Date.now() / 1000 + skew;
  const pos = t => ((t - t0) / 86400 * 100).toFixed(3) + "%";
  const sc = schedSun || {}, on = !!(cfg && cfg.sched_on && cfg.manage_slices);
  const ev = schedEvents(t0, t1);
  let html = "";
  if (!ev.length) html = `<div class="empty">${plans.length ? `No changes yet: add one under "When to switch"` : "No plans yet"}</div>`;
  else {
    let cur = null;
    for (const e of ev) if (e.t <= t0) cur = e.plan;
    const pts = [{ t: t0, plan: cur || ev[ev.length - 1].plan }, ...ev.filter(e => e.t > t0 && e.t < t1)];
    pts.forEach((p, i) => {
      const end = i + 1 < pts.length ? pts[i + 1].t : t1;
      if (i + 1 < pts.length && pts[i + 1].plan === p.plan) { pts[i + 1].t = p.t; return; }
      const w = (end - p.t) / 864;
      html += `<div class="seg" style="left:${pos(p.t)};width:${w.toFixed(3)}%;background:${planColor(p.plan)}" title="${esc(p.plan)}: ${hmLocal(p.t)} to ${hmLocal(end)} your time">${w > 5 ? esc(p.plan) : ""}</div>`;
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
  $("tl").classList.toggle("off", !on);
  let ax = "";
  for (let h = 0; h <= 24; h += 3) {
    const t = t0 + h * 3600, edge = h === 0 ? "translateX(0)" : h === 24 ? "translateX(-100%)" : "";
    const mn = h % 6 ? " minor" : "", st = `left:${pos(t)};${edge ? "transform:" + edge : ""}`;
    ax += `<span class="l${mn}" style="${st}">${h === 24 ? "24:00" : hmLocal(t)}</span><span class="u${mn}" style="${st}">${hmUtc(t)} UTC</span>`;
  }
  $("tlAxis").innerHTML = ax;
  const used = [...new Set(ev.map(e => e.plan))];
  $("tlLegend").innerHTML = used.map(n => `<span><i style="background:${planColor(n)}"></i>${esc(n)}</span>`).join("") +
    (sc.sunrise ? `<span>☀ Sunrise ${hmLocal(sc.sunrise)}, sunset ${hmLocal(sc.sunset)} your time${cfg && cfg.grid ? " at " + esc(cfg.grid) : ""} (yellow lines; night shaded)</span>` : `<span>Sunrise and sunset need your grid (Settings > Reporting)</span>`);
  $("tlNote").textContent = on ? "your time, UTC below" : "Schedule off: this is what it would do";
}

function renderPlanList() {
  const running = cfg && cfg.sched_plan;
  $("planList").innerHTML = plans.length ? plans.map((p, i) => {
    const pl = iqPlan(p.freqs, p.ants, cwOf(p));
    const isRun = running === p.name, same = isRun && planMatchesCfg(p);
    const badge = !isRun ? "" : same ? `<span class="badge">Running now</span>`
      : `<span class="badge chgd" title="The running bands differ from this plan (changed in Settings, or the plan was edited since). Run now uses the saved plan.">Running, differs</span>`;
    const inSched = sched.some(e => e.plan === p.name);
    return `<div class="plan" style="border-left-color:${PLAN_COLORS[i % 8]}">
      <div class="ptop"><b>${esc(p.name)}</b>${badge}
        <span class="pbtn"><button type="button" class="small" data-ed="${i}">Edit</button><button type="button" class="small" data-run="${i}" title="Use this plan's bands on the radio now">Run now</button><button type="button" class="small danger" data-del="${i}" title="Delete this plan">Delete</button></span></div>
      <div class="psum">${planSummaryHtml(p)}</div>
      <div class="pmeta">${pl.slices.length} slice${pl.slices.length === 1 ? "" : "s"}${pl.iq.length ? ` + ${pl.iq.length} IQ stream${pl.iq.length === 1 ? "" : "s"}` : ""} · ${pl.pans} of ${MAX_PANS} panadapters${inSched ? "" : " · not in the schedule"}</div></div>`;
  }).join("") : `<p class="sub">No plans yet. Press "+ New plan". In the editor, "Copy what's running now" starts from your current bands.</p>`;
  $("planList").querySelectorAll("[data-ed]").forEach(b => b.addEventListener("click", () => openPlanEd(+b.dataset.ed)));
  $("planList").querySelectorAll("[data-run]").forEach(b => b.addEventListener("click", () => runPlan(+b.dataset.run)));
  $("planList").querySelectorAll("[data-del]").forEach(b => b.addEventListener("click", () => {
    const p = plans[+b.dataset.del], uses = sched.filter(e => e.plan === p.name).length;
    if (!confirm(`Delete plan "${p.name}"?` + (uses ? `\n\nIts ${uses} line${uses === 1 ? "" : "s"} in "When to switch" go too.` : ""))) return;
    plans.splice(+b.dataset.del, 1); sched = sched.filter(e => e.plan !== p.name);
    if (!schedText() && cfg) cfg.sched_on = false;
    saveSched(); renderSchedAll();
  }));
  $("planNew").disabled = !canControl || plans.length >= 8;
  $("planNew").title = plans.length >= 8 ? "8 plans at most" : "";
  if (!canControl) $("planList").querySelectorAll("button").forEach(b => b.disabled = true);
}

async function runPlan(i) {
  const p = plans[i], on = !!(cfg && cfg.sched_on);
  let q = `Run plan "${p.name}" now?\n\nOctoSkim re-opens its slices on this plan's bands, so decoding pauses for a few seconds.`;
  if (on) q += `\n\nThe schedule will be turned off, or it would switch back at the next even minute. Turn it on again when you want it.`;
  if (dirty) q += `\n\nUnsaved changes on the Settings page will be dropped.`;
  if (!confirm(q)) return;
  const r = await post("/api/plan/run", new URLSearchParams({ name: p.name, sched_off: on ? 1 : 0 }).toString());
  if (!r.ok) { toast(r.error || "Could not start the plan"); return; }
  clearDirty(); await loadConfig();
  toast(state && state.want_run ? `Plan ${p.name} is starting` : `Plan ${p.name} set: press Start to skim`);
  pollState();
}

function renderSched() {
  const opts = sel => plans.map(p => `<option ${p.name === sel ? "selected" : ""}>${esc(p.name)}</option>`).join("");
  const sc = schedSun || {};
  const whenTxt = e => {
    if (e.kind === "utc") { const m = /^(\d\d):(\d\d)$/.exec(e.time); if (!m) return ""; const d = new Date(); d.setUTCHours(+m[1], +m[2], 0, 0); return `${hmLocal(d / 1000)} your time`; }
    const base = e.kind === "sunrise" ? sc.sunrise : sc.sunset; return base ? `today ${hmLocal(base + e.off * 60)} your time` : "";
  };
  $("schedTable").querySelector("tbody").innerHTML = sched.length ? sched.map((e, i) => `<tr data-i="${i}">
    <td style="width:128px"><select data-k="kind"><option value="utc" ${e.kind === "utc" ? "selected" : ""}>At UTC</option><option value="sunrise" ${e.kind === "sunrise" ? "selected" : ""}>Sunrise</option><option value="sunset" ${e.kind === "sunset" ? "selected" : ""}>Sunset</option></select></td>
    <td style="width:190px">${e.kind === "utc" ? `<input data-k="time" value="${esc(e.time || "00:00")}" placeholder="hh:mm" maxlength="5" style="width:72px" title="UTC time, 24-hour (e.g. 23:30)">`
      : `<input data-k="off" type="number" min="-720" max="720" step="5" value="${e.off}" style="width:72px" title="Minutes after; a minus sign for before (e.g. -60)"> <span class="sub">min</span>`}<div class="when">${whenTxt(e)}</div></td>
    <td><span class="pdot" style="background:${planColor(e.plan)}"></span><select data-k="plan">${opts(e.plan)}</select></td>
    <td style="width:40px;text-align:right"><button type="button" class="small danger" data-rm="${i}" title="Remove this change">×</button></td></tr>`).join("")
    : `<tr><td class="sub">No changes yet.${plans.length ? ' Press "+ Add a change".' : ""}</td></tr>`;
  $("schedTable").querySelectorAll("tr[data-i]").forEach(tr => {
    const e = sched[+tr.dataset.i];
    tr.querySelectorAll("[data-k]").forEach(el => el.addEventListener("change", () => {
      const k = el.dataset.k;
      if (k === "time") {
        const m = /^(\d{1,2}):?(\d{2})$/.exec(el.value.trim());
        if (!m || +m[1] > 23 || +m[2] > 59) { toast("UTC time as hh:mm, 24-hour (e.g. 06:30)"); el.value = e.time; return; }
        el.value = m[1].padStart(2, "0") + ":" + m[2];
      }
      e[k] = k === "off" ? Math.max(-720, Math.min(720, Math.round(+el.value || 0))) : el.value;
      if (k === "kind" && e.kind === "utc" && !e.time) e.time = "00:00";
      renderSchedAll(); saveSchedSoon();
    }));
  });
  $("schedTable").querySelectorAll("[data-rm]").forEach(b => b.addEventListener("click", () => {
    sched.splice(+b.dataset.rm, 1);
    if (!schedText() && cfg && cfg.sched_on) { cfg.sched_on = false; toast("No changes left, so the schedule is off"); }
    renderSchedAll(); saveSched();
  }));
  $("schedAdd").disabled = !canControl || !plans.length || sched.length >= 12;
  if (!canControl) $("schedTable").querySelectorAll("input, select, button").forEach(el => el.disabled = true);
  const parts = [];
  if (sched.length >= 12) parts.push("12 changes at most.");
  if (!sc.sunrise) parts.push("Sunrise and sunset need your grid (Settings > Reporting).");
  $("schedInfo").textContent = parts.join(" ");
}
$("schedAdd").addEventListener("click", () => {
  if (!plans.length) { toast("Make a plan first"); return; }
  const used = new Set(sched.map(e => e.plan));
  sched.push({ kind: "utc", time: "12:00", off: 0, plan: (plans.find(p => !used.has(p.name)) || plans[0]).name });
  renderSchedAll(); saveSched();
});
$("schedToggle").addEventListener("click", async () => {
  if (!cfg) return;
  const on = !cfg.sched_on;
  if (on && !schedText()) { toast(`Add a change under "When to switch" first`); return; }
  cfg.sched_on = on;
  renderSchedAll();
  if (!(await saveSched())) { cfg.sched_on = !on; renderSchedAll(); return; }
  toast(on ? "Schedule on: OctoSkim switches plans by itself" : "Schedule off: OctoSkim keeps the bands it has");
});

/// The note at the top of Settings > Bands and slices when a plan put the bands there.
function renderPlanNote() {
  const el = $("planNote"), sp = cfg && cfg.sched_plan, p = plans.find(x => x.name === sp);
  if (!sp || !p || !cfg.manage_slices) { el.classList.add("hidden"); return; }
  const sc = schedSun || {};
  el.innerHTML = cfg.sched_on
    ? `These bands come from plan <b>${esc(sp)}</b> on the <a href="#sched" data-go="sched">schedule</a>. Changes saved here last until its next switch${sc.next && sc.next !== sp ? ` (${esc(sc.next)} at ${hmLocal(sc.next_t)} your time)` : ""}. To change the plan itself, edit it on the Schedule tab.`
    : `These are plan <b>${esc(sp)}</b>'s bands${planMatchesCfg(p) ? "" : ", changed since"}. Plans are kept on the <a href="#sched" data-go="sched">Schedule</a> tab.`;
  el.classList.remove("hidden");
}

// ----- plan editor (its own band grid: nothing here touches Settings or the radio) -----
let peLf = {}; // 630 m / 2200 m modes in the editor, kept while a tile is unticked
function peFreqs() {
  const f = chipsOn("peGrid").map(c => +c.dataset.f);
  for (const t of $("peExtra").value.split(/[ ,;]+/)) { const x = parseFloat(t); if (x > 0) f.push(x); }
  return f;
}
function peAnts() {
  const a = chipsOn("peGrid").map(c => c.closest(".band").querySelector(".bant").value);
  for (const t of $("peExtra").value.split(/[ ,;]+/)) { const x = parseFloat(t); if (x > 0) a.push((cfg && cfg.antenna) || "ANT1"); }
  return a;
}
function renderPeGrid(selected, ants) {
  const def = (cfg && cfg.antenna) || "ANT1";
  $("peGrid").innerHTML = BANDS.map(([n, ...fs]) => {
    let ant = def, any = false;
    const chips = fs.map((f, k) => {
      if (!f) return "";
      const i = selected.findIndex(x => Math.abs(x - f) < 0.0002);
      if (i >= 0) { any = true; if (ants && ants[i]) ant = ants[i]; }
      if (LF_KEYS[n] && k === 0) return lfChips(f, i >= 0, peLf[n]);
      return `<label class="mchip ${i >= 0 ? "on" : ""}" data-f="${f}" title="${MODES[k]} on ${f} MHz"><input type="checkbox" ${i >= 0 ? "checked" : ""} tabindex="-1">${MODES[k]}</label>`;
    }).join("");
    return `<div class="band ${any ? "on" : ""}${LF_KEYS[n] ? " lf" : ""}" data-band="${n}"><b>${n}</b><span class="mchips">${chips}</span>
      <select class="bant" title="Antenna for ${n}">${antOptions(ant)}</select></div>`;
  }).join("");
  $("peGrid").querySelectorAll(".mchip input").forEach(inp => inp.addEventListener("change", () => {
    const c = inp.closest(".mchip");
    if (inp.checked) {
      const pl = iqPlan(peFreqs(), peAnts(), peCw);
      if (pl.slices.length > MAX_SLICES || pl.pans > MAX_PANS) { inp.checked = false; toast(`No room: the ${radioName()} has ${MAX_PANS} panadapters (one per slice, one per IQ stream)`); return; }
    }
    c.classList.toggle("on", inp.checked);
    const tile = c.closest(".band"); tile.classList.toggle("on", !!tile.querySelector(".mchip.on"));
    if (c.dataset.lf) peLfRemember();
    peUpdate();
  }));
  $("peGrid").querySelectorAll(".bant").forEach(sl => sl.addEventListener("change", peUpdate));
  $("peGrid").querySelectorAll("select.lfper").forEach(sl => sl.addEventListener("change", peLfRemember));
  const extra = selected.filter(x => !BANDS.some(([, ...fs]) => fs.some(f => f && Math.abs(x - f) < 0.0002)));
  $("peExtra").value = extra.map(x => x.toFixed(6)).join(", ");
}
function renderPeCw() {
  $("peCw").innerHTML = CW_BANDS.map(b => {
    const on = peCw.includes(b), off = !on && peCw.length >= CW_MAX;
    return `<label class="band${on ? " on" : ""}${off ? " off" : ""}" data-cw="${b}"><input type="checkbox"${on ? " checked" : ""}${off ? " disabled" : ""}> ${b}m</label>`;
  }).join("");
  $("peCw").querySelectorAll("input").forEach(inp => inp.addEventListener("change", () => {
    const b = inp.closest("[data-cw]").dataset.cw;
    peCw = peCw.filter(x => x !== b);
    if (inp.checked && peCw.length < CW_MAX) peCw.push(b);
    peCw.sort((x, y) => +y - +x);
    renderPeCw(); peUpdate();
  }));
}
function peUpdate() {
  const fs = peFreqs(), ants = peAnts(), pl = iqPlan(fs, ants, peCw);
  const by = {}; pl.slices.forEach(f => { const m = modeOfFreq(f); by[m] = (by[m] || 0) + 1; });
  const mix = MODES.filter(m => by[m]).map(m => `${by[m]} ${m}`).join(", ");
  let t = `${pl.slices.length} slice${pl.slices.length === 1 ? "" : "s"}${mix ? ` (${mix})` : ""}`;
  if (pl.iq.length) t += ` + ${pl.iq.length} IQ stream${pl.iq.length === 1 ? "" : "s"} (${pl.iq.map(p => `${p.band} m ${[...p.modes, ...(p.cw ? ["CW"] : [])].join("+")}`).join(", ")})`;
  t += ` = ${pl.pans} of ${MAX_PANS} panadapters`;
  const used = [...new Set([...pl.sliceAnts.slice(0, MAX_SLICES), ...pl.iq.map(p => p.ant)].filter(Boolean))], scus = (cfg && cfg.scus) || 2;
  if (used.length) t += ` · Antennas: ${used.join(", ")}`;
  const bad = pl.slices.length > MAX_SLICES || pl.pans > MAX_PANS || used.length > scus;
  if (used.length > scus) t += ` (the radio listens on ${scus} at once)`;
  $("peCount").textContent = t; $("peCount").style.color = bad ? "var(--bad)" : "";
  document.querySelectorAll("#peGrid .band").forEach(tile => {
    const key = tile.querySelector("b").textContent.replace(/m$/, "");
    const p = pl.iq.find(x => x.band === key && x.modes.length);
    let tag = tile.querySelector(".iqtag");
    if (p && !tag) { tag = document.createElement("span"); tag.className = "iqtag"; tile.insertBefore(tag, tile.querySelector(".bant")); }
    if (tag) { tag.textContent = p ? "IQ" : ""; tag.style.display = p ? "" : "none"; }
  });
  $("peMsg").textContent = "";
  return { pl, bad, fs, ants };
}
function peLfRemember() { for (const n in LF_KEYS) if (document.querySelector(`#peGrid .band[data-band="${n}"] .mchip.on`)) peLf[n] = lfParse(lfToken(n, "peGrid")); }
function peFill(p) { peLf = {}; for (const n in LF_KEYS) peLf[n] = planLf(p, n); peCw = cwOf(p); renderPeGrid(p.freqs, p.ants); renderPeCw(); $("peIq").value = String(p.iq_rate || 96000); peUpdate(); }
function openPlanEd(i) {
  peIdx = i;
  const p = i >= 0 ? plans[i] : { name: "", freqs: [], ants: [], cw_bands: "", iq_rate: +(cfg && cfg.iq_rate) || 96000 };
  $("peTitle").textContent = i >= 0 ? `Edit plan ${p.name}` : "New plan";
  $("peName").value = p.name;
  peFill(p);
  $("planEd").classList.remove("hidden");
  $("peName").focus();
}
const closePlanEd = () => $("planEd").classList.add("hidden");
$("planNew").addEventListener("click", () => { if (plans.length >= 8) { toast("8 plans at most"); return; } openPlanEd(-1); });
$("peCancel").addEventListener("click", closePlanEd);
$("planEd").addEventListener("keydown", e => { if (e.key === "Escape") closePlanEd(); });
$("peCopy").addEventListener("click", () => cfg && peFill({ freqs: cfg.freqs || [], ants: cfg.ants || [], cw_bands: cfg.cw_bands || "", iq_rate: cfg.iq_rate, lf630: cfg.lf630 || "", lf2200: cfg.lf2200 || "" }));
$("peClear").addEventListener("click", () => peFill({ freqs: [], ants: [], cw_bands: "", iq_rate: +$("peIq").value }));
$("peExtra").addEventListener("input", peUpdate);
$("peSave").addEventListener("click", async () => {
  const name = $("peName").value.trim(), { bad, fs, ants } = peUpdate();
  const msg = t => { $("peMsg").textContent = t; $("peMsg").style.color = "var(--bad)"; };
  if (!PLAN_NAME_RE.test(name)) return msg("Give the plan a name: letters, digits, spaces and - _ . ' / (23 at most).");
  if (plans.some((p, k) => p.name === name && k !== peIdx)) return msg(`There is already a plan called ${name}.`);
  if (!fs.length && !peCw.length) return msg("Tick at least one band.");
  if (fs.length > 16) return msg("16 modes at most.");
  if (bad) return msg("Too much for the radio: see the line above.");
  const lfOf = n => { const on = document.querySelector(`#peGrid .band[data-band="${n}"] .mchip.on`); const l = on ? lfParse(lfToken(n, "peGrid")) : peLf[n]; return lfText(l); };
  const p = { name, freqs: fs, ants: ants.slice(0, fs.length), cw_bands: peCw.join(","), iq_rate: +$("peIq").value || 96000, lf630: lfOf("630m"), lf2200: lfOf("2200m") };
  const extra = {};
  if (peIdx >= 0) {
    const old = plans[peIdx].name;
    if (old !== name) { sched.forEach(e => { if (e.plan === old) e.plan = name; }); if (cfg && cfg.sched_plan === old) extra.sched_plan = name; }
    plans[peIdx] = p;
  } else plans.push(p);
  if (!(await saveSched(extra))) return;
  closePlanEd(); renderSchedAll();
  const running = cfg && cfg.sched_plan === name && !planMatchesCfg(p);
  toast(running ? `Plan ${name} saved. It's the plan in use: "Run now" puts the changes on the radio.` : `Plan ${name} saved`);
});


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
}
document.querySelectorAll("#setNav [data-sec]").forEach(b => b.addEventListener("click", () => {
  showSec(b.dataset.sec);
  history.replaceState(null, "", "#settings/" + b.dataset.sec);
}));
showSec(setSec);

// CW skimmer bands: tick up to 4. The hidden #cw_bands keeps the "20,17,15,10" text the settings file uses.
const CW_BANDS = ["2200", "630", "160", "80", "40", "30", "20", "17", "15", "12", "10", "6"], CW_MAX = 4;
function cwPicked() { return $("cw_bands").value.split(",").map(x => x.trim().replace(/m$/i, "")).filter(x => CW_BANDS.includes(x)); }
// Amber note when IQ streams and WSPR slices are both on: measured on VE6KDX's 6700 (13-Dec), 8 slices + 4 IQ streams at
// 96 kHz lost ~15% of the audio in 85 ms blocks and WSPR fell from 25-30 decodes a slot to about 2; 8 slices + 1 IQ
// stream kept 99%.
function cwLoadWarn() {
  const el = $("cwWarn"); if (!el) return;
  const pl = $("bandGrid").children.length ? iqPlan(freqsFromForm(), antsFromForm()) : { iq: cwPicked().map(b => ({ band: b, cw: true, modes: [] })), slices: [] };
  const iq = pl.iq.length;
  const fs = pl.slices.slice(0, MAX_SLICES);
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
  const picked = cwPicked();
  $("cwGrid").innerHTML = CW_BANDS.map(b => {
    const on = picked.includes(b), off = !on && picked.length >= CW_MAX;
    return `<label class="band${on ? " on" : ""}${off ? " off" : ""}" data-cw="${b}"><input type="checkbox"${on ? " checked" : ""}${off ? " disabled" : ""}> ${b}m</label>`;
  }).join("");
  $("cwCount").textContent = picked.length ? `${picked.length} of ${CW_MAX} bands: ${picked.map(b => b + " m").join(", ")}` : `No CW skimming (tick up to ${CW_MAX} bands)`;
  cwLoadWarn();
  $("cwGrid").querySelectorAll("input").forEach(inp => inp.addEventListener("change", () => {
    const b = inp.closest("[data-cw]").dataset.cw;
    let p = cwPicked().filter(x => x !== b);
    if (inp.checked && p.length < CW_MAX) p.push(b);
    p.sort((x, y) => +y - +x); // low bands first, like the WSPR grid
    $("cw_bands").value = p.join(",");
    renderCwGrid(); markDirty();
    if ($("bandGrid").children.length) updateBandCount();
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
  if (!opt.setup && manage && !freqs.length && !cwPicked().length && !aprsOn && !(+$("aprs_hf").value)) { showSec("bands"); $("saveMsg").textContent = freqsFromForm(true).length ? "No band is left for the modules that are on (the ticked bands belong to switched-off modules). Tick a band here, or switch a module back on." : "Pick at least one band, or a CW skimmer band."; return false; }
  if (manage && !antCheck().ok) { $("saveMsg").textContent = `The ${radioName()} can listen on ${antCheck().scus} antenna(s) at once (${antCheck().used.join(", ")}). ` + (aprsOn ? `APRS needs ${$("aprs_ant").value} for itself, so put the HF bands on one antenna, or turn APRS off.` : "Use fewer different antennas."); return false; }
  if (manage) {
    // Slices and IQ streams each need a panadapter; bands in an IQ stream take no slice (0.20.0).
    const pl = iqPlan(freqs, antsFromForm());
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
    ag: $("ag").checked ? 1 : 0, ag_host: $("ag_host").value.trim(), ag_map: [["A", $("agA").value], ["B", $("agB").value]].filter(([, v]) => v).map(([p, v]) => p + "=" + v).join(",")
  });
  const r = await post("/api/config", p.toString());
  $("saveMsg").textContent = r.ok ? (r.warning || (r.applied === "live" ? "Saved and applied. Nothing had to restart."
    : r.applied === "restart" ? "Saved. Setting up the slices again with the new settings…" : "Saved.")) : (r.error || "Could not save");
  if (r.ok) { clearDirty(); await loadConfig(); await checkControl(); decodes.forEach(d => d.km = cfg.grid ? distKm(cfg.grid, d.grid) : null); toast(r.applied === "live" ? "Applied without restarting" : "Settings applied"); }
  return r.ok;
}

