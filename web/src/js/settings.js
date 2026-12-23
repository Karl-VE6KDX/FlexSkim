// ---------- settings ----------
// One slice per frequency: on 630/2200 m the WSPR, FST4W and FST4 chips share the WSPR dial (0.26.0).
// all = also the chips of switched-off modules (kept in the settings file; the server leaves them out of the run).
function chipsOn(grid, all) {
  const seen = new Set();
  return [...$(grid).querySelectorAll(".mchip.on")].filter(c => (all || !c.classList.contains("modoff")) && !seen.has(c.dataset.f) && seen.add(c.dataset.f));
}
function antsFromForm(all) {
  const a = chipsOn("bandGrid", all).map(c => c.closest(".band").querySelector(".bant").value);
  for (const t of $("extra").value.split(/[ ,;]+/)) { const x = parseFloat(t); if (x > 0) a.push($("antenna").value); }
  return a;
}
function antCheck() {
  const pl = iqPlan(freqsFromForm(), antsFromForm());
  const aprsAnt = $("aprs") && $("aprs").checked ? [$("aprs_ant").value || "XVTR"] : [];
  const used = [...new Set([...pl.sliceAnts.slice(0, MAX_SLICES), ...pl.iq.map(p => p.ant), ...aprsAnt].filter(Boolean))];
  const scus = (cfg && cfg.scus) || 2;
  return { used, scus, ok: used.length <= scus };
}
function freqsFromForm(all) {
  const f = chipsOn("bandGrid", all).map(c => +c.dataset.f);
  for (const t of $("extra").value.split(/[ ,;]+/)) { const x = parseFloat(t); if (x > 0) f.push(x); }
  return f;
}

