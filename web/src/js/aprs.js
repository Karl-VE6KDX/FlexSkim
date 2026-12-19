// ---------- APRS tab (0.29.0): map, stations and packets heard on the 2 m APRS slice ----------
const AP = { st: new Map(), t: 0, seq: 0, pk: [], map: null, layer: null, home: null, marks: new Map(), lines: new Map(), fitted: false, info: null, timer: null };
// APRS symbols as emoji (primary table "/", alternate "\" and overlays). Anything else gets a dot.
const AP_SYM = {
  "/!": "🚓", "/#": "📡", "/$": "☎️", "/&": "📶", "/'": "🛩️", "/(": "📱", "/*": "❄️", "/+": "➕", "/-": "🏠", "/.": "✖️",
  "/;": "⛺", "/<": "🏍️", "/=": "🚂", "/>": "🚗", "/?": "🖥️", "/@": "🌀", "/C": "🛶", "/E": "👁️", "/F": "🚜", "/H": "🏨",
  "/I": "🌐", "/K": "🏫", "/O": "🎈", "/P": "🚓", "/R": "🚐", "/S": "🛰️", "/U": "🚌", "/X": "🚁", "/Y": "⛵", "/[": "🚶",
  "/^": "✈️", "/_": "🌡️", "/a": "🚑", "/b": "🚲", "/c": "🏛️", "/f": "🚒", "/g": "🪂", "/h": "🏥", "/j": "🚙", "/k": "🛻",
  "/l": "💻", "/n": "🔺", "/r": "📻", "/s": "🚢", "/u": "🚚", "/v": "🚐", "/y": "🏠", "/e": "🐎", "/p": "🐕", "/t": "🚛",
  "\\#": "📡", "\\&": "📶", "\\-": "🏠", "\\>": "🚗", "\\_": "🌡️", "\\^": "✈️", "\\O": "🚀", "\\k": "🛻", "\\u": "🚚",
  "\\v": "🚐", "\\j": "🚙", "\\n": "🔺", "\\a": "🚨", "\\s": "🚤", "\\[": "🌧️", "\\'": "💥", "\\r": "📻", "\\0": "⭕",
};
function apSym(sym, type) {
  if (!sym) return type === "weather" ? "🌡️" : "•";
  const t = sym[0] === "/" ? "/" : "\\";
  return AP_SYM[t + sym[1]] || AP_SYM["/" + sym[1]] || "•";
}
function apAgo(t) {
  const s = Math.max(0, Math.round(Date.now() / 1000 - t));
  return s < 60 ? s + " s" : s < 3600 ? Math.round(s / 60) + " min" : s < 86400 ? (s / 3600).toFixed(1).replace(/\.0$/, "") + " h" : Math.round(s / 86400) + " d";
}
function apHeard(s) { // d = direct in the last 30 min, v = via a digipeater, o = old
  const now = Date.now() / 1000;
  if (now - s.last > 1800) return "o";
  return s.last_direct && now - s.last_direct < 1800 ? "d" : "v";
}
function apVisible(s) {
  const age = +$("apAge").value;
  if (age && Date.now() / 1000 - s.last > age) return false;
  if ($("apDirect").checked && !(s.last_direct && (!age || Date.now() / 1000 - s.last_direct < age))) return false;
  if (s.killed) return false;
  const q = $("apFind").value.trim().toUpperCase();
  if (q && !s.call.toUpperCase().includes(q) && !(s.owner || "").toUpperCase().includes(q)) return false;
  return true;
}
function apInitMap() {
  if (AP.map || typeof L === "undefined") return;
  AP.map = L.map("apMap", { zoomControl: true, worldCopyJump: true }).setView([AP.homeLat || 53.5, AP.homeLon || -113.5], 8);
  L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
    maxZoom: 18, attribution: '© <a href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener">OpenStreetMap</a>'
  }).addTo(AP.map);
  AP.layer = L.layerGroup().addTo(AP.map);
  apDark();
}
function apDark() { $("apMap").classList.toggle("dark", $("apDark").checked); localStorage.setItem("apDark", $("apDark").checked ? "1" : "0"); }
function apPopup(s) {
  const bits = [];
  if (s.object) bits.push(`${s.type === "item" ? "Item" : "Object"} from ${esc(s.owner)}`);
  if (s.cmt) bits.push(esc(s.cmt));
  if (s.status) bits.push(`<i>${esc(s.status)}</i>`);
  const mv = [];
  if (s.kmh > 0) mv.push(`${s.kmh} km/h`);
  if (s.crs >= 0 && s.kmh > 0) mv.push(`heading ${s.crs}°`);
  if (s.alt !== undefined) mv.push(`${s.alt.toLocaleString()} m up`);
  if (mv.length) bits.push(mv.join(", "));
  if (s.km !== undefined) bits.push(`${s.km < 10 ? s.km.toFixed(1) : Math.round(s.km)} km at ${s.brg}° from you`);
  const h = apHeard(s);
  bits.push(`Last heard ${apAgo(s.last)} ago${s.band ? " on " + esc(s.band) : ""}, ${h === "d" || (h === "o" && s.last_direct && s.last_direct >= s.last) ? "direct" : s.via ? "via " + esc(s.via) : "via a digipeater"} · ${s.n} packet${s.n === 1 ? "" : "s"}`);
  const base = (s.object ? s.call : s.call).replace(/ /g, "");
  return `<div class="appop"><b>${apSym(s.sym, s.type)} ${esc(s.call)}</b> <a href="https://aprs.fi/#!call=a%2F${encodeURIComponent(base)}" target="_blank" rel="noopener">aprs.fi</a><br>${bits.join("<br>")}</div>`;
}
function apDraw() {
  if (!AP.map) return;
  const keep = new Set();
  const tracks = $("apTracks").checked;
  for (const s of AP.st.values()) {
    if (s.lat === undefined || !apVisible(s)) continue;
    keep.add(s.call);
    const h = apHeard(s);
    const hf = s.band && s.band !== "2m";
    const html = `<div class="apm ${h}"><span class="apsym">${apSym(s.sym, s.type)}</span><span class="aplbl">${esc(s.call)}${hf ? ` <span class="apband">${esc(s.band)}</span>` : ""}</span></div>`;
    let m = AP.marks.get(s.call);
    if (!m) {
      m = L.marker([s.lat, s.lon], { icon: L.divIcon({ className: "apicon", html, iconSize: null, iconAnchor: [11, 11] }), title: s.call });
      m.bindPopup(() => apPopup(AP.st.get(s.call) || s));
      m.addTo(AP.layer);
      AP.marks.set(s.call, m);
    } else {
      m.setLatLng([s.lat, s.lon]);
      if (m._apHtml !== html) m.setIcon(L.divIcon({ className: "apicon", html, iconSize: null, iconAnchor: [11, 11] }));
    }
    m._apHtml = html;
    let ln = AP.lines.get(s.call);
    if (tracks && s.track && s.track.length > 1) {
      if (!ln) { ln = L.polyline(s.track, { color: h === "d" ? "#3ddc84" : "#4aa3ff", weight: 2, opacity: .7 }).addTo(AP.layer); AP.lines.set(s.call, ln); }
      else ln.setLatLngs(s.track);
    } else if (ln) { AP.layer.removeLayer(ln); AP.lines.delete(s.call); }
  }
  for (const [c, m] of AP.marks) if (!keep.has(c)) { AP.layer.removeLayer(m); AP.marks.delete(c); const ln = AP.lines.get(c); if (ln) { AP.layer.removeLayer(ln); AP.lines.delete(c); } }
  if (AP.homeLat !== undefined && !AP.home) {
    AP.home = L.marker([AP.homeLat, AP.homeLon], { icon: L.divIcon({ className: "apicon", html: `<div class="apm me"><span class="apsym">📍</span><span class="aplbl">${esc((cfg && cfg.call) || "You")}</span></div>`, iconSize: null, iconAnchor: [11, 11] }), zIndexOffset: 1000, title: "Your grid square" }).addTo(AP.map);
  }
  if (!AP.fitted && AP.marks.size) {
    const pts = [...AP.marks.values()].map(m => m.getLatLng());
    if (AP.homeLat !== undefined) pts.push(L.latLng(AP.homeLat, AP.homeLon));
    AP.map.fitBounds(L.latLngBounds(pts).pad(0.15), { maxZoom: 11 });
    AP.fitted = true;
  }
}
function apList() {
  const rows = [...AP.st.values()].filter(apVisible).sort((a, b) => b.last - a.last);
  $("apCount").textContent = `${rows.length} shown, ${AP.st.size} heard`;
  $("apRows").innerHTML = rows.length ? rows.slice(0, 400).map(s => {
    const h = apHeard(s);
    return `<tr data-call="${esc(s.call)}" class="aprow"><td>${apSym(s.sym, s.type)}</td><td><span class="apdot ${h}"></span>${esc(s.call)}${s.lat === undefined ? ' <span class="dim">(no position)</span>' : ""}</td>` +
      `<td class="num">${s.km !== undefined ? Math.round(s.km) : ""}</td><td>${apAgo(s.last)}</td><td>${esc(s.band || "")}</td><td>${h === "d" ? "direct" : esc(s.via || "")}</td></tr>`;
  }).join("") : `<tr><td colspan="6" class="dim">${AP.st.size ? "None match the filters." : "No stations yet."}</td></tr>`;
}
function apPackets() {
  const q = $("apFind").value.trim().toUpperCase();
  const list = AP.pk.filter(p => !q || p.raw.toUpperCase().includes(q)).slice(-300).reverse();
  $("apPk").innerHTML = list.length ? list.map(p => `<tr><td>${fmtTime(p.t, true)}</td>` +
    `<td><a href="#" class="apgo" data-call="${esc(p.src)}">${esc(p.src)}</a></td><td>${esc(p.band || "")}</td><td>${p.direct ? "direct" : esc(p.via || "digi")}</td><td title="${p.gate === "sent" ? "Sent to APRS-IS (APRS-IS keeps the first copy it gets; another iGate may have been faster)" : p.gate ? "Not gated: " + esc(p.gate) : "iGate off"}">${p.gate === "sent" ? "✓" : p.gate ? `<span class="dim">${esc(p.gate)}</span>` : ""}</td><td class="apraw">${esc(p.raw)}</td></tr>`).join("")
    : `<tr><td colspan="6" class="dim">No packets yet.</td></tr>`;
}
function apStatus(d) {
  AP.info = d;
  $("apOff").classList.toggle("hidden", !!d.enabled);
  let t;
  if (!d.enabled) t = "APRS off";
  else if (!d.running) t = "APRS on, not running (no slice yet: is skimming started? See Status)";
  else t = `Slice ${esc(d.slice)} · ${(+d.mhz).toFixed(3)} MHz on ${esc(d.ant)}${d.rf_dbm !== undefined ? ` · <span title="The radio's own signal meter for this slice, now (strongest in the last minute). S9 is -73 dBm, S9+40 is -33 dBm. Around -100 dBm while a nearby station sends means the slice is not hearing it (antenna or receiver).">signal ${Math.round(d.rf_dbm)} dBm${d.rf_peak_dbm !== undefined ? ` (peak ${Math.round(d.rf_peak_dbm)})` : ""}</span>` : ""} · audio ${d.level_db > -150 ? Math.round(d.level_db) + " dBFS" : "none"} · ${d.frames} packet${d.frames === 1 ? "" : "s"}${d.tried !== undefined ? ` <span class="dim" title="Frames the demodulator found between HDLC flags, before the checksum test (6 demodulators, so one packet can count several times). Tried but no packets: tones heard, checksum failing. 0 while a station sends: no AFSK tones reach the decoder.">(${d.tried} tried)</span>` : ""}`;
  if (d.hf) t += ` · HF ${esc(d.hf.band)} ${(+d.hf.mhz).toFixed(4)} MHz from ${esc(d.hf.from)}: ${d.hf.frames} packet${d.hf.frames === 1 ? "" : "s"} <span class="dim">(${d.hf.tried} tried)</span>`;
  if (d.igate) t += ` · iGate ${esc(d.igate_call)}: ${esc(d.igate_state || "starting")}, ${d.igate_sent} gated`;
  $("apStat").innerHTML = t;
  // 2 m guard (0.30.0): on the 6700 the 2 m slice can go deaf (FM hiss only) when an HF panadapter is opened after it.
  const deaf = d.running && d.quiet_min >= 60;
  $("apDeaf").classList.toggle("hidden", !deaf);
  if (deaf) $("apDeaf").innerHTML = `<b>The 2 m slice may be deaf.</b> Not one 2 m packet, not even a broken one, in ${d.quiet_min >= 120 ? (d.quiet_min / 60).toFixed(1).replace(/\.0$/, "") + " hours" : d.quiet_min + " minutes"}${d.frames ? ` (${d.frames} decoded earlier)` : ""}. ` +
    `If stations near you are on the air (check aprs.fi), press Stop, then Start on the Status page. On the 6700 the 2 m slice stops hearing anything when another panadapter on ANT1/ANT2 is opened after it (by SmartSDR or another program), so open SmartSDR's panadapters before starting OctoSkim. Quiet areas at night can also go an hour without a packet.`;
  apFarthest();
}
function apFarthest() { // farthest station heard in the last 24 h, per band
  const now = Date.now() / 1000, best = {};
  for (const s of AP.st.values()) {
    if (s.km === undefined || now - s.last > 86400 || s.object) continue;
    const b = s.band || "2m";
    if (!best[b] || s.km > best[b].km) best[b] = s;
  }
  const keys = Object.keys(best).sort((a, b) => parseInt(b) - parseInt(a));
  $("apFar").classList.toggle("hidden", !keys.length);
  $("apFar").innerHTML = keys.length ? "Farthest heard, last 24 h: " + keys.map(b => { const s = best[b];
    return `${esc(b)} <a href="#" class="apgo" data-call="${esc(s.call)}">${esc(s.call)}</a> ${Math.round(s.km).toLocaleString()} km${s.last_direct ? "" : " (via digi)"}`; }).join(" · ") : "";
}
async function apPoll() {
  if ($("tab-aprs").classList.contains("hidden")) return;
  let d;
  try { d = await (await fetch(`/api/aprs?t=${AP.t}&seq=${AP.seq}`)).json(); } catch (e) { return; }
  if (d.seq < AP.seq) { AP.st.clear(); AP.pk = []; AP.seq = 0; AP.t = 0; } // OctoSkim restarted
  if (d.home_lat !== undefined) { AP.homeLat = d.home_lat; AP.homeLon = d.home_lon; }
  for (const s of d.stations || []) AP.st.set(s.call, s);
  AP.pk.push(...(d.packets || []));
  if (AP.pk.length > 600) AP.pk = AP.pk.slice(-500);
  AP.seq = d.seq || AP.seq;
  AP.t = (d.now || 0) - 2;
  apStatus(d);
  apInitMap();
  apDraw();
  apList();
  apPackets();
}
function apShow() {
  $("apDark").checked = localStorage.getItem("apDark") !== "0";
  apPoll().then(() => { if (AP.map) AP.map.invalidateSize(); });
  if (!AP.timer) AP.timer = setInterval(apPoll, 5000);
}
function apFocus(call) {
  const m = AP.marks.get(call);
  if (m && AP.map) { AP.map.setView(m.getLatLng(), Math.max(AP.map.getZoom(), 11)); m.openPopup(); $("apMap").scrollIntoView({ block: "nearest" }); }
  else toast(`${call}: no position heard${AP.st.get(call) && !apVisible(AP.st.get(call)) ? " in the shown time" : ""}`);
}
$("apRows").addEventListener("click", e => { const r = e.target.closest("tr[data-call]"); if (r) apFocus(r.dataset.call); });
$("apFar").addEventListener("click", e => { const a = e.target.closest(".apgo"); if (a) { e.preventDefault(); apFocus(a.dataset.call); } });
$("apPk").addEventListener("click", e => { const a = e.target.closest(".apgo"); if (a) { e.preventDefault(); apFocus(a.dataset.call); } });
for (const id of ["apAge", "apDirect", "apTracks"]) $(id).addEventListener("change", () => { apDraw(); apList(); });
$("apFind").addEventListener("input", () => { apDraw(); apList(); apPackets(); });
$("apDark").addEventListener("change", apDark);
