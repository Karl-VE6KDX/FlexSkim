// ---------- tabs, start/stop ----------
// WSPR tab: band cards and the decode list, switched by the Bands / Decodes buttons (remembered on this device).
let wsprSub = localStorage.getItem("wsprSub") || "decodes";
function showWsprSub(on) {
  $("wsprSub").classList.toggle("hidden", !on);
  $("tab-decodes").classList.toggle("hidden", !on || wsprSub !== "decodes");
  $("tab-bands").classList.toggle("hidden", !on || wsprSub !== "bands");
  document.querySelectorAll("#wsprSub button").forEach(x => x.classList.toggle("on", x.dataset.sub === wsprSub));
  if (on && wsprSub === "bands") renderCards();
  if (on && wsprSub === "decodes") renderTable();
}
document.querySelectorAll("#wsprSub button").forEach(b => b.addEventListener("click", () => {
  wsprSub = b.dataset.sub; localStorage.setItem("wsprSub", wsprSub); showWsprSub(true);
}));
document.querySelectorAll("#mainNav button").forEach(b => b.addEventListener("click", () => {
  document.querySelectorAll("#mainNav button").forEach(x => x.classList.toggle("active", x === b));
  for (const t of ["console", "cw", "rtty", "aprs", "spots", "sched", "status", "settings"]) $("tab-" + t).classList.toggle("hidden", t !== b.dataset.tab);
  document.body.classList.toggle("cxOn", b.dataset.tab === "console");
  if (b.dataset.tab === "sched") renderSchedAll();
  showWsprSub(b.dataset.tab === "wspr");
  showFtSub(b.dataset.tab === "ft8");
  // after the WSPR and FT8 sub-pages are hidden: measured before, the Console fitted below them (too short)
  if (b.dataset.tab === "console") { cxSize(); requestAnimationFrame(cxSize); cxRenderRail(); cxRenderSide(); cxPoll(); }
  if (b.dataset.tab === "status") pollStatus();
  if (b.dataset.tab === "cw") pollCw();
  if (b.dataset.tab === "rtty") pollRtty();
  if (b.dataset.tab === "spots") pollSpots();
  if (b.dataset.tab === "aprs") apShow();
  if (b.dataset.tab === "settings") pollDiscovery();
  history.replaceState(null, "", "#" + b.dataset.tab + (b.dataset.tab === "settings" ? "/" + setSec : ""));
}));
/// Opens a page ("status", "settings/report", ...): used by the header pills and links marked data-go.
function goTo(where) {
  const [tab, sec] = where.split("/");
  if (sec) showSec(sec);
  const b = document.querySelector(`#mainNav button[data-tab="${tab}"]`);
  if (b && !b.classList.contains("hidden")) b.click();
}
document.addEventListener("click", e => {
  const g = e.target.closest("[data-go]");
  if (g) { e.preventDefault(); goTo(g.dataset.go); }
});
/// Opens the page the address names (#sched, #settings/report, ...): at load and when a link changes it.
function route() {
  let h = location.hash.slice(1);
  if (!h && localStorage.getItem("startPage") === "console") h = "console";
  if (h.startsWith("settings/")) { showSec(h.slice(9)); h = "settings"; }
  if (h === "decodes" || h === "bands") { wsprSub = h; h = "wspr"; }
  if (h === "ftbands") { ftSub = "bands"; h = "ft8"; }
  let b = document.querySelector(`#mainNav button[data-tab="${h}"]`);
  if (!b || b.classList.contains("modoff") || b.classList.contains("hidden")) b = firstTab();
  b.click();
}
route();
window.addEventListener("hashchange", route);
$("btnRun").addEventListener("click", async () => {
  const starting = !(state && state.want_run);
  if (starting && dirty && !(await saveSettings())) { toast("Settings not saved, so not started"); return; }
  await post(starting ? "/api/start" : "/api/stop");
  pollState();
});

let pwOn = false;
async function setPassword(pw) {
  const j = await post("/api/password", "pw=" + encodeURIComponent(pw));
  if (j.ok) { $("pwNew").value = ""; toast(pw ? "Password set. Other devices will ask for it." : "Password removed."); checkControl(); }
}
$("pwSet").addEventListener("click", () => { const v = $("pwNew").value; if (!v) { toast("Type a password first."); return; } setPassword(v); });
$("pwClear").addEventListener("click", () => { if (confirm("Remove the password? Other devices can then change things without one (unless View only is on).")) setPassword(""); });
$("pwForget").addEventListener("click", e => { e.preventDefault(); localStorage.removeItem("fsToken"); toast("Password forgotten on this device."); checkControl(); });
// View only: other devices are refused changes unless the user allows it on the PC running OctoSkim.
async function checkControl() {
  let w;
  try { w = await (await fetch("/api/whoami", { headers: authHeader() })).json(); canControl = w.can_control; isLocal = w.local; } catch (e) { return; }
  for (const id of ["btnRun", "btnClear", "btnSave", "spClear"]) $(id).classList.toggle("hidden", !canControl);
  document.querySelectorAll("#form input, #form select").forEach(el => el.disabled = !canControl);
  $("remote_control").disabled = !isLocal;
  $("viewOnly").classList.toggle("hidden", canControl);
  // password (0.28.0): set/remove only here on the PC; other devices get a "forget" link once they've logged in
  pwOn = !!w.password;
  if (pwOn && !w.authed) localStorage.removeItem("fsToken"); // password changed since this device logged in
  $("pwNew").disabled = $("pwSet").disabled = $("pwClear").disabled = !isLocal;
  $("pwClear").classList.toggle("hidden", !pwOn);
  $("pwState").textContent = !isLocal ? "Set on the computer running OctoSkim." : pwOn ? "A password is set." : "No password: any device on your network can change things (unless View only).";
  $("pwForgetWrap").classList.toggle("hidden", isLocal || !localStorage.getItem("fsToken"));
  // View only: no Settings tab at all (it would look editable). Leave it if it was open.
  const st = document.querySelector('#mainNav button[data-tab="settings"]');
  st.classList.toggle("hidden", !canControl);
  if (!canControl && st.classList.contains("active")) firstTab().click();
  renderSchedAll(); // the Schedule tab stays visible in view-only mode, with its buttons off
}
(async () => {
  await loadConfig();
  await checkControl();
  setInterval(checkControl, 15000);
  await pollState();
  renderTable();
  tickClock();
  setInterval(tickClock, 1000);
  setInterval(pollState, 2000);
  setInterval(() => { if (!$("tab-status").classList.contains("hidden")) pollStatus(); }, 3000);
  setInterval(() => { if (!$("tab-cw").classList.contains("hidden")) pollCw(); }, 3000);
  setInterval(() => { if (!$("tab-rtty").classList.contains("hidden")) pollRtty(); }, 3000);
  setInterval(() => { if (!$("tab-spots").classList.contains("hidden")) pollSpots(); }, 5000);
  setInterval(pollAlerts, 10000); pollAlerts();
  setInterval(() => { if (!$("tab-ft8").classList.contains("hidden") || !$("tab-ftbands").classList.contains("hidden")) pollFt(); }, 3000);
  setInterval(() => { if (!$("tab-settings").classList.contains("hidden")) { pollDiscovery(); pollAgLive(); } }, 3000);
  setInterval(() => { if (!$("tab-decodes").classList.contains("hidden")) renderTable(); }, 30000);
  cxLoop();
})();