function renderAmp(sel) {
  const el = $("amp_mhz");
  if (sel === undefined) sel = +el.value || 0;
  const fs = freqsFromForm();
  let opts = `<option value="0">No TX slice</option>` + fs.map(f => `<option value="${f.toFixed(6)}">${bandOf(f)} (${f.toFixed(4)} MHz)</option>`).join("");
  const hit = fs.find(f => Math.abs(f - sel) < 0.05);
  if (sel > 0 && hit === undefined) opts += `<option value="${(+sel).toFixed(6)}">${bandOf(+sel)} (not being skimmed)</option>`;
  el.innerHTML = opts;
  el.value = sel > 0 ? (hit !== undefined ? hit : +sel).toFixed(6) : "0";
}
// Which ticked frequencies OctoSkim takes from an IQ stream and which get a slice (same rule as plan_iq_bands in
// main.c): a CW band takes every mode ticked on it; another band with 2+ modes ticked gets its own stream while
// fewer than 4 streams are used; the rest are slices. Each slice and each stream needs a panadapter (the radio has as
// many as slices: 2, 4 or 8), except a CW-only stream on a band that also has a slice, which shares that slice's.
let IQ_MAX = 4, MAX_PANS = 8;
const IQ_BANDS = ["160", "80", "60", "40", "30", "20", "17", "15", "12", "10", "6"]; // CW bands + 60 m (digital only, 0.28.0)
function bandKeyOf(f) {
  for (const b of BANDS) if (b.slice(1).some(x => x && Math.abs(x - f) < 0.0002)) return b[0].replace(/m$/, "");
  return bandOf(f) === "60m" ? "60" : null; // 60m WSPR may be on either dial (5.2872 / 5.3647)
}
function iqPlan(freqs, ants, cwList) {
  const auto = $("iq_auto") ? $("iq_auto").checked : true;
  const iq = (cwList || cwPicked()).map(b => ({ band: b, cw: true, modes: [], ant: ($("antenna") && $("antenna").value) || "ANT1", antSet: false }));
  const slices = [], sliceAnts = [];
  freqs.forEach((f, i) => {
    const b = auto ? bandKeyOf(f) : null;
    let p = b ? iq.find(x => x.band === b) : null;
    const same = b ? freqs.filter(x => bandKeyOf(x) === b).length : 0;
    if (b && !p && same >= 2 && IQ_BANDS.includes(b) && iq.length < IQ_MAX) { p = { band: b, cw: false, modes: [], ant: ants[i], antSet: true }; iq.push(p); }
    if (!p || !IQ_BANDS.includes(b)) { slices.push(f); sliceAnts.push(ants[i]); return; }
    if (!p.antSet) { p.ant = ants[i]; p.antSet = true; }
    p.modes.push(modeOfFreq(f));
  });
  const shared = iq.filter(p => p.cw && !p.modes.length && slices.some(f => bandOf(f) === p.band + "m")).length;
  return { iq, slices, sliceAnts, pans: slices.length + iq.length - shared };
}
function updateBandCount() {
  renderAmp();
  const fs = freqsFromForm(), pl = iqPlan(fs, antsFromForm());
  // 630/2200 m slices can also run FST4W/FST4: name them by band ("630m WSPR+FST4W"), not as plain WSPR slices
  const byMode = {}, lfNames = [];
  pl.slices.forEach(f => {
    const b = bandOf(f);
    if (LF_KEYS[b] && document.querySelector(`#bandGrid .band[data-band="${b}"]`)) {
      const st = lfParse(lfToken(b));
      lfNames.push(b + " " + [st.w && "WSPR", st.fw && "FST4W", st.f && "FST4"].filter(Boolean).join("+"));
      return;
    }
    const m = modeOfFreq(f); byMode[m] = (byMode[m] || 0) + 1;
  });
  const mix = MODES.filter(m => byMode[m]).map(m => `${byMode[m]} ${m}`).concat(lfNames).join(", ");
  const n = pl.slices.length;
  let t = `${n} slice${n === 1 ? "" : "s"}${mix ? ` (${mix})` : ""}`;
  // name every IQ stream, CW-only ones too: they come from the CW skimmer section (8600M tester, 21-Dec)
  if (pl.iq.length) t += ` + ${pl.iq.length} IQ stream${pl.iq.length === 1 ? "" : "s"} (${pl.iq.map(p => `${p.band} m ${[...p.modes, p.cw ? "CW" : ""].filter(Boolean).join("+")}`).join(", ")})`;
  const kept = keptLetters();
  t += (kept ? ` = ${pl.pans} of the ${MAX_PANS} panadapters left for OctoSkim (${kept.split("").join(", ")} kept for you)` : ` = ${pl.pans} of ${MAX_PANS} panadapters`) + (kept ? "" : cfg && cfg.radio_model ? ` (${cfg.radio_model})` : "");
  const over = n > MAX_SLICES || pl.pans > MAX_PANS;
  if (over) t += `. Too many: ${kept ? "OctoSkim has" : "the radio has"} ${MAX_PANS} panadapters (one per slice, one per IQ stream); the last bands won't open. Untick a mode here${pl.iq.some(p => p.cw) ? " or a band under CW skimmer" : ""}.`;
  $("bandCount").textContent = t;
  const ac = antCheck();
  if (ac.used.length) $("bandCount").textContent += ` · Antennas: ${ac.used.join(", ")} (${ac.used.length} of ${ac.scus} receiver${ac.scus === 1 ? "" : "s"})`;
  if (!ac.ok) $("bandCount").textContent += ". Too many antennas: each receiver listens on one antenna.";
  $("bandCount").style.color = over || !ac.ok ? "var(--bad)" : "var(--muted)";
  renderCapBar(kept.length, n, Math.max(0, pl.pans - n), over);
  // Tag the band tiles that will come from an IQ stream.
  document.querySelectorAll("#bandGrid .band").forEach(tile => {
    const key = tile.querySelector("b").textContent.replace(/m$/, "");
    const p = pl.iq.find(x => x.band === key && x.modes.length);
    let tag = tile.querySelector(".iqtag");
    if (p && !tag) { tag = document.createElement("span"); tag.className = "iqtag"; tile.insertBefore(tag, tile.querySelector(".bant")); }
    if (tag) { tag.textContent = p ? "IQ" : ""; tag.title = p ? `${key} m comes from one IQ stream (no slices): ${p.modes.join(", ")}${p.cw ? ", CW" : ""}` : ""; tag.style.display = p ? "" : "none"; }
  });
}

