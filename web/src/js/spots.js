// ---------- Spots: own skimmer spots + DX cluster, with DXCC needs from your log ----------
const NEED_TXT = { new: "NEW ONE", band: "NEW BAND", mode: "NEW MODE", slot: "NEW SLOT", unconf: "UNCONFIRMED" };
const SRC_TXT = s => [s & 1 ? "CW" : "", s & 2 ? "FT" : "", s & 4 ? "WSPR" : ""].filter(Boolean).join(" ");
let spData = null;
$("spBand").innerHTML += BANDS.map(([b]) => `<option>${b}</option>`).join("");
for (const k of ["spBand", "spMode", "spSrc", "spCont", "spNeed", "spAge"]) {
  const v = localStorage.getItem(k); if (v !== null) $(k).value = v;
  $(k).addEventListener("change", () => { localStorage.setItem(k, $(k).value); pollSpots(); });
}
$("spCall").addEventListener("input", () => { clearTimeout(spTimer); spTimer = setTimeout(pollSpots, 300); });
$("spClear").addEventListener("click", async () => { await post("/api/spots/clear"); pollSpots(); });
function spotQuery(extra) {
  const l = spData && spData.log;
  const p = new URLSearchParams({ age: $("spAge").value, limit: 500 });
  for (const [k, id] of [["band", "spBand"], ["mode", "spMode"], ["src", "spSrc"], ["cont", "spCont"]]) if ($(id).value) p.set(k, $(id).value);
  // no log loaded: nothing can be needed, so the Needed filter would hide everything
  const need = { needed: "new,band,mode,slot,unconf", newband: "new,band,mode,slot", new: "new" }[$("spNeed").value];
  if (need && (!l || l.loaded)) p.set("need", need);
  const q = $("spCall").value.trim(); if (q) p.set("q", q);
  return p.toString();
}
let spTimer = null;
async function pollSpots() {
  try { spData = await (await fetch("/api/spots?" + spotQuery())).json(); } catch (e) { return; }
  renderSpots();
}
function renderSpots() {
  if (!spData) return;
  const d = spData, info = [];
  const c = d.cty || {}, l = d.log || {}, cl = d.cluster || {};
  // One slim line of dots; the details are on the Status page (VE6KDX, 16-Dec).
  const cls = cl.list || [], up = cls.filter(x => /^connected/.test(x.state)).length;
  const dot = ok => `<span class="dot ${ok === true ? "ok" : ok === false ? "bad" : "warn"}"></span>`;
  info.push(`<span class="si" data-go="status" title="${esc(c.entities ? `${c.entities} countries (${c.date})` : c.status || "not loaded")}">${dot(c.entities ? true : false)}Country file</span>`);
  info.push(`<span class="si" data-go="status" title="${l.loaded ? `${l.qsos} contacts` : "No log loaded, so nothing shows as needed"}">${dot(l.loaded ? true : false)}${l.loaded ? `Log: ${l.entities_worked} worked, ${l.entities_confirmed} confirmed` : "No log loaded"}</span>`);
  info.push(cls.length ? `<span class="si" data-go="status" title="${esc(cls.map(x => x.host + ": " + x.state).join("\n"))}">${dot(up === cls.length ? true : up ? null : false)}Clusters: ${up} of ${cls.length} connected</span>`
    : `<span class="si" data-go="settings/spots">${dot(null)}No DX cluster</span>`);
  $("spInfo").innerHTML = info.join("");
  renderAlInline();
  const rows = d.spots || [];
  $("spCount").textContent = `${d.matched ?? rows.length} of ${d.total ?? rows.length} spots${(d.matched || 0) > rows.length ? ` (newest ${rows.length} shown)` : ""}`;
  $("spRows").innerHTML = rows.map(spotRow).join("") ||
    `<tr><td colspan="11" class="dim">${d.total ? "No spots match the filters." : "No spots yet. Spots come from FlexSkim's own CW, FT8, FT4 and WSPR decodes, and from a DX cluster if you set one under Settings."}</td></tr>`;
}
const hm = t => fmtTime(t, false);
function modeClass(m) { m = (m || "").toUpperCase(); return m === "CW" ? "CW" : ["SSB", "USB", "LSB", "AM", "FM"].includes(m) ? "PH" : "DIG"; }
function spotRow(s) {
  return `<tr class="${s.need ? "n-" + s.need : ""}">
    <td>${hm(s.t)}</td><td class="num">${(s.mhz * 1000).toFixed(1)}</td><td class="call">${esc(s.call)}</td>
    <td title="${esc(s.pfx)}">${esc(s.entity || "?")}</td><td>${esc(s.cont)}</td><td>${esc(s.band)}</td><td>${esc(s.mode)}</td>
    <td>${NEED_TXT[s.need] ? `<span class="need nd-${s.need}">${NEED_TXT[s.need]}</span>` : ""}</td>
    <td>${s.src & 7 ? `<span class="here" title="Decoded by FlexSkim">${SRC_TXT(s.src)}${s.snr != null ? " " + s.snr + " dB" : ""}</span>` : ""}</td>
    <td>${esc(s.spotter || "")}</td><td class="dim">${esc([s.grid, s.comment].filter(Boolean).join(" "))}</td></tr>`;
}

