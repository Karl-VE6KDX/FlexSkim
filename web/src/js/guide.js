// ---------- ease of use (0.35.0): modules, first-start setup, getting started, glossary, short hints ----------

// Modules: what the operator chose to use. Off = hidden here (anything marked data-mod) and never started by the
// server (config_effective in main.c). Their settings stay in the file.
const MODS = [
  ["wspr", "WSPR", "Two-minute WSPR beacons on any band, uploaded to WSPRnet."],
  ["ft8", "FT8 and FT4", "FT8 and FT4 on any band, reported to PSKReporter."],
  ["fst4", "FST4 and FST4W", "The slow WSJT-X modes on 630 m and 2200 m."],
  ["cw", "CW skimmer", "Every CW signal across a band, from a wide IQ stream. Uses the most CPU."],
  ["rtty", "RTTY skimmer", "Every RTTY signal (45 baud) on the CW bands' IQ streams. Light on CPU."],
  ["aprs", "APRS", "Packet stations on 2 m and HF, on a map, with an optional iGate."],
  ["spots", "Spots and alerts", "DX cluster and RBN spots checked against your log, with alerts for the ones you need."],
  ["sched", "Schedule", "Switch band plans by the clock, or by sunrise and sunset."],
  ["ag", "Antenna Genius", "Let OctoSkim pick 4O3A Antenna Genius antennas for its bands."],
  ["amp", "Amplifier", "Set the amplifier's band per time slot, for a receive antenna that goes through the amp."],
  ["antennas", "Antennas", "Name your antennas and the bands each one hears; warns before a band goes on an antenna that can't hear it."],
];
let modsOn = new Set(["wspr", "ft8"]);
const modOn = m => modsOn.has(m);
const modulesText = () => MODS.map(m => m[0]).filter(m => modsOn.has(m)).join(",");

function modCards(boxId) {
  $(boxId).innerHTML = MODS.map(([k, name, what]) =>
    `<button type="button" class="modcard${modsOn.has(k) ? " on" : ""}" data-m="${k}" aria-pressed="${modsOn.has(k)}">
      <span class="sw"><i></i></span><span><b>${name}</b><small>${what}</small></span></button>`).join("");
  $(boxId).querySelectorAll(".modcard").forEach(b => b.addEventListener("click", () => {
    const k = b.dataset.m;
    if (modsOn.has(k)) modsOn.delete(k); else modsOn.add(k);
    if (!["wspr", "ft8", "fst4", "cw", "rtty", "aprs"].some(m => modsOn.has(m))) {
      modsOn.add(k); toast("Keep at least one decoding module on (WSPR, FT8, FST4, CW, RTTY or APRS)."); return;
    }
    document.querySelectorAll(`.modcard[data-m="${k}"]`).forEach(c => { c.classList.toggle("on", modsOn.has(k)); c.setAttribute("aria-pressed", modsOn.has(k)); });
    applyModules();
    if (boxId === "modGrid") markDirty({ target: $("modGrid") });
  }));
}
/// Hides everything that belongs only to switched-off modules. Called after loading and after each redraw.
function applyModules() {
  $("tabFt").textContent = [modOn("ft8") && "FT8/FT4", modOn("fst4") && "FST4"].filter(Boolean).join("/") || "FT8/FT4";
  document.querySelectorAll("[data-mod]").forEach(el => {
    const on = el.dataset.mod.split(" ").some(modOn);
    el.classList.toggle("modoff", !on);
  });
  // leave a page or Settings section that just disappeared
  const act = document.querySelector("#mainNav button.active");
  if (act && act.classList.contains("modoff")) firstTab().click();
  const sb = document.querySelector(`#setNav [data-sec="${setSec}"]`);
  if (sb && sb.classList.contains("modoff")) showSec("modules");
  if (typeof updateBandCount === "function") updateBandCount(); // the matrix hides modes of switched-off modules
  if (cfg && typeof refreshBandsLock === "function") { renderPlanNote(); refreshBandsLock(); } // the Schedule module on or off
  if (cfg && typeof renderSlotsAll === "function" && typeof sched !== "undefined" && sched.length) renderSlotsAll(); // amp drop-down, antenna names
}
const firstTab = () => document.querySelector('#mainNav button:not(.modoff):not(.hidden)');
function loadModules(c) {
  modsOn = new Set((c.modules || "wspr,ft8").split(",").filter(Boolean));
  modCards("modGrid");
  applyModules();
}