// Radio capacity bar (0.35.0): the radio's panadapters (one per slice or IQ stream) as boxes: yours, OctoSkim's
// slices, OctoSkim's IQ streams, free. Green while there is room, amber when full, red when bands won't fit.
function renderCapBar(kept, slices, iq, over) {
  const total = RADIO_SLICES || 8, used = kept + slices + iq, free = Math.max(0, total - used);
  const box = (cls, t) => `<i class="${cls}" title="${t}"></i>`;
  let h = "";
  for (let i = 0; i < kept; i++) h += box("k", "Kept for you");
  for (let i = 0; i < slices; i++) h += box("s", "An OctoSkim slice");
  for (let i = 0; i < iq; i++) h += box("q", "An OctoSkim IQ stream");
  for (let i = 0; i < free; i++) h += box("f", "Free");
  for (let i = total; i < used; i++) h += box("x", "Won't fit");
  const st = over ? "over" : free === 0 ? "full" : "room";
  const word = over ? "Too many: the last bands won't open" : free === 0 ? "Full" : `${free} free`;
  $("capBar").className = "capbar " + st;
  $("capBar").innerHTML = `<span class="capl">Radio receivers</span><span class="capboxes">${h}</span><span class="capw">${word}</span>
    <span class="capkey">${kept ? '<i class="k"></i>yours ' : ""}<i class="s"></i>slices <i class="q"></i>IQ streams <i class="f"></i>free</span>`;
}