/// Status page card: country file, log and each cluster connection (moved off the Spots page).
function spotsCard() {
  const d = spData || {}, c = d.cty || {}, l = d.log || {}, cl = d.cluster || {}, cls = cl.list || [];
  const det = [["ADIF", l.adif], ["LoTW", l.lotw], ["N1MM", l.n1mm]].filter(([, v]) => v && v !== "off");
  return `<div class="card scard"><h4>Spots and log</h4>${kvList([
    ["Country file", c.entities ? `${c.entities} countries<div class="sub">${esc(c.date || "")}</div>` : `<span style="color:var(--warn)">${esc(c.status || "not loaded")}</span>`],
    ["Log", l.loaded ? `${l.qsos.toLocaleString()} contacts<div class="sub">${l.entities_worked} countries worked, ${l.entities_confirmed} confirmed</div>` : `<span style="color:var(--warn)">none loaded</span>`],
    ...det.map(([k, v]) => [k, `<span class="sub" style="margin:0">${esc(v)}</span>`]),
  ])}<h4 style="margin-top:14px">DX clusters</h4>${cls.length ? kvList(cls.map(x => [esc(x.host), `<span class="dot ${/^connected/.test(x.state) ? "ok" : /can't|closed/.test(x.state) ? "bad" : "warn"}" style="display:inline-block;margin-right:6px"></span>${esc(x.state.replace(/^connected to \S+ as /, "connected as "))}${x.spots ? `<div class="sub">${x.spots.toLocaleString()} spots</div>` : ""}`]))
    : `<div class="sub">None. Add up to 4 under Settings > Spots and log.</div>`}</div>`;
}
/// Spots page: alerts of the last 30 minutes above the list; grows to 10 rows, then scrolls; hidden when there are none.
function renderAlInline() {
  const now = Date.now() / 1000;
  const rows = alRecent.filter(s => now - (s.at || s.t) < 1800).sort((a, b) => (b.at || b.t) - (a.at || a.t) || b.t - a.t);
  $("alInline").classList.toggle("hidden", !rows.length);
  $("alInRows").innerHTML = rows.map(spotRow).join("");
}

