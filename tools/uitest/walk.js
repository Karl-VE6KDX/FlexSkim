// OctoSkim walk-through test: drives the web page like a user, against a running OctoSkim (a simulated radio is fine).
// Opens every page and Settings section, flips every switch, tick box, drop-down, module and "how OctoSkim uses the
// radio" choice, saves, checks the settings changed, flips it back, saves, and checks the settings are exactly as
// before. Then Start, a live change (antenna), a band change (restart) and Stop.
//
//   node tools/uitest/walk.js http://localhost:18081 [--no-run]
//
// Needs Playwright (npm i playwright). Prints one line per check and a summary; exits 1 if anything failed.
// It changes the settings of the OctoSkim it talks to and puts them back at the end: don't point it at your station.
const { chromium } = require("playwright");
const BASE = process.argv[2] || "http://localhost:18081";
const NO_RUN = process.argv.includes("--no-run");
// Settings that OctoSkim itself writes, or that a test can't put back exactly
const VOLATILE = new Set(["sched_plan", "gui_client_id", "radio_model", "max_slices", "scus", "ant_list", "password_set",
  "plans", "wspr60_mhz", "setup_done"]);
let pass = 0, fail = 0;
const failures = [];
const ok = (cond, what) => { if (cond) { pass++; console.log("  ok   " + what); } else { fail++; failures.push(what); console.log("  FAIL " + what); } };
const strip = c => Object.fromEntries(Object.entries(c).filter(([k]) => !VOLATILE.has(k)));
const diff = (a, b) => Object.keys({ ...a, ...b }).filter(k => JSON.stringify(a[k]) !== JSON.stringify(b[k]));