let profileList = "";
function renderProfiles(sel) {
  const names = profileList.split("^").map(x => x.trim()).filter(x => x && x !== "OctoSkim saved layout");
  if (sel && sel !== "*saved*" && !names.includes(sel)) names.push(sel);
  $("stop_profile").innerHTML = `<option value="">Don't load a profile</option><option value="*saved*">My layout from before OctoSkim started</option>` +
    names.map(n => `<option value="${esc(n)}">${esc(n)}</option>`).join("");
  $("stop_profile").value = sel || "";
}
function antList() {
  const l = (cfg && cfg.ant_list ? cfg.ant_list.split(",") : ["ANT1", "ANT2", "RX_A", "RX_B"]).filter(Boolean);
  return l.filter(a => a !== "XVTR");
}
// Preamp (rfgain) per antenna (0.28.1): config rfgain = "ANT1:10,RX_B:0"; an antenna not listed is left to the radio.
// The radio's own range when it has told us ("display pan rfgain_info"), else the 6700's: -10 to +40 dB.
const rfgSteps = () => { const r = state && state.preamp_range; if (r && r[2] > 0 && r[1] > r[0] && (r[1] - r[0]) / r[2] <= 12) { const o = []; for (let g = r[0]; g <= r[1]; g += r[2]) o.push(g); return o; } return [-10, 0, 10, 20, 30, 40]; };
function renderRfgain(v) {
  const RFG_STEPS = rfgSteps();
  const want = Object.fromEntries((v || "").split(",").filter(Boolean).map(t => t.split(":")).map(([a, g]) => [a, +g]));
  const ants = (cfg && cfg.ant_list ? cfg.ant_list.split(",") : ["ANT1", "ANT2", "RX_A", "RX_B"]).filter(Boolean);
  $("rfgainBox").innerHTML = ants.map(a => `<label>${esc(a)} <select data-ant="${esc(a)}"><option value="">As is</option>${RFG_STEPS.map(s => `<option value="${s}" ${want[a] === s ? "selected" : ""}>${s > 0 ? "+" : ""}${s} dB</option>`).join("")}</select></label>`).join("");
  $("rfgainBox").querySelectorAll("select").forEach(s => s.addEventListener("change", markDirty));
}
const rfgainFromForm = () => [...document.querySelectorAll("#rfgainBox select")].filter(s => s.value !== "").map(s => `${s.dataset.ant}:${s.value}`).join(",");
function antOptions(sel) {
  const l = antList();
  if (sel && !l.includes(sel)) l.push(sel);
  return l.map(a => `<option ${a === sel ? "selected" : ""}>${a}</option>`).join("");
}
/// 60m WSPR dial in the band chips: the setting, or by grid like the server (field A-H = the Americas).
function wspr60Of(sel, grid) { if (sel) return +sel; const f = (grid || "").toUpperCase()[0]; return f >= "A" && f <= "H" ? 5.3647 : 5.2872; }
function setWspr60(mhz) { const b = BANDS.find(x => x[0] === "60m"); if (b) b[1] = mhz; if ($("wspr60Now")) $("wspr60Now").textContent = mhz.toFixed(4); }
/// The 60m setting or grid changed: move a ticked 60m WSPR chip to the new dial and redraw the grid.
function wspr60Changed() {
  const old = BANDS.find(x => x[0] === "60m")[1], nw = wspr60Of($("wspr60").value, $("grid").value.trim());
  if (Math.abs(old - nw) < 0.0002) return;
  const fs = freqsFromForm().map(f => Math.abs(f - old) < 0.0002 ? nw : f), an = antsFromForm();
  setWspr60(nw); renderBandGrid(fs, an); markDirty();
}
// FST4W / FST4 on 630 m and 2200 m (0.26.0): config lf630/lf2200 = "W,FW120,F60" (WSPR, FST4W-120, FST4-60).
// They decode from the WSPR slice's audio, so their chips carry the WSPR dial and add no slice.
const LF_KEYS = { "2200m": "lf2200", "630m": "lf630" };
const LF_PERIODS = { fw: [120, 300, 900, 1800], f: [60, 120, 300] };
let lfState = {};
function lfParse(v) {
  const s = { w: !v, fw: 0, f: 0 };
  for (const t of (v || "").split(/[ ,+]+/)) {
    if (t === "W") s.w = true; else if (t.startsWith("FW")) s.fw = +t.slice(2) || 120; else if (t[0] === "F") s.f = +t.slice(1) || 60;
  }
  if (!s.w && !s.fw && !s.f) s.w = true;
  return s;
}
/// The lf630/lf2200 value for a band from the tiles ("" when nothing is ticked: plain WSPR if the band is opened later).
function lfToken(n, grid) {
  const tile = document.querySelector(`#${grid || "bandGrid"} .band[data-band="${n}"]`);
  if (!tile) return "";
  const on = k => tile.querySelector(`.mchip[data-lf="${k}"]`)?.classList.contains("on");
  const per = k => tile.querySelector(`select.lfper[data-lf="${k}"]`)?.value;
  const t = [];
  if (on("w")) t.push("W");
  if (on("fw")) t.push("FW" + per("fw"));
  if (on("f")) t.push("F" + per("f"));
  return t.join(",");
}
/// The lf630/lf2200 text for parsed modes ("W,FW120,F60").
const lfText = l => [l.w && "W", l.fw && "FW" + l.fw, l.f && "F" + l.f].filter(Boolean).join(",");
/// WSPR / FST4W / FST4 chips (with their periods) for a 630 m or 2200 m tile; all carry the WSPR dial.
function lfChips(f, open, lf) {
  const per = (key, v) => `<select class="lfper" data-lf="${key}" data-mod="fst4" title="${key === "fw" ? "FST4W" : "FST4"} period (seconds)">${LF_PERIODS[key].map(p => `<option ${p === v ? "selected" : ""}>${p}</option>`).join("")}</select>`;
  const chip = (key, name, on, tip) => `<label class="mchip ${on ? "on" : ""}" data-f="${f}" data-lf="${key}" data-mod="${key === "w" ? "wspr" : "fst4"}" title="${tip}"><input type="checkbox" ${on ? "checked" : ""} tabindex="-1">${name}</label>`;
  return chip("w", "WSPR", open && lf.w, `WSPR on ${f} MHz`) +
    chip("fw", "FST4W", open && !!lf.fw, `FST4W beacons on ${f} MHz (uploaded to WSPRnet)`) + per("fw", lf.fw || 120) +
    chip("f", "FST4", open && !!lf.f, `FST4 QSOs on ${f} MHz (PSKReporter and panadapter spots)`) + per("f", lf.f || 60);
}
function lfRemember() { for (const n in LF_KEYS) if (document.querySelector(`#bandGrid .band[data-band="${n}"]`)) lfState[n] = lfParse(lfToken(n) || ""); }
function renderBandGrid(selected, ants) {
  const def = (cfg && cfg.antenna) || "ANT1";
  // One tile per band, one chip per mode: every ticked chip is a slice (20 m WSPR and 20 m FT8 = two slices).
  $("bandGrid").innerHTML = BANDS.map(([n, ...fs]) => {
    let ant = def, any = false;
    const lf = LF_KEYS[n] ? (lfState[n] || lfParse(cfg && cfg[LF_KEYS[n]])) : null;
    const chips = fs.map((f, k) => {
      if (!f) return "";
      const i = selected.findIndex(x => Math.abs(x - f) < 0.0002);
      if (i >= 0) { any = true; if (ants && ants[i]) ant = ants[i]; }
      if (lf && k === 0) return lfChips(f, i >= 0, lf);
      return `<label class="mchip ${i >= 0 ? "on" : ""}" data-f="${f}" data-mod="${MODES[k] === "WSPR" ? "wspr" : "ft8"}" title="${MODES[k]} on ${f} MHz"><input type="checkbox" ${i >= 0 ? "checked" : ""} tabindex="-1">${MODES[k]}</label>`;
    }).join("");
    return `<div class="band ${any ? "on" : ""}${lf ? " lf" : ""}" data-band="${n}"><b>${n}</b><span class="mchips">${chips}</span>
      <select class="bant" title="Antenna for ${n}">${antOptions(ant)}</select></div>`;
  }).join("");
  // The label toggles its own box (click on the chip or on the box itself); the chip's colour follows the box.
  $("bandGrid").querySelectorAll(".mchip input").forEach(inp => inp.addEventListener("change", () => {
    const c = inp.closest(".mchip");
    if (inp.checked) {
      const pl = iqPlan(freqsFromForm(), antsFromForm());
      if (pl.slices.length > MAX_SLICES || pl.pans > MAX_PANS) { inp.checked = false; toast(`No room: the ${radioName()} has ${MAX_PANS} panadapters (one per slice, one per IQ stream)`); return; }
    }
    c.classList.toggle("on", inp.checked);
    const tile = c.closest(".band");
    tile.classList.toggle("on", !!tile.querySelector(".mchip.on"));
    if (c.dataset.lf) lfRemember();
    updateBandCount(); cwLoadWarn(); markDirty();
  }));
  document.querySelectorAll(".bant").forEach(sl => sl.addEventListener("change", () => { updateBandCount(); markDirty(); }));
  document.querySelectorAll("#bandGrid select.lfper").forEach(sl => sl.addEventListener("change", () => { lfRemember(); markDirty(); }));
  if (typeof applyModules === "function") applyModules();
  const extra = selected.filter(x => !BANDS.some(([, ...fs]) => fs.some(f => f && Math.abs(x - f) < 0.0002)));
  $("extra").value = extra.map(x => x.toFixed(6)).join(", ");
  updateBandCount();
}

