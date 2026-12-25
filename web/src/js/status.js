// ---------- status page ----------
async function iqRecord(i) {
  const r = await post("/api/iq/record", new URLSearchParams({ stream: i, seconds: 60 }).toString());
  if (!r.ok) toast(r.error || "Could not start the recording"); else toast("Recording 60 s of IQ");
  pollStatus();
}
function dur(s) {
  if (s == null || s < 0) return "";
  const d = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60);
  return (d ? d + "d " : "") + (d || h ? h + "h " : "") + m + "m";
}
function kvList(rows) {
  const r = rows.filter(([, v]) => v !== undefined && v !== null && v !== "");
  return r.length ? `<dl class="kv">${r.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${v}</dd>`).join("")}</dl>` : `<div class="sub">Not reported.</div>`;
}
function meterRow(m) {
  const u = (m.unit || "").toLowerCase();
  const has = m.value !== undefined;
  let txt = has ? m.value.toFixed(u.startsWith("deg") || u === "volts" || u === "amps" ? 1 : 0) : "–";
  let unit = { degc: "°C", degf: "°F", volts: "V", amps: "A", rpm: "rpm", dbm: "dBm", dbfs: "dBFS", swr: ":1", watts: "W" }[u] || m.unit;
  if (has && u === "degc") txt += "°C / " + (m.value * 9 / 5 + 32).toFixed(0) + "°F", unit = "";
  const span = m.hi - m.low;
  const pct = has && span > 0 ? Math.max(0, Math.min(100, (m.value - m.low) / span * 100)) : 0;
  const cls = u.startsWith("deg") ? (pct > 70 ? "bad" : pct > 55 ? "warn" : "") : "";
  const name = { PATEMP: "PA temperature", "+13.8A": "Supply (before fuse)", "+13.8B": "Supply (after fuse)", MAINFAN: "Main fan", PAFAN: "PA fan" }[m.nam] || m.nam;
  return `<div class="meter" title="${esc(m.desc || "")}"><span>${esc(name)}</span><div class="bar"><i class="${cls}" style="width:${pct}%"></i></div><b>${has ? esc(txt + (unit ? " " + unit : "")) : "–"}</b></div>`;
}
function sUnits(dbm) {
  if (dbm == null) return "";
  if (dbm > -73) return "S9+" + Math.round(dbm + 73);
  return "S" + Math.max(0, Math.min(9, Math.round(9 + (dbm + 73) / 6)));
}

async function pollStatus() {
  let st;
  try { st = await (await fetch("/api/status")).json(); } catch (e) { return; }
  try { spData = await (await fetch("/api/spots?" + spotQuery())).json(); } catch (e) { }
  const r = st.radio || {}, info = r.info || {}, ver = r.version || {}, rad = r.radio || {}, gps = r.gps || {}, il = r.interlock || {}, h = st.host || {};
  const meters = r.meters || [];
  const health = meters.filter(m => (m.src === "RAD" || m.src === "TX-" || m.src === "AMP") && /^(deg|temp|volts|amps|rpm)/i.test(m.unit || ""));
  const radioCard = `<div class="card scard"><h4>Radio</h4>${kvList([
    ["Model", esc(info.model || state?.radio_model || "")],
    ["Name", esc(rad.nickname || info.name || "")],
    ["Callsign", esc(rad.callsign || info.callsign || "")],
    ["Serial", esc(info.chassis_serial || "")],
    ["Firmware", esc(info.software_ver || ver["SmartSDR-MB"] || "")],
    ["Up for", r.uptime != null ? dur(r.uptime) : ""],
    ["Address", esc([info.ip, info.mac].filter(Boolean).join(" · "))],
    ["Receivers", info.scu ? `${esc(info.scu)} SCU · ${esc(info.slice || "")} slices` : ""],
    ["Slices available", rad.slices != null ? esc(rad.slices) : ""],
    ["Pans available", rad.panadapters != null ? esc(rad.panadapters) : ""],
    ["Region", esc(rad.region || info.region || "")],
    ["Reference", esc(rad["oscillator.state"] || rad["oscillator.setting"] || "")],
    ["Transmitter", esc([il.state, il.reason].filter(Boolean).join(" · "))],
  ])}</div>`;
  // Radio load: the 6700 reports no CPU/DSP load, so judge it by what it does report: slices and pans in use, and
  // whether it still sends all the audio (an overworked radio quietly sends fewer DAX packets).
  let loadRow = "";
  const sTot = +(info.slice || state?.max_slices || 0);
  if (sTot && rad.slices != null) {
    const sUsed = Math.max(0, sTot - +rad.slices), pUsed = rad.panadapters != null ? Math.max(0, sTot - +rad.panadapters) : null;
    const worst = st.worst_audio_pct_hour;
    let word, col;
    // Measured on VE6KDX's 6700 (13-Dec): when overloaded it drops 85 ms blocks on every slice about twice a second.
    // That wrecks WSPR (2-minute signals: 83-85% audio gave ~0.2 decodes a slot against 25-30 at 99.8%); FT8/FT4 cope.
    if (worst != null && worst < 70) { word = "overloaded: WSPR slots get skipped"; col = "var(--bad)"; }
    else if (worst != null && worst < 98) { word = "at its limit: WSPR loses decodes (FT8/FT4 cope)"; col = "var(--warn)"; }
    else if (sUsed * 2 < sTot && (pUsed == null || pUsed * 2 < sTot)) { word = "light"; col = "var(--ok)"; }
    else { word = "busy, keeping up"; col = "var(--ok)"; }
    const parts = [`${sUsed} of ${sTot} slices`];
    if (pUsed != null) parts.push(`${pUsed} of ${sTot} pans`);
    parts.push(worst != null ? `worst audio ${st.worst_audio_minutes >= 60 ? "last hour" : "last " + st.worst_audio_minutes + " min"} ${(+worst).toFixed(1)}%` : "audio: measuring...");
    loadRow = `<div class="loadrow" title="The radio does not report its own CPU load. This is worked out from what it does report: slices and panadapters in use, and whether it still sends all the audio. An overworked radio quietly sends fewer audio packets."><span>Radio load</span><div><b style="color:${col}">${word}</b><div class="sub">${parts.join(" · ")}</div></div></div>`;
  }
  const healthCard = `<div class="card scard"><h4>Radio health</h4>${loadRow}${health.length ? health.map(meterRow).join("") : `<div class="sub">Waiting for the radio's meters...</div>`}</div>`;
  const gpsStatus = gps.status || info.gps || "";
  const gpsPresent = gpsStatus && !/not present/i.test(gpsStatus);
  const gpsCard = `<div class="card scard"><h4>GPS</h4>${gpsPresent ? kvList([
    ["Status", esc(gps.status || info.gps || "")],
    ["Grid", esc(gps.grid || "")],
    ["Position", gps.lat ? esc(`${gps.lat}, ${gps.lon}`) : ""],
    ["Altitude", esc(gps.altitude || "")],
    ["Satellites", gps.tracked ? esc(`${gps.tracked} tracked / ${gps.visible} visible`) : ""],
    ["Freq. error", esc(gps.freq_error || "")],
    ["GPS time", esc(gps.time || "")],
  ]) : `<div class="sub">No GPS fitted${gpsStatus ? "" : " (not reported)"}.</div>`}</div>`;
  const levels = {};
  for (const m of meters) if (m.src === "SLC" && m.nam === "LEVEL" && m.value !== undefined) levels[m.num] = m.value;
  const audio = st.audio || [];
  const audioCard = `<div class="card scard" style="grid-column: 1 / -1"><h4>OctoSkim's slices</h4>${audio.length ? `<div class="tscroll"><table><thead><tr><th>Slice</th><th>Band</th><th>Mode</th><th>Dial MHz</th><th>Antenna</th><th>DAX</th><th title="Everything the radio hears in the 1300-1700 Hz filter (mostly the band noise), in dBm and S-units: S9 = -73 dBm, 6 dB per S-unit">Level in filter (noise)</th><th>Audio last minute</th><th>Lost on the way</th></tr></thead><tbody>${audio.map(a => {
    const lvl = levels[a.slice];
    const pct = a.per_min >= 0 ? a.per_min / a.expected_per_min * 100 : null;
    return `<tr><td><b>${a.src ? esc(a.src) : esc(a.letter)}</b></td><td>${esc(bandOf(a.dial_mhz))}</td><td>${esc(a.mode || modeOfFreq(a.dial_mhz))}</td><td>${a.dial_mhz.toFixed(4)}</td><td>${esc((a.ant || "–").replace("_", " "))}${a.tx ? ' <span class="sub" title="This slice is the transmit slice">TX</span>' : ""}</td><td>${a.dax || "–"}</td>
      <td>${lvl !== undefined ? `${lvl.toFixed(0)} dBm (${sUnits(lvl)})` : "–"}</td>
      <td style="color:${pct == null ? "inherit" : pct >= 97 ? "var(--ok)" : pct >= 85 ? "var(--warn)" : "var(--bad)"}">${pct == null ? "measuring..." : pct.toFixed(0) + "% (" + a.per_min + " packets)"}</td>
      <td>${a.lost_per_min >= 0 ? a.lost_per_min : "–"}</td></tr>`;
  }).join("")}</tbody></table></div>` : `<div class="sub">Not running.</div>`}</div>`;
  // Clock check from the decodes: other stations' clocks vary, but their median DT sits near 0 s when ours is right.
  const nowS = Date.now() / 1000 + skew;
  const dts = decodes.filter(d => d.slot >= nowS - 3600 && typeof d.dt === "number").map(d => d.dt).sort((a, b) => a - b);
  let clockCheck = "";
  if (dts.length >= 5) {
    const med = dts[Math.floor(dts.length / 2)];
    const col = Math.abs(med) <= 0.5 ? "var(--ok)" : Math.abs(med) <= 1.0 ? "var(--warn)" : "var(--bad)";
    const word = Math.abs(med) <= 0.5 ? "good" : Math.abs(med) <= 1.0 ? "a little off" : "off: check the PC clock";
    clockCheck = `<span style="color:${col}">${word}</span><div class="sub">median DT ${med >= 0 ? "+" : ""}${med.toFixed(1)} s, ${dts.length} decodes in the last hour</div>`;
  } else clockCheck = `<span class="sub">needs a few decodes first</span>`;
  const memUsed = h.mem_total_mb ? Math.round((h.mem_total_mb - h.mem_avail_mb) / h.mem_total_mb * 100) : null;
  // Fixed-width numbers and fixed table columns, so nothing moves when a figure changes.
  const pctBar = (p, cls) => p == null ? "" : `<div class="bar"><i class="${cls || ""}" style="width:${Math.max(0, Math.min(100, p))}%"></i></div>`;
  const memPct = memUsed;
  const fsMemPct = h.proc_mem_mb != null && h.mem_total_mb ? h.proc_mem_mb / h.mem_total_mb * 100 : null;
  const res = `<table class="res"><colgroup><col style="width:22%"><col style="width:39%"><col style="width:39%"></colgroup>
    <thead><tr><th></th><th>Whole PC</th><th>OctoSkim</th></tr></thead><tbody>
    <tr><td class="lbl">CPU</td>
      <td>${h.cpu_pct != null ? pctBar(h.cpu_pct) + `<span class="num">${(+h.cpu_pct).toFixed(1)} %</span>` : h.load1 != null ? `<span class="num">load ${h.load1}</span>` : "–"}</td>
      <td>${h.proc_cpu_pct != null ? pctBar(h.proc_cpu_pct) + `<span class="num">${(+h.proc_cpu_pct).toFixed(1)} %</span>` : "–"}</td></tr>
    <tr><td class="lbl">Memory</td>
      <td>${memPct != null ? pctBar(memPct) + `<span class="num">${memPct} % of ${(h.mem_total_mb / 1024).toFixed(1)} GB</span>` : "–"}</td>
      <td>${h.proc_mem_mb != null ? pctBar(fsMemPct) + `<span class="num">${h.proc_mem_mb} MB</span>` : "–"}</td></tr>
    </tbody></table>`;
  const pcCard = `<div class="card scard"><h4>This PC</h4>${kvList([
    ["Computer", esc(h.hostname || "")],
    ["OctoSkim", "v" + esc(st.version)],
    ["Up for", dur(h.uptime)],
    ["CPU temp", h.cpu_temp_c != null ? `${h.cpu_temp_c.toFixed(0)}°C` : ""],
  ])}${res}</div>`;
  const timeCard = `<div class="card scard"><h4>Time</h4>${kvList([
    ["Clock check", clockCheck],
    ["Radio clock", st.radio_clock_offset_s == null ? (st.audio && st.audio.length ? "not used (audio timed by this PC)" : "") : Math.abs(st.radio_clock_offset_s) < 0.2 ? "agrees with this PC" : Math.abs(st.radio_clock_offset_s) > 86400 ? `not set (${(Math.abs(st.radio_clock_offset_s) / 86400).toFixed(0)} days off)<div class="sub">Harmless: OctoSkim times the audio by this PC's clock and the radio's packet counter</div>` : `${Math.abs(st.radio_clock_offset_s).toFixed(2)} s ${st.radio_clock_offset_s > 0 ? "behind" : "ahead of"} this PC<div class="sub">Time of day from this PC; the radio's timestamps only space the audio</div>`],
    ["PC clock", h.clock_synced == null ? "" : h.clock_synced ? `synced (±${h.clock_error_ms} ms)` : `<span style="color:var(--bad)">NOT synced: WSPR needs the clock within 1 s</span>`],
    ["Dropped by PC", h.udp_rcvbuf_errors >= 0 ? `${h.udp_rcvbuf_errors} UDP packets since boot` : ""],
  ])}<h4 style="margin-top:14px">Spot feeds</h4>${kvList((st.feeds || "").split("; ").filter(Boolean).map(x => { const i = x.indexOf(": "); return [esc(x.slice(0, i)), esc(x.slice(i + 2))]; }))}</div>`;
  // CW skimmer: DAX IQ streams.
  const iq = st.iq || [], rec = st.iq_rec || { state: "idle" };
  const recBusy = rec.state === "recording" || rec.state === "saving";
  const iqCard = iq.length ? `<div class="card scard" style="grid-column: 1 / -1"><h4>IQ streams</h4><div class="tscroll"><table><thead><tr><th>Band</th><th title="What OctoSkim decodes from this stream">Modes</th><th>Centre MHz</th><th title="The antenna the radio reports for this stream's panadapter">Antenna</th><th>IQ ch</th><th>Width</th><th title="IQ samples per second arriving, against the rate asked for">IQ arriving</th><th>Packets/s</th><th title="Packets missing according to the radio's packet counter">Lost / min</th><th title="Average power of the whole stream, dB below full scale">Level</th><th></th></tr></thead><tbody>${iq.map((q, i) => {
    const rate = q.rate_class || q.rate_set;
    const pct = q.rate_measured >= 0 && rate ? q.rate_measured / rate * 100 : null;
    const col = pct == null ? "inherit" : pct >= 99 ? "var(--ok)" : pct >= 90 ? "var(--warn)" : "var(--bad)";
    const btn = q.stream && canControl ? `<button class="small" ${recBusy || !q.packets ? "disabled" : ""} onclick="iqRecord(${i})">Record 60 s</button>` : "";
    return `<tr><td><b>${esc(q.band)} m</b></td><td>${esc(q.modes || "–")}</td><td>${q.centre_mhz.toFixed(3)}</td><td${q.ant_radio && q.ant && q.ant_radio !== q.ant ? ` style="color:var(--bad)" title="Should be ${esc(q.ant)}: OctoSkim is moving it"` : ""}>${esc((q.ant_radio || q.ant || "–").replace("_", " "))}</td><td>${q.channel}</td><td>${q.rate_class ? q.rate_class / 1000 + " kHz" : q.stream ? "?" : "–"}</td>
      <td style="color:${col}">${!q.stream ? "–" : pct == null ? "measuring..." : pct.toFixed(1) + "% (" + (q.rate_measured / 1000).toFixed(1) + " k/s)"}</td>
      <td>${q.packets_per_s >= 0 ? q.packets_per_s : "–"}</td><td>${q.lost_per_min >= 0 ? q.lost_per_min : "–"}</td>
      <td>${q.level_dbfs != null ? q.level_dbfs.toFixed(1) + " dBFS" : "–"}</td><td>${btn}</td></tr>${q.note ? `<tr><td></td><td colspan="10" class="sub" style="color:var(--warn)">${esc(q.note)}</td></tr>` : ""}`;
  }).join("")}</tbody></table></div>
  <div class="sub" style="margin-top:8px">${rec.state === "idle" ? "Recordings are IQ WAV files (I left, Q right, 32-bit float, about 1.5 MB per second at 192 kHz), saved next to the settings file. HDSDR and SDR# can play them." :
    rec.state === "recording" ? `Recording ${esc(rec.band)} m: ${rec.done_s.toFixed(0)} of ${rec.seconds} s...` :
    rec.state === "saving" ? "Saving the file..." :
    rec.state === "done" ? `Saved ${esc(rec.band)} m, ${rec.done_s.toFixed(0)} s, ${rec.size_mb} MB${rec.zero_s > 0 ? `, ${rec.zero_s.toFixed(2)} s of it lost packets (filled with silence)` : ""}:<br><code style="user-select:all">${esc(rec.path)}</code>` :
    `<span style="color:var(--bad)">Recording failed: ${esc(rec.error)}</span>`}</div></div>` : "";
  // Four short columns (VE6KDX, 16-Dec): Radio | health + this PC | GPS + time and feeds | spots and log.
  const col = (...c) => `<div class="scol">${c.join("")}</div>`;
  // The operator's own slices OctoSkim leaves alone (0.34.1)
  const ys = (state && state.yours) || [];
  const yoursCard = ys.length ? `<div class="card scard"><h4>${state.mflex === 1 ? "SmartSDR's slices" : "Your slices"}</h4><div class="sub" style="margin-bottom:6px">${state.mflex === 1 ? "On your SmartSDR station. OctoSkim is a separate station (multiFLEX) with letters of its own, and leaves these alone." : "OctoSkim sees these and leaves them alone."}</div>` +
    ys.map(y => `<div class="loadrow yourSl" style="opacity:.75"><span><b>${esc(y.letter)}</b></span><div>${(+y.mhz).toFixed(4)} MHz ${esc(y.mode)}${y.ant ? " · " + esc(y.ant) : ""}${y.dax ? " · DAX audio " + y.dax : ""}${y.tx ? " · TX" : ""}<div class="sub">${y.kept ? "kept for you" : "yours"}</div></div></div>`).join("") + `</div>` : "";
  $("statusCards").innerHTML = radioCard + col(healthCard, pcCard, yoursCard) + col(gpsCard, timeCard) + col(spotsCard(), agCard(st.ag), ampCard()) + audioCard + iqCard;
  const groups = Object.entries(r).filter(([k, v]) => v && typeof v === "object" && !Array.isArray(v));
  const brk = k => String(k).replace(/([_.])/g, "$1\u200b"); // lets long names wrap at _ and .
  $("statusRaw").innerHTML = groups.map(([g, o]) => `<div class="card scard raw"><h4>${esc(g)}</h4>${kvList(Object.entries(o).map(([k, v]) => [brk(k), esc(v)]))}</div>`).join("")
    + `<div class="card scard" style="grid-column: 1 / -1"><h4>Meters (${meters.length})</h4><div class="tscroll"><table><thead><tr><th>#</th><th>Source</th><th>Name</th><th>Value</th><th>Unit</th><th>Description</th></tr></thead><tbody>${meters.map(m => `<tr><td>${m.id}</td><td>${esc(m.src)} ${m.num}</td><td>${esc(m.nam)}</td><td>${m.value !== undefined ? m.value : "–"}</td><td>${esc(m.unit)}</td><td>${esc(m.desc)}</td></tr>`).join("")}</tbody></table></div></div>`;
}