// ---------- first-start setup ----------
const WZ_STEPS = ["Radio", "Your station", "How OctoSkim uses the radio", "Modules"];
let wzStep = 0;
function wzRender() {
  $("wzSteps").innerHTML = WZ_STEPS.map((s, i) => `<span class="${i === wzStep ? "on" : i < wzStep ? "done" : ""}">${i + 1}. ${s}</span>`).join("");
  document.querySelectorAll("#setupDlg .wzpage").forEach((p, i) => p.classList.toggle("hidden", i !== wzStep));
  $("wzBack").classList.toggle("hidden", wzStep === 0);
  $("wzNext").textContent = wzStep === WZ_STEPS.length - 1 ? "Finish" : "Next";
  $("wzMsg").textContent = "";
  if (wzStep === 0) wzFound();
}
async function wzFound() {
  let r;
  try { r = await (await fetch("/api/discovery")).json(); } catch (e) { return; }
  const el = $("wzFound");
  if (!r.radios.length) { el.textContent = r.listening ? "Looking for radios on your network… If none shows, type its address." : "Type the radio's address."; return; }
  el.innerHTML = "Found on your network: " + r.radios.map(x =>
    `<button type="button" class="linkbtn" data-ip="${esc(x.ip)}">${esc([x.model, x.callsign].filter(Boolean).join(" "))} at ${esc(x.ip)}</button>`).join(" ");
  el.querySelectorAll("[data-ip]").forEach(b => b.addEventListener("click", () => { $("wzHost").value = b.dataset.ip; }));
  if (!$("wzHost").value && r.radios.length === 1) $("wzHost").value = r.radios[0].ip;
}
function openSetup() {
  $("wzHost").value = $("host").value; $("wzCall").value = $("call").value; $("wzGrid").value = $("grid").value;
  const m = useMode();
  document.querySelectorAll('#setupDlg input[name="wzUse"]').forEach(r => r.checked = r.value === m);
  modCards("wzMods");
  wzStep = 0; wzRender();
  $("setupDlg").classList.remove("hidden");
}
async function wzNext() {
  if (wzStep === 1) {
    const call = $("wzCall").value.trim().toUpperCase(), grid = $("wzGrid").value.trim();
    if (!/^[A-Z0-9/]{3,12}$/.test(call)) { $("wzMsg").textContent = "Type your callsign (needed for uploads and decoding replies to you)."; return; }
    if (!/^[A-Ra-r]{2}[0-9]{2}([A-Xa-x]{2})?$/.test(grid)) { $("wzMsg").textContent = "Type your grid square, 4 or 6 characters, such as DO34 or DO34uv."; return; }
  }
  if (wzStep < WZ_STEPS.length - 1) { wzStep++; wzRender(); return; }
  // Finish: copy into the settings form and save.
  $("host").value = $("wzHost").value.trim();
  $("call").value = $("wzCall").value.trim().toUpperCase();
  $("grid").value = $("wzGrid").value.trim();
  const use = (document.querySelector('#setupDlg input[name="wzUse"]:checked') || {}).value || "share";
  ({ own: $("uOwn"), share: $("uShare"), listen: $("uListen") })[use].checked = true;
  showMode(); modCards("modGrid"); applyModules(); wspr60Changed();
  $("wzNext").disabled = true;
  const ok = await saveSettings({ setup: true });
  $("wzNext").disabled = false;
  if (!ok) { $("wzMsg").textContent = $("saveMsg").textContent; return; }
  $("setupDlg").classList.add("hidden");
  localStorage.setItem("gsFresh", "1");
  if (use === "listen") { goTo("console"); toast("Setup done. Open and tune your slices in SmartSDR, then press Start."); }
  else { goTo("settings/bands"); toast("Setup done. Now tick the bands and modes to skim, then press Start."); }
}
function initSetup() {
  $("wzNext").addEventListener("click", wzNext);
  $("wzBack").addEventListener("click", () => { if (wzStep > 0) { wzStep--; wzRender(); } });
  $("wzLater").addEventListener("click", () => { $("setupDlg").classList.add("hidden"); sessionStorage.setItem("wzLater", "1"); });
  $("btnSetupAgain").addEventListener("click", openSetup);
  $("gsSetup").addEventListener("click", e => { e.preventDefault(); openSetup(); });
}