// ---------- alerts (kept in this browser) ----------
let alCfg = JSON.parse(localStorage.getItem("alCfg") || "null") || { need: [], bands: [], modes: [], here: false, beep: true, pop: false };
let alSeen = JSON.parse(localStorage.getItem("alSeen") || "{}"), alRecent = JSON.parse(localStorage.getItem("alRecent") || "[]");
let alPrimed = false, alLast = +localStorage.getItem("alLast") || 0; // alLast: when this device last looked (0.28.0)
$("alBands").innerHTML = BANDS.map(([b]) => `<label class="chk"><input type="checkbox" class="alBand" value="${b}"> ${b}</label>`).join(" ");
function alLoad() {
  document.querySelectorAll(".alNeed").forEach(x => x.checked = alCfg.need.includes(x.value));
  document.querySelectorAll(".alBand").forEach(x => x.checked = alCfg.bands.includes(x.value));
  document.querySelectorAll(".alMode").forEach(x => x.checked = alCfg.modes.includes(x.value));
  $("alHere").checked = alCfg.here; $("alBeep").checked = alCfg.beep; $("alPop").checked = alCfg.pop;
  alSummary();
}
function alSummary() {
  const n = alCfg.need.map(k => NEED_TXT[k].toLowerCase());
  $("alBtn").classList.toggle("on", n.length > 0);
  $("alBtn").textContent = n.length ? "🔔 Alerts on" : "🔔 Alerts";
  $("alSum").textContent = n.length ? `Alerts: ${n.join(", ")}${alCfg.bands.length ? " on " + alCfg.bands.join(" ") : ""}${alCfg.modes.length ? " · " + alCfg.modes.map(m => ({ CW: "CW", DIG: "Digital", PH: "Phone" })[m]).join("/") : ""}${alCfg.here ? " · heard here" : ""}` : "Alerts: off. Tick what you want to be alerted for.";
  const secure = window.isSecureContext && "Notification" in window;
  $("alPopNote").textContent = !secure ? "Pop-ups need the page opened as http://localhost:" + location.port + " on the PC running FlexSkim." :
    alCfg.pop && Notification.permission === "denied" ? "Pop-ups are blocked for this page in the browser's site settings." : "";
}
document.querySelectorAll("#alBox input").forEach(x => x.addEventListener("change", async () => {
  alCfg = { need: [...document.querySelectorAll(".alNeed:checked")].map(x => x.value), bands: [...document.querySelectorAll(".alBand:checked")].map(x => x.value),
    modes: [...document.querySelectorAll(".alMode:checked")].map(x => x.value), here: $("alHere").checked, beep: $("alBeep").checked, pop: $("alPop").checked };
  if (alCfg.pop && window.isSecureContext && "Notification" in window && Notification.permission === "default") await Notification.requestPermission();
  localStorage.setItem("alCfg", JSON.stringify(alCfg)); alPrimed = false; alLast = 0; alSummary(); pollAlerts();
}));
let audioCtx = null;
function beep() {
  try {
    audioCtx = audioCtx || new (window.AudioContext || window.webkitAudioContext)();
    for (const [f, t0] of [[880, 0], [1320, 0.18]]) {
      const o = audioCtx.createOscillator(), g = audioCtx.createGain();
      o.frequency.value = f; g.gain.value = 0.15; o.connect(g); g.connect(audioCtx.destination);
      o.start(audioCtx.currentTime + t0); o.stop(audioCtx.currentTime + t0 + 0.14);
    }
  } catch (e) {}
}
function alShow(s) {
  const cls = s.need === "new" ? "" : s.need === "unconf" ? "y" : "o";
  const el = document.createElement("div");
  el.className = "al " + cls;
  el.innerHTML = `<span class="x">✕</span><span class="need nd-${s.need}">${NEED_TXT[s.need]}</span> <b>${esc(s.call)}</b> ${esc(s.entity || "")}<br>${(s.mhz * 1000).toFixed(1)} kHz ${esc(s.band)} ${esc(s.mode)} · ${hm(s.t)}Z ${s.src & 7 ? "· heard here" + (s.snr != null ? " " + s.snr + " dB" : "") : "· de " + esc(s.spotter || "")}`;
  el.addEventListener("click", () => el.remove());
  $("alertBar").prepend(el);
  while ($("alertBar").children.length > 5) $("alertBar").lastChild.remove();
  setTimeout(() => el.remove(), 120000);
  if (alCfg.pop && window.isSecureContext && "Notification" in window && Notification.permission === "granted")
    try { new Notification(`${NEED_TXT[s.need]}: ${s.call}`, { body: `${s.entity || ""} · ${(s.mhz * 1000).toFixed(1)} kHz ${s.band} ${s.mode}`, tag: s.call + s.band + s.mode }); } catch (e) {}
}
function alRenderRecent() {
  $("alRecent").innerHTML = alRecent.map(spotRow).join("") || `<tr><td class="dim">None yet.</td></tr>`;
  renderAlInline();
}
$("alTest").addEventListener("click", () => {
  const s = { call: "TEST", entity: "Test alert", mhz: 14.025, band: "20m", mode: "CW", t: Date.now() / 1000, need: "new", src: 0, spotter: "FlexSkim" };
  if (alCfg.pop && window.isSecureContext && "Notification" in window && Notification.permission === "default") Notification.requestPermission();
  alShow(s); if (alCfg.beep) beep();
});
async function pollAlerts() {
  renderAlInline(); // older ones drop out after 30 minutes
  if (!alCfg.need.length) return;
  const p = new URLSearchParams({ age: 15, limit: 300, need: alCfg.need.join(",") });
  if (alCfg.here) p.set("src", "here");
  let d;
  try { d = await (await fetch("/api/spots?" + p)).json(); } catch (e) { return; }
  if (!d.log || !d.log.loaded) return;
  const now = Date.now() / 1000, fresh = [];
  for (const s of d.spots || []) {
    if (alCfg.bands.length && !alCfg.bands.includes(s.band)) continue;
    if (alCfg.modes.length && !alCfg.modes.includes(modeClass(s.mode))) continue;
    const k = s.call + "/" + s.band + "/" + modeClass(s.mode);
    if (alSeen[k] && now - alSeen[k] < 1800) continue;
    alSeen[k] = now;
    // The first look after loading the page only notes what is already there, except what came in since this device last
    // looked (iOS pauses and reloads pages in the background; 0.28.0): those still alert, up to 10 minutes back.
    if (now - s.t < 600 && (alPrimed || (alLast && s.t >= alLast - 60))) fresh.push(s);
  }
  alPrimed = true;
  alLast = now; localStorage.setItem("alLast", String(Math.round(now)));
  for (const k in alSeen) if (now - alSeen[k] > 3600) delete alSeen[k];
  localStorage.setItem("alSeen", JSON.stringify(alSeen));
  if (!fresh.length) { renderAlInline(); return; }
  fresh.reverse().forEach(alShow);
  if (alCfg.beep) beep();
  const at = Date.now() / 1000;
  fresh.forEach(s => s.at = at);
  alRecent = [...fresh, ...alRecent].sort((a, b) => (b.at || b.t) - (a.at || a.t) || b.t - a.t).slice(0, 50);
  localStorage.setItem("alRecent", JSON.stringify(alRecent));
  alRenderRecent();
}
$("alBtn").addEventListener("click", () => $("alBox").classList.toggle("hidden"));
$("alClose").addEventListener("click", () => $("alBox").classList.add("hidden"));
alLoad(); alRenderRecent();