// ---------- radios on the network ----------
async function pollDiscovery() {
  let r;
  try { r = await (await fetch("/api/discovery")).json(); } catch (e) { return; }
  const el = $("found");
  if (!dirty && !$("host").value.trim() && r.radios.length === 1) await loadConfig(); // OctoSkim may have filled it in
  const cur = $("host").value.trim();
  if (r.radios.length) {
    el.innerHTML = "Found on your network:" + r.radios.map(x => {
      const name = [x.model, x.callsign, x.nickname && x.nickname !== x.callsign ? `"${x.nickname}"` : ""].filter(Boolean).join(" ");
      const busy = x.inuse_host ? ` · in use by ${esc(x.inuse_host)}` : x.status ? ` · ${esc(x.status)}` : "";
      const btn = x.ip === cur ? `<b style="color:var(--ok)">selected</b>` : `<button type="button" data-ip="${esc(x.ip)}" style="padding:2px 10px">Use this radio</button>`;
      return `<div style="display:flex;gap:10px;align-items:center;margin-top:4px"><span>${esc(name)} at <b>${esc(x.ip)}</b>${busy}</span>${btn}</div>`;
    }).join("");
    el.querySelectorAll("button[data-ip]").forEach(b => b.addEventListener("click", () => { $("host").value = b.dataset.ip; markDirty(); pollDiscovery(); }));
  } else {
    el.textContent = r.listening ? "Looking for radios on your network..." : "Radios on your network are listed here while OctoSkim is stopped.";
  }
}