// ---------- getting started checklist (until every step is done, or dismissed) ----------
function renderGs() {
  const card = $("gsCard");
  // only for a new setup: before the first-start setup is finished, or on the device that just finished it
  const fresh = !cfg || !cfg.setup_done || localStorage.getItem("gsFresh") === "1";
  if (!cfg || !fresh || localStorage.getItem("gsHide") === "1" || !canControl) { card.classList.add("hidden"); return; }
  const listen = !cfg.manage_slices;
  const items = [
    ["Radio found", !!(cfg.host || (state && state.connected)), "settings/radio"],
    ["Your call and grid", !!(cfg.call && cfg.grid), "settings/station"],
    ["How OctoSkim uses the radio", !!cfg.setup_done, "settings/radio"],
    [listen ? "Slices tuned in SmartSDR" : "Bands ticked", listen || (cfg.freqs || []).length > 0 || !!cfg.cw_bands || !!cfg.aprs, listen ? "status" : "settings/bands"],
    ["Uploads on or off", !!cfg.setup_done && (cfg.upload || cfg.psk || localStorage.getItem("gsUp") === "1"), "settings/report"],
    ["Started", !!(state && (state.want_run || state.running)) || localStorage.getItem("gsRan") === "1", ""],
  ];
  if (state && state.running) localStorage.setItem("gsRan", "1");
  const left = items.filter(x => !x[1]).length;
  if (!left) { card.classList.add("hidden"); localStorage.removeItem("gsFresh"); return; }
  $("gsList").innerHTML = items.map(([t, done, go]) =>
    `<li class="${done ? "done" : ""}">${done ? "✓" : "○"} ${go && !done ? `<a href="#${go}" data-go="${go}">${t}</a>` : t}</li>`).join("");
  card.classList.remove("hidden");
}
function initGs() {
  $("gsHide").addEventListener("click", () => { localStorage.setItem("gsHide", "1"); renderGs(); });
  $("gsList").addEventListener("click", e => { if (e.target.closest('[data-go="settings/report"]')) localStorage.setItem("gsUp", "1"); });
}

// ---------- older PC: a switch. On = the light settings below; off = OctoSkim's normal ones. ----------
// It shows "on" whenever the settings match the light set, so it also follows changes made by hand.
const OLDPC = { wspr_deep: "0", wspr_threads: "2", ftx_depth: "2" }, NORMAL = { wspr_deep: "1", wspr_threads: "0", ftx_depth: "3" };
const oldPcOn = () => Object.entries(OLDPC).every(([k, v]) => $(k).value === v);
function showOldPc() {
  const on = oldPcOn();
  $("btnOldPc").classList.toggle("on", on); $("btnOldPc").setAttribute("aria-pressed", on);
  $("oldPcTxt").textContent = on ? "Older PC settings on" : "Older PC settings off";
  $("oldPcNote").textContent = on ? "WSPR and FT8 at Normal, 2 WSPR decoder threads, slow panadapters, slow Console waterfall. Switch off for the normal settings (Deep, Auto threads)."
    : "Switch on for a slow or busy PC: Normal decoding, 2 decoder threads, slow panadapters and Console waterfall.";
}
function initOldPc() {
  $("btnOldPc").addEventListener("click", () => {
    const on = !oldPcOn(), set = on ? OLDPC : NORMAL;
    for (const k in set) $(k).value = set[k];
    if (on) $("light_display").checked = true;
    if (typeof cxLvl === "object") { cxLvl.speed = on ? "s" : "n"; localStorage.setItem("cxLvl", JSON.stringify(cxLvl)); }
    markDirty({ target: $("btnOldPc") });
    showOldPc();
    toast(on ? "Older PC settings on: press Save and apply" : "Normal settings back: press Save and apply");
  });
  ["wspr_deep", "wspr_threads", "ftx_depth"].forEach(id => $(id).addEventListener("change", showOldPc));
}