// "How OctoSkim uses the radio" (0.34.1): three plain choices over the older manage_slices + standalone settings.
//   own = manage 1 + standalone 1, share = manage 1 + standalone 0 (+ kept slices), listen = manage 0.
let RADIO_SLICES = 8;
function useMode() { return $("uOwn").checked ? "own" : $("uListen").checked ? "listen" : "share"; }
function keptLetters() { return useMode() === "share" ? [...document.querySelectorAll("#keepBox input:checked")].map(x => x.value).join("") : ""; }
function renderKeepBox(letters) {
  const n = Math.max(2, Math.min(8, RADIO_SLICES || 8));
  const cur = letters !== undefined ? letters : keptLetters();
  $("keepBox").innerHTML = "ABCDEFGH".slice(0, n).split("").map(l =>
    `<label title="Keep slice ${l} for yourself"><input type="checkbox" value="${l}"${cur.includes(l) ? " checked" : ""}>${l}</label>`).join("");
}
function applyBudget() {
  const k = keptLetters().length;
  MAX_SLICES = MAX_PANS = Math.max(1, RADIO_SLICES - k);
  const kl = keptLetters().split("").join(", ");
  $("keepNote").textContent = k ? `${k} of ${RADIO_SLICES} receivers kept for you, ${MAX_SLICES} left for OctoSkim.` : "None: OctoSkim may use every receiver.";
}
// multiFLEX switch under Share the radio (0.34.1): on = OctoSkim is a second station next to SmartSDR.
function mfOn() { return $("mfToggle").classList.contains("on"); }
function setMf(on) {
  $("mfToggle").classList.toggle("on", on); $("mfToggle").setAttribute("aria-pressed", on ? "true" : "false");
  $("mfTxt").textContent = on ? "multiFLEX on" : "multiFLEX off";
  if ($("uShare")) document.querySelectorAll(".profrow").forEach(r => r.classList.toggle("hidden", !($("uShare").checked && !on)));
  $("mfNote").textContent = on
    ? "OctoSkim joins the radio as a second station next to SmartSDR (and switches multiFLEX on in the radio if it is off). It never touches your SmartSDR slices, and its panadapters stay out of SmartSDR's window, which keeps SmartSDR light on older PCs. The slices ticked below reserve receivers for you."
    : "OctoSkim joins your SmartSDR station instead. Its panadapters show in SmartSDR (heavier on older PCs). It never closes, retunes or takes the DAX channel of a slice ticked below; Start and Stop close your other slices to make room.";
}
function showMode() {
  const m = useMode(), manage = m !== "listen";
  $("mManage").checked = manage; $("mExisting").checked = !manage;
  $("standalone").checked = m === "own";
  $("keepRow").classList.toggle("hidden", m !== "share");
  $("mfRow").classList.toggle("hidden", m !== "share");
  // loading a profile on Stop only makes sense while following SmartSDR's own station
  document.querySelectorAll(".profrow").forEach(r => r.classList.toggle("hidden", !(m === "share" && !mfOn())));
  $("manageBox").classList.toggle("hidden", !manage);
  $("existingBox").classList.toggle("hidden", manage);
  const kl = keptLetters().split("").join(", ");
  $("useNote").innerHTML = (m === "own" ? "<b>OctoSkim runs the radio</b>: it opens a slice for each band ticked here."
    : m === "share" ? `<b>Share the radio with me</b>: OctoSkim opens a slice for each band ticked here${kl ? ` and leaves slice${kl.length > 1 ? "s" : ""} ${esc(kl)} to you` : ""}.`
    : "<b>I tune the slices, OctoSkim listens</b>: open the slices in SmartSDR.") +
    ` <a href="#settings/radio" data-sec="radio">Change under Radio</a>`;
  applyBudget();
  if (typeof updateBandCount === "function" && document.querySelector("#bandGrid .band")) updateBandCount();
}