/// Antenna Genius (0.33.0): one row per AG port, what OctoSkim set on it or why it left it alone.
function agSrc(s) {
  return ({FLEX: "follows the radio", AUTO: "follows its own band data", BCD: "follows BCD band data", P2P: "follows P2P band data", MANUAL: "manual"})[s] || s || "–";
}

/// Amplifier module (0.38.0): which slice carries the band data to the amp, from /api/state.
function ampCard() {
  if (!modOn("amp")) return "";
  const a = (state && state.amp) || {};
  return `<div class="card scard"><h4>Amplifier</h4>${kvList([
    ["Band data", a.mhz > 0 ? esc(bandOf(a.mhz)) : "No TX slice: the radio reports any band"],
    ["Carried by", a.slice ? `slice ${esc(a.slice)} (${(+a.mhz).toFixed(4)} MHz)` : a.mhz > 0 ? `<span style="color:var(--warn)">${esc(a.note || "waiting for the radio")}</span>` : ""],
  ])}<div class="sub" style="margin-top:4px">${cfg && cfg.sched_on ? "Each time slot can pick its own amp band on the Schedule page." : "Set under Settings > Amplifier."}</div></div>`;
}
function agCard(ag) {
  if (!ag || !ag.on) return "";
  const ok = /^connected/.test(ag.state || "");
  const ports = (ag.ports || []).map(p => {
    const now = [p.band && p.band !== "?" && p.band !== "None" ? p.band : "", p.rxant ? "RX " + p.rxant : "", p.txant && p.txant !== p.rxant ? "TX " + p.txant : ""].filter(Boolean).join(" · ");
    const who = p.ours ? `<span style="color:var(--ok)">OctoSkim (${esc(p.input)})</span>` : `<span class="sub" style="margin:0">${esc(agSrc(p.source))}${p.bound ? " · bound to " + esc(p.bound) : ""}</span>`;
    return [`Port ${esc(p.port)}`, `${who}${now ? `<div class="sub" style="margin:2px 0 0">${esc(now)}${p.tx ? " · <b>TX</b>" : ""}</div>` : ""}${p.why ? `<div class="sub" style="margin:2px 0 0">${esc(p.why)}</div>` : ""}`];
  });
  return `<div class="card scard"><h4>Antenna Genius</h4>${kvList([
    ["Link", `<span class="dot ${ok ? "ok" : "warn"}" style="display:inline-block;margin-right:6px"></span>${esc(ag.state || "")}${ag.version ? `<div class="sub" style="margin:2px 0 0">firmware ${esc(ag.version)}</div>` : ""}`],
    ...ports,
  ])}</div>`;
}