// ---------- glossary: a dotted underline with a one-line explanation, on hover or tap ----------
const GLOSS = [
  [/\bslices?\b/i, "Slice: a receiver in the radio tuned to one frequency. The radio has 2, 4 or 8."],
  [/\bpanadapters?\b/i, "Panadapter: the radio's spectrum and waterfall. Each slice or IQ stream needs one, and the radio has as many as it has slices."],
  [/\bIQ streams?\b/, "IQ stream: a wide piece of spectrum (24 to 192 kHz) sent raw, so OctoSkim decodes many signals and modes in it without a slice each."],
  [/\bDAX\b/, "DAX: FlexRadio's way of sending audio and IQ from the radio to programs on the PC over the network."],
  [/\bmultiFLEX\b/, "multiFLEX: lets two programs use the radio as separate stations. OctoSkim uses it to stay out of SmartSDR's window."],
  [/\b(receivers? \(SCUs?\)|SCUs?)\b/, "SCU: the radio's receiver hardware. Each listens on one antenna, so only so many antennas work at once (two on a 6700)."],
  [/\bFST4W\b/, "FST4W: a slow WSPR-like beacon mode for 630 m and 2200 m."],
  [/\bAP decoding\b/, "AP decoding: the decoder uses your callsign to dig out weaker replies to you, as WSJT-X does."],
  [/\biGate\b/, "iGate: forwards the APRS packets it hears to the internet (APRS-IS), so they show on aprs.fi."],
  [/\bDIGU\b/, "DIGU: digital upper sideband, the slice mode for WSPR, FT8 and FT4."],
  [/\bAGC\b/, "AGC: automatic gain control. The radio turns its gain down for loud signals."],
  [/\bRBN\b/, "RBN: the Reverse Beacon Network, skimmers worldwide that report the CW and FT8 stations they hear."],
  [/\bADIF\b/, "ADIF: the standard log file format every logging program can export."],
];
function glossWrap(el) {
  const used = new Set();
  const walk = node => {
    for (const ch of [...node.childNodes]) {
      if (ch.nodeType === 1) { if (!ch.id && !ch.classList.contains("gl") && ch.tagName !== "A" && ch.tagName !== "BUTTON" && ch.tagName !== "CODE") walk(ch); continue; }
      if (ch.nodeType !== 3) continue;
      for (const [re, tip] of GLOSS) {
        if (used.has(tip)) continue;
        const m = re.exec(ch.nodeValue);
        if (!m) continue;
        used.add(tip);
        const after = ch.splitText(m.index), rest = after.splitText(m[0].length);
        const sp = document.createElement("span");
        sp.className = "gl"; sp.tabIndex = 0; sp.dataset.tip = tip; sp.textContent = after.nodeValue;
        after.replaceWith(sp);
        walk({ childNodes: [rest] });
        break;
      }
    }
  };
  walk(el);
}

// ---------- long hints: the first sentence, then "More" ----------
function shortenHint(el) {
  if (el.id || el.dataset.short || el.textContent.length < 150) return;
  el.dataset.short = "1";
  let len = 0, cut = null;
  for (const ch of el.childNodes) {
    if (ch.nodeType === 3) {
      const re = /[.:] (?=[A-Z"(])/g; let m;
      while ((m = re.exec(ch.nodeValue))) { if (len + m.index > 50) { cut = { node: ch, at: m.index + 1 }; break; } }
      if (cut) break;
    }
    len += ch.textContent.length;
  }
  if (!cut) return;
  const rest = cut.node.splitText(cut.at);
  const more = document.createElement("span");
  more.className = "more hidden";
  let n = rest;
  while (n) { const nx = n.nextSibling; more.appendChild(n); n = nx; }
  const a = document.createElement("button");
  a.type = "button"; a.className = "linkbtn morebtn"; a.textContent = "More";
  a.addEventListener("click", () => { const open = more.classList.toggle("hidden"); a.textContent = open ? "More" : "Less"; });
  el.append(" ", a, more);
}

// ---------- "?" help links and page intros ----------
const HELP_OF = { radio: "set-radio", station: "set-station", modules: "set-modules", bands: "set-slices", report: "set-reporting", cw: "set-cw",
  spots: "set-spots", aprs: "set-aprs", ag: "set-ag", ants: "set-ants", amp: "set-amp", look: "set-look", access: "set-startup", perf: "set-advanced", trouble: "trouble" };
function initHelpLinks() {
  document.querySelectorAll("#form fieldset[data-sec] > legend").forEach(lg => {
    const id = HELP_OF[lg.parentElement.dataset.sec];
    if (id) lg.insertAdjacentHTML("beforeend", ` <a class="qhelp" href="/help#${id}" target="_blank" rel="noopener" title="Open this part of the guide">?</a>`);
  });
  document.querySelectorAll("p.intro[data-help]").forEach(p =>
    p.insertAdjacentHTML("beforeend", ` <a class="qhelp" href="/help#${p.dataset.help}" target="_blank" rel="noopener" title="Open this part of the guide">?</a>`));
}

function initGuide() {
  initSetup(); initGs(); initOldPc(); initHelpLinks();
  document.querySelectorAll("#form .hint").forEach(shortenHint);
  document.querySelectorAll("#form .hint:not([id]), p.intro, .modcard small").forEach(glossWrap);
}
initGuide();