async function loadConfig() {
  cfg = await (await fetch("/api/config")).json();
  RADIO_SLICES = MAX_SLICES = MAX_PANS = cfg.max_slices || 8;
  $("sliceHint").textContent = cfg.radio_model
    ? `The ${cfg.radio_model} has ${RADIO_SLICES} slices and ${RADIO_SLICES} panadapters in total, including any you keep for yourself.`
    : "The radio's slice count is read when OctoSkim first connects (8 until then).";
  $("host").value = cfg.host; $("stationIn").value = cfg.station; $("slices").value = cfg.slices;
  $("call").value = cfg.call; $("grid").value = cfg.grid; $("upload").checked = cfg.upload;
  $("psk").checked = !!cfg.psk; $("telnet_on").checked = cfg.telnet_port > 0; $("telnet_port").value = cfg.telnet_port > 0 ? cfg.telnet_port : 7300;
  $("wsjtx_on").checked = !!cfg.wsjtx_udp; $("wsjtx_udp").value = cfg.wsjtx_udp || "127.0.0.1:2237";
  { const cl = (cfg.cluster || "").split(/[,;\s]+/).filter(Boolean); document.querySelectorAll(".clHost").forEach((el, i) => el.value = cl[i] || ""); }
  $("log_detail").checked = !!cfg.log_detail;
  $("save_wspr").value = cfg.save_wspr || "";
  $("wspr_deep").value = cfg.wspr_deep === false ? "0" : "1";
  $("ftx_depth").value = String(cfg.ftx_depth || 3);
  $("cluster_call").value = cfg.cluster_call || ""; $("cluster_call").placeholder = cfg.call || "your callsign";
  $("cluster_pan").value = String(cfg.cluster_pan ?? 1); $("spot_color").checked = cfg.spot_color !== false;
  $("adif_path").value = cfg.adif_path || ""; $("lotw_path").value = cfg.lotw_path || "";
  $("n1mm_on").checked = cfg.n1mm_port > 0; $("n1mm_port").value = cfg.n1mm_port > 0 ? cfg.n1mm_port : 12060;
  $("first_dax").value = cfg.first_dax; $("gain").value = cfg.gain; $("wspr_threads").value = String(cfg.wspr_threads || 0);
  $("remote_control").checked = cfg.remote_control !== false; $("autostart").checked = cfg.autostart; $("antenna").value = cfg.antenna; renderKeepBox(cfg.keep_slice || ""); setMf(cfg.multiflex !== false); $("standalone").checked = cfg.standalone; $("narrow_filter").checked = cfg.narrow_filter; $("mute_slices").checked = cfg.mute_slices !== false; $("slice_agc").value = cfg.slice_agc || "slow"; $("dsp_off").checked = cfg.dsp_off !== false; $("wnb").checked = !!cfg.wnb; renderRfgain(cfg.rfgain || ""); $("light_display").checked = cfg.light_display !== false; $("pan_zoom_khz").value = String(cfg.pan_zoom_khz ?? 3); $("cw_bands").value = cfg.cw_bands || ""; $("iq_rate").value = String(cfg.iq_rate || 192000); $("iq_auto").checked = cfg.iq_auto !== false; $("scp").checked = cfg.scp !== false; $("ftx").checked = cfg.ftx !== false;
  { // APRS (0.29.0)
    const ants = (cfg.ant_list ? cfg.ant_list.split(",") : ["ANT1", "ANT2", "RX_A", "RX_B", "XVTR"]).filter(Boolean);
    if (!ants.includes("XVTR")) ants.push("XVTR");
    if (cfg.aprs_ant && !ants.includes(cfg.aprs_ant)) ants.push(cfg.aprs_ant);
    $("aprs_ant").innerHTML = ants.map(a => `<option>${esc(a)}</option>`).join("");
    $("aprs").checked = !!cfg.aprs; $("aprs_ant").value = cfg.aprs_ant || "XVTR";
    const mhz = (+cfg.aprs_mhz || 144.39).toFixed(3);
    if (![...$("aprs_mhz").options].some(o => o.value === mhz)) $("aprs_mhz").insertAdjacentHTML("beforeend", `<option value="${mhz}">${mhz} MHz</option>`);
    $("aprs_mhz").value = mhz;
    const hf = (+cfg.aprs_hf || 0) ? (+cfg.aprs_hf).toFixed(4) : "0";
    if (![...$("aprs_hf").options].some(o => o.value === hf)) $("aprs_hf").insertAdjacentHTML("beforeend", `<option value="${hf}">${hf} MHz USB</option>`);
    $("aprs_hf").value = hf;
    $("igate").checked = !!cfg.igate; $("igate_call").value = cfg.igate_call || ""; $("igate_call").placeholder = (cfg.call ? cfg.call + "-10" : "call-10");
    $("igate_server").value = cfg.igate_server || "rotate.aprs2.net:14580"; $("igate_beacon").checked = cfg.igate_beacon !== false;
    $("igate_comment").value = cfg.igate_comment || "";
    $("position").value = cfg.position || "";
    $("ag").checked = !!cfg.ag; $("ag_host").value = cfg.ag_host || "";
    { const m = cfg.ag_map || ""; $("agA").value = (m.match(/A=(ANT\d)/) || [])[1] || ""; $("agB").value = (m.match(/B=(ANT\d)/) || [])[1] || ""; }
  }
  (!cfg.manage_slices ? $("uListen") : cfg.standalone ? $("uOwn") : $("uShare")).checked = true;
  $("antenna").innerHTML = antOptions(cfg.antenna);
  renderProfiles(cfg.stop_profile);
  $("amp_mhz").innerHTML = `<option value="0">No TX slice</option>`;
  $("wspr60").value = cfg.wspr60 || ""; setWspr60(cfg.wspr60_mhz || wspr60Of(cfg.wspr60, cfg.grid));
  lfState = {}; // from cfg.lf630 / cfg.lf2200
  renderBandGrid(cfg.freqs, cfg.ants);
  renderAmp(cfg.amp_mhz || 0);
  renderCwGrid();
  if (!schedSaveTimer) { // keep edits that are still being saved
    clearTimeout(schedSaveTimer);
    plans = (cfg.plans || []).map(p => p.text).filter(Boolean).map(planParse);
    sched = schedParse(cfg.sched);
  }
  renderSchedAll();
  showMode();
  loadModules(cfg);
  if (typeof showOldPc === "function") showOldPc();
  if (!cfg.setup_done && canControl !== false && !sessionStorage.getItem("wzLater") && $("setupDlg").classList.contains("hidden")) openSetup();
}