/// Settings > Antenna Genius: what the AG reported (ports, bindings, antennas per band). Read-only.
async function pollAgLive() {
  const box = $("agLive");
  if (!box || box.closest("fieldset").classList.contains("hidden")) return;
  let ag;
  try { ag = (await (await fetch("/api/status")).json()).ag; } catch (e) { return; }
  box.innerHTML = agLiveHtml(ag);
}

function agLiveHtml(ag) {
  if (!ag || !ag.on) return `<p class="hint">Tick the box above and Save to connect to the Antenna Genius. Its ports and antennas then show here.</p>`;
  const ok = /^connected/.test(ag.state || "");
  const nm = s => esc(String(s || "").replace(/_/g, " "));
  let h = `<h4 class="agh">Link</h4><div class="aglink"><span class="dot ${ok ? "ok" : "warn"}"></span>${esc(ag.state || "")}${ag.version ? ` · firmware ${esc(ag.version)}` : ""}</div>`;
  if (!ok) return h;
  const ports = ag.ports || [];
  h += `<h4 class="agh">Ports</h4><div class="agports">`;
  for (const p of ports) {
    const bind = p.serial ? `${esc(p.bound)} of ${p.this_radio ? "this radio" : "radio " + esc(p.serial)}` : `not bound${p.input ? ` · OctoSkim uses it for ${esc(p.input)}` : ""}`;
    const who = p.ours ? `<b class="agours">OctoSkim (${esc(p.input)})</b>` : esc(agSrc(p.source));
    const band = p.band && p.band !== "None" ? esc(p.band) : "–";
    h += `<div class="agport"><div class="agpn">Port ${esc(p.port)}</div>${kvList([
      ["Bound to", bind],
      ["In charge", who + (p.tx ? " · <b>transmitting</b>" : "")],
      ["OctoSkim skims", p.bands ? esc(p.bands.replace(/\+/g, ", ")) : "–"],
      ["Band now", band],
      ["RX antenna", nm(p.rxant) || "–"],
      ["TX antenna", nm(p.txant) || "–"],
    ])}${p.why ? `<div class="hint" style="margin-top:6px">${esc(p.why)}</div>` : ""}</div>`;
  }
  h += `</div>`;
  const bands = ag.bands || [], ants = ag.ants || [];
  if (!ants.length) return h;
  // only bands that some antenna covers, in the AG's order
  const used = bands.filter(b => ants.some(a => ((a.rx | a.tx) >> b.id) & 1));
  const on = { rx: {}, tx: {} };
  for (const p of ports) { if (p.rxid) on.rx[p.rxid] = p.port; if (p.txid) on.tx[p.txid] = p.port; }
  const skim = new Set(ports.flatMap(p => (p.bands || "").split("+").filter(Boolean)));
  h += `<h4 class="agh">Antennas</h4><div class="tscroll"><table class="agt"><tr><th>#</th><th>Antenna</th>${used.map(b => `<th class="${skim.has(b.name) ? "agsk" : ""}">${esc(b.name)}</th>`).join("")}<th>In use</th></tr>`;
  for (const a of ants) {
    const r = on.rx[a.id], t = on.tx[a.id];
    const now = r && r === t ? `Port ${r}` : [r ? `RX ${r}` : "", t ? `TX ${t}` : ""].filter(Boolean).join(", ");
    h += `<tr class="${on.rx[a.id] || on.tx[a.id] ? "agon" : ""}"><td>${a.id}</td><td>${nm(a.name)}</td>${used.map(b => {
      const rx = (a.rx >> b.id) & 1, tx = (a.tx >> b.id) & 1;
      return `<td class="${rx || tx ? "agc" : ""}">${rx && tx ? "RX<br>TX" : rx ? "RX" : tx ? "TX" : ""}</td>`;
    }).join("")}<td>${esc(now)}</td></tr>`;
  }
  h += `</table></div><p class="hint">From the Antenna Genius: change antennas and their bands in its own app. Highlighted columns are bands OctoSkim skims now; highlighted rows are antennas a port is using.</p>`;
  return h;
}

// Settings > Antenna Genius: one radio input can only be fed by one port
function agMapGuard(e) {
  const a = $("agA"), b = $("agB");
  if (!a || !b || !a.value || a.value !== b.value) return;
  const other = e && e.target === a ? b : a;
  other.value = other.value === "ANT1" ? "ANT2" : "ANT1";
}
["agA", "agB"].forEach(id => { const el = $(id); if (el) el.addEventListener("change", agMapGuard); });