(async () => {
  const browser = await chromium.launch();
  const p = await browser.newPage({ viewport: { width: 1360, height: 900 } });
  const errs = [];
  p.on("pageerror", e => errs.push(e.message));
  p.on("console", m => { if (m.type() === "error" && !/Failed to load resource/.test(m.text())) errs.push(m.text()); });
  const api = async path => (await p.request.get(BASE + path)).json();
  const cfgNow = async () => strip(await api("/api/config"));
  const save = async () => {
    // wait for the server's answer, not a fixed time (a slow PC or Wine can take longer than a moment)
    const answer = p.waitForResponse(r => r.url().endsWith("/api/config") && r.request().method() === "POST", { timeout: 15000 }).catch(() => null);
    await p.evaluate(() => saveSettings());
    await answer;
    await p.waitForTimeout(300);
    return p.textContent("#saveMsg");
  };
  // open a page or Settings section the way a click does (a goto to the same address would not move)
  const nav = async where => { await p.evaluate(w => goTo(w), where); await p.waitForTimeout(500); };
  const errCheck = what => { ok(errs.length === 0, `${what}: no script errors${errs.length ? " (" + errs.join(" | ") + ")" : ""}`); errs.length = 0; };

  await p.request.post(BASE + "/api/stop");
  await p.goto(BASE + "/"); await p.waitForTimeout(2500);
  await p.evaluate(() => { const d = document.getElementById("setupDlg"); if (d) d.classList.add("hidden"); });
  const base = await cfgNow();
  // uploads and the iGate need a call and grid
  if (!base.call || !base.grid) {
    await nav("settings/station");
    await p.fill("#call", "N0CALL"); await p.fill("#grid", "FN31pr"); await save();
  }
  const start = await cfgNow();

  console.log("Pages");
  const tabs = await p.$$eval("#mainNav button", bs => bs.filter(b => !b.classList.contains("modoff") && !b.classList.contains("hidden")).map(b => b.dataset.tab));
  for (const t of tabs) {
    await p.click(`#mainNav button[data-tab="${t}"]`); await p.waitForTimeout(500);
    errCheck(`page ${t}`);
  }

  console.log("Modules: each off and back on");
  await nav("settings/modules");
  const mods = await p.$$eval("#modGrid .modcard", cs => cs.map(c => [c.dataset.m, c.classList.contains("on")]));
  for (const [m, wasOn] of mods) {
    await p.click(`#modGrid .modcard[data-m="${m}"]`);
    const msg = await save();
    const c = await cfgNow();
    const has = c.modules.split(",").includes(m);
    if (has === wasOn) {
      ok(/keep at least|no band is left|pick at least/i.test(msg + await p.textContent("#toast")), `module ${m}: refused with a reason (${msg.trim()})`);
      await nav("settings/modules");
      if ((await p.$eval(`#modGrid .modcard[data-m="${m}"]`, c => c.classList.contains("on"))) !== wasOn) await p.click(`#modGrid .modcard[data-m="${m}"]`);
      await p.evaluate(() => clearDirty());
      continue;
    }
    ok(has !== wasOn, `module ${m} ${wasOn ? "off" : "on"} saved (${msg.trim()})`);
    await nav("settings/modules");
    await p.click(`#modGrid .modcard[data-m="${m}"]`);
    await save();
    ok(diff(start, await cfgNow()).length === 0, `module ${m} back: settings as before ${JSON.stringify(diff(start, await cfgNow()))}`);
  }
  // all modules on, so every section can be walked
  await nav("settings/modules");
  for (const [m] of mods) if (!(await p.$eval(`#modGrid .modcard[data-m="${m}"]`, c => c.classList.contains("on")))) await p.click(`#modGrid .modcard[data-m="${m}"]`);
  await save();
  const all = await cfgNow();
  errCheck("modules");

  console.log("Settings: every tick box, switch and drop-down, flipped and back");
  const secs = await p.$$eval("#setNav [data-sec]", bs => bs.filter(b => !b.classList.contains("modoff")).map(b => b.dataset.sec));
  for (const sec of secs) {
    await nav("settings/" + sec);
    const ctrls = await p.$$eval(`#form fieldset[data-sec="${sec}"] input[type=checkbox][id], #form fieldset[data-sec="${sec}"] select[id], #form fieldset[data-sec="${sec}"] button.sw-btn[id]`,
      els => els.filter(e => e.offsetParent && !e.disabled && !e.dataset.local && e.id !== "remote_control").map(e => [e.id, e.tagName, e.options ? e.options.length : 0]));
    for (const [id, tag, nopt] of ctrls) {
      if (tag === "SELECT" && nopt < 2) continue;
      const before = await cfgNow();
      const orig = await p.$eval("#" + id, e => e.tagName === "SELECT" ? e.value : e.type === "checkbox" ? e.checked : e.classList.contains("on"));
      const flip = async back => {
        if (tag === "SELECT") await p.$eval("#" + id, (e, v) => { e.value = v !== null ? v : [...e.options].find(o => o.value !== e.value).value; e.dispatchEvent(new Event("change", { bubbles: true })); }, back ? String(orig) : null);
        else await p.click("#" + id, { force: true });
      };
      await flip(false);
      const msg = (await save()).trim();
      const changed = diff(before, await cfgNow());
      const refused = /pick|too many|needs|can listen|at most/i.test(msg);
      ok(changed.length > 0 || refused, `${sec} › ${id}: saved a change${refused ? " (refused: " + msg + ")" : changed.length ? " " + JSON.stringify(changed) : " — NOTHING CHANGED in the settings"}`);
      await nav("settings/" + sec);
      const now = await p.$eval("#" + id, e => e.tagName === "SELECT" ? e.value : e.type === "checkbox" ? e.checked : e.classList.contains("on"));
      if (String(now) !== String(orig)) await flip(true);
      await save();
      const d = diff(before, await cfgNow());
      ok(d.length === 0, `${sec} › ${id}: back to as before${d.length ? " — still different: " + JSON.stringify(d) : ""}`);
    }
    errCheck(`section ${sec}`);
  }

  console.log("How OctoSkim uses the radio");
  await nav("settings/radio");
  const origUse = await p.evaluate(() => useMode());
  for (const m of ["own", "listen", "share"]) {
    await p.check({ own: "#uOwn", share: "#uShare", listen: "#uListen" }[m]); await p.evaluate(() => showMode());
    const msg = await save();
    const c = await api("/api/config");
    const want = { own: [true, true], share: [true, false], listen: [false, null] }[m];
    if (/Too many for the/.test(msg || "")) { ok(/left after the \d+ kept for you/.test(msg), `use mode ${m}: refused with a reason ("${msg.trim()}")`); await nav("settings/radio"); continue; }
    ok(c.manage_slices === want[0] && (want[1] === null || c.standalone === want[1]), `use mode ${m} saved (manage ${c.manage_slices}, standalone ${c.standalone}; "${(msg || "").trim()}")`);
    await nav("settings/radio");
  }
  await p.check({ own: "#uOwn", share: "#uShare", listen: "#uListen" }[origUse]); await p.evaluate(() => showMode()); await save();
  ok(diff(all, await cfgNow()).length === 0, `use mode back to ${origUse}: settings as before ${JSON.stringify(diff(all, await cfgNow()))}`);

  console.log("Setup page");
  await nav("settings/modules");
  await p.click("#btnSetupAgain");
  ok(await p.isVisible("#setupDlg"), "Run the setup again opens the setup");
  for (let i = 0; i < 3; i++) await p.click("#wzNext");
  await p.click("#wzBack");
  await p.click("#wzLater");
  ok(!(await p.isVisible("#setupDlg")), "Later closes it");
  ok(diff(all, await cfgNow()).length === 0, "closing the setup with Later changes nothing");
  errCheck("setup");

  if (!NO_RUN) {
    console.log("Start, live change, band change, Stop");
    await p.request.post(BASE + "/api/start");
    let st;
    for (let i = 0; i < 40; i++) { await p.waitForTimeout(1000); st = await api("/api/state"); if (st.run === "running") break; }
    ok(st.run === "running", `Start: running (${st.message})`);
    await nav("settings/bands");
    const agc = await p.$eval("#slice_agc", e => e.value);
    await p.selectOption("#slice_agc", agc === "off" ? "slow" : "off");
    let msg = await save();
    ok(/nothing had to restart/i.test(msg), `AGC change while running applied live (${msg.trim()})`);
    await nav("settings/bands");
    await p.selectOption("#slice_agc", agc); await save();
    const free = await p.$$eval("#bandGrid .band:not(.modoff) .mchip:not(.on):not(.modoff)", cs => cs.length);
    if (free) {
      await p.click("#bandGrid .band:not(.modoff) .mchip:not(.on):not(.modoff) >> nth=0");
      msg = await save();
      ok(/setting up|saved|too many|no room/i.test(msg), `band added while running (${msg.trim()})`);
      await p.waitForTimeout(8000);
      st = await api("/api/state");
      ok(st.run === "running", `still running after the band change (${st.message})`);
    }
    await p.request.post(BASE + "/api/stop");
    for (let i = 0; i < 20; i++) { await p.waitForTimeout(500); st = await api("/api/state"); if (st.run !== "running") break; }
    ok(st.run !== "running", "Stop: stopped");
  }

  // put the settings back as found
  const body = new URLSearchParams();
  for (const [k, v] of Object.entries(base)) if (typeof v !== "object") body.set(k, typeof v === "boolean" ? (v ? 1 : 0) : v);
  await p.request.post(BASE + "/api/config", { data: body.toString(), headers: { "content-type": "application/x-www-form-urlencoded" } });
  errCheck("end");
  console.log(`\n${pass} passed, ${fail} failed`);
  if (fail) console.log("Failed:\n  " + failures.join("\n  "));
  await browser.close();
  process.exit(fail ? 1 : 0);
})();
