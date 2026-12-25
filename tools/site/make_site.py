#!/usr/bin/env python3
"""Builds OctoSkim's website (GitHub Pages) into the folder given (default build/site).

    python3 tools/site/make_site.py [outdir]

Pages: Home, Download, User Guide (web/help.html as is), Release Notes (CHANGELOG.md), Support, About.
Publish by pushing the folder's contents to the gh-pages branch; GitHub Pages serves it at
https://karl-ve6kdx.github.io/OctoSkim/ once the repo is public and Pages is on (Settings > Pages > gh-pages, /root).
"""
import html, os, re, shutil, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "site"))
REPO = "https://github.com/Karl-VE6KDX/OctoSkim"
VER = re.search(r"project\(octoskim VERSION ([0-9.]+)", open(os.path.join(ROOT, "CMakeLists.txt")).read()).group(1)
LOGO = open(os.path.join(ROOT, "web", "logo.svg")).read()

NAV = [("index.html", "Home"), ("download.html", "Download"), ("guide.html", "User Guide"),
       ("releases.html", "Release Notes"), ("support.html", "Support"), ("about.html", "About")]

CSS = """
:root { --bg:#0f1419; --panel:#171d24; --panel2:#1e262f; --line:#2a343f; --text:#e6edf3; --muted:#8b98a5;
        --accent:#3ea6ff; --cyan:#4cc9f0; --ok:#3fb950; }
* { box-sizing: border-box; }
body { margin:0; background: radial-gradient(1200px 500px at 70% -10%, #12324a 0%, transparent 60%), var(--bg);
       color: var(--text); font: 16px/1.6 -apple-system, "Segoe UI", Inter, Roboto, sans-serif; }
a { color: var(--accent); text-decoration: none; } a:hover { text-decoration: underline; }
header { border-bottom: 1px solid var(--line); background: rgba(15,20,25,.85); position: sticky; top: 0; backdrop-filter: blur(6px); z-index: 5; }
.wrap { max-width: 1080px; margin: 0 auto; padding: 0 20px; }
.bar { display: flex; align-items: center; gap: 18px; height: 62px; }
.brand { display: flex; align-items: center; gap: 10px; font-weight: 800; font-size: 21px; color: var(--text); }
.brand svg { width: 34px; height: 34px; } .brand span { color: var(--cyan); }
nav { display: flex; gap: 4px; flex-wrap: wrap; margin-left: auto; }
nav a { color: var(--muted); padding: 6px 11px; border-radius: 8px; font-size: 14.5px; }
nav a.on, nav a:hover { color: var(--text); background: var(--panel2); text-decoration: none; }
main { padding: 30px 20px 60px; }
h1 { font-size: 40px; line-height: 1.15; margin: 10px 0 14px; letter-spacing: -.5px; }
h2 { font-size: 24px; margin: 38px 0 10px; } h3 { font-size: 18px; margin: 24px 0 6px; }
.lead { font-size: 19px; color: #c7d2dc; max-width: 760px; }
.btns { display: flex; gap: 12px; flex-wrap: wrap; margin: 22px 0; }
.btn { display: inline-block; padding: 11px 20px; border-radius: 10px; font-weight: 600; border: 1px solid var(--line); color: var(--text); background: var(--panel2); }
.btn.primary { background: linear-gradient(135deg,#1f7ae0,#12a4b8); border: 0; color: #fff; }
.btn:hover { text-decoration: none; filter: brightness(1.1); }
.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(230px, 1fr)); gap: 14px; margin: 18px 0; }
.card { background: var(--panel); border: 1px solid var(--line); border-radius: 12px; padding: 16px 18px; }
.card h3 { margin: 0 0 6px; font-size: 16.5px; } .card p { margin: 0; color: #c2ccd6; font-size: 14.5px; }
figure { margin: 22px 0; } figure img { width: 100%; border-radius: 12px; border: 1px solid var(--line); display: block; }
figcaption { color: var(--muted); font-size: 13.5px; margin-top: 6px; }
table { border-collapse: collapse; width: 100%; margin: 10px 0; font-size: 15px; }
th, td { text-align: left; padding: 8px 10px; border-bottom: 1px solid var(--line); vertical-align: top; }
th { color: var(--muted); font-weight: 600; }
code { background: var(--panel2); padding: 1px 6px; border-radius: 5px; font-size: 14px; }
.note { background: #1b2530; border-left: 3px solid var(--accent); padding: 10px 14px; border-radius: 6px; color: #c7d2dc; margin: 14px 0; }
.rel h2 { border-top: 1px solid var(--line); padding-top: 22px; } .rel li { margin: 4px 0; }
footer { border-top: 1px solid var(--line); color: var(--muted); font-size: 13.5px; padding: 20px 0 30px; }
@media (max-width: 720px) { h1 { font-size: 30px; } .bar { height: auto; flex-wrap: wrap; padding: 10px 0; } nav { margin-left: 0; } }
"""

def page(fname, title, body):
    nav = "".join(f'<a href="{h}"{" class=on" if h == fname else ""}>{t}</a>' for h, t in NAV)
    logo = re.sub(r"<svg ", '<svg aria-hidden="true" ', LOGO, count=1)
    return f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)} - OctoSkim</title>
<meta name="description" content="OctoSkim: a WSPR, FST4, FT8/FT4, CW and RTTY skimmer for FlexRadio 6000, 8000 and Aurora radios.">
<link rel="icon" href="logo.svg"><link rel="apple-touch-icon" href="apple-touch-icon.png"><link rel="stylesheet" href="site.css">
</head><body>
<header><div class="wrap bar"><a class="brand" href="index.html">{logo}<b>Octo<span>Skim</span></b></a><nav>{nav}</nav></div></header>
<main class="wrap">
{body}
</main>
<footer><div class="wrap">OctoSkim {VER} · Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code · Free software under the
<a href="{REPO}/blob/main/LICENSE">GNU GPL v3</a> · <a href="{REPO}">Source on GitHub</a><br>
OctoSkim is not affiliated with or endorsed by FlexRadio. FlexRadio, SmartSDR and FLEX-6000/8000 are trademarks of their owners.</div></footer>
</body></html>
"""

def md(text):
    """The small part of Markdown CHANGELOG.md uses: ## headings, nested '- ' lists, **bold**, `code`."""
    out, depth = [], 0
    def inline(s):
        s = html.escape(s)
        s = re.sub(r"`([^`]+)`", r"<code>\1</code>", s)
        s = re.sub(r"\*\*([^*]+)\*\*", r"<b>\1</b>", s)
        return s
    def close_to(d):
        nonlocal depth
        while depth > d: out.append("</li></ul>"); depth -= 1
    for line in text.splitlines():
        m = re.match(r"^( *)- (.*)", line)
        if m:
            d = len(m.group(1)) // 2 + 1
            if d > depth:
                while depth < d: out.append("<ul><li>"); depth += 1
            else:
                close_to(d); out.append("</li><li>")
            out.append(inline(m.group(2)))
            continue
        if line.startswith("## "):
            close_to(0); out.append(f"<h2>{inline(line[3:])}</h2>")
        elif line.startswith("# "):
            close_to(0)
        elif line.strip() and depth:
            out.append(" " + inline(line.strip()))
        elif line.strip():
            close_to(0); out.append(f"<p>{inline(line)}</p>")
    close_to(0)
    return "\n".join(out)

def main():
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(os.path.join(OUT, "img"))
    open(os.path.join(OUT, "site.css"), "w").write(CSS)
    open(os.path.join(OUT, ".nojekyll"), "w").write("")
    shutil.copy(os.path.join(ROOT, "web", "logo.svg"), OUT)
    shutil.copy(os.path.join(ROOT, "web", "apple-touch-icon.png"), OUT)
    for n in ["console_ft8", "console_iq", "bands", "spots" if os.path.exists(os.path.join(ROOT, "docs/help-img/spots.png")) else "status", "schedule", "iphone"]:
        shutil.copy(os.path.join(ROOT, "docs", "help-img", n + ".png"), os.path.join(OUT, "img"))
    shutil.copy(os.path.join(ROOT, "web", "help.html"), os.path.join(OUT, "guide.html"))
    latest = f"{REPO}/releases/tag/v{VER}"

    home = f"""
<h1>One program. Every slice. Every mode.</h1>
<p class="lead">OctoSkim is a skimmer for FlexRadio 6000, 8000 and Aurora series radios. It decodes WSPR, FST4W, FST4,
FT8, FT4, CW and RTTY on up to 8 slices and 4 wide IQ streams at once, plus APRS on 2 m and HF with a live map and an optional
iGate. It puts the calls on your panadapters and reports to WSPRnet, PSKReporter and APRS-IS (and to the Reverse Beacon
Network through RBN's Aggregator), without running a copy of WSJT-X for every slice.</p>
<div class="btns"><a class="btn primary" href="download.html">Download OctoSkim {VER}</a><a class="btn" href="guide.html">Read the User Guide</a></div>
<figure><img src="img/console_ft8.png" alt="OctoSkim's Console page on an FT8 slice"><figcaption>The Console: live waterfall from OctoSkim's own audio, with every decode tagged on its signal.</figcaption></figure>
<div class="grid">
<div class="card"><h3>WSJT-X's own decoders</h3><p>WSPR, FST4 and FST4W use WSJT-X 3.0's decoders, so OctoSkim finds the same stations as WSJT-X, line for line.</p></div>
<div class="card"><h3>CW skimmer</h3><p>A neural Morse decoder copies every CW signal in a band from one IQ stream and spots the calls.</p></div>
<div class="card"><h3>RTTY skimmer</h3><p>Every 45 baud RTTY signal in the CW skimmer's IQ streams, with spots to the panadapter, PSKReporter and the telnet port.</p></div>
<div class="card"><h3>Runs without SmartSDR</h3><p>OctoSkim signs in to the radio as its own station, so the radio and one small program are all you need.</p></div>
<div class="card"><h3>Watch from anywhere at home</h3><p>Everything is a web page: your PC, tablet and phone all see the same skimmer. Optional password and View only.</p></div>
<div class="card"><h3>DXCC needs and alerts</h3><p>Reads your N1MM or LoTW log, colours what you need, and alerts on new ones from your own decodes and the DX cluster.</p></div>
<div class="card"><h3>Antennas by time</h3><p>Time slots by the clock or by sunrise and sunset, each with its own bands, antennas and amplifier band, and two band sets that can take turns.</p></div>
<div class="card"><h3>APRS on 2 m and HF</h3><p>1200 baud APRS on 2 m and 300 baud HF APRS (30 m and others) on one map: stations, tracks and packets, the farthest heard, and an optional receive-only iGate.</p></div>
<div class="card"><h3>Antenna Genius</h3><p>With a 4O3A Antenna Genius, OctoSkim picks the receive antenna for the bands it skims on each radio input, and hands the port back when SmartSDR needs it. It never changes TX.</p></div>
</div>
<figure><img src="img/bands.png" alt="WSPR band cards"><figcaption>One card per band, with the last hour of activity.</figcaption></figure>
<h2>Modes</h2>
<table><tr><th>Mode</th><th>From</th><th>Goes to</th></tr>
<tr><td>WSPR</td><td>a slice, or an IQ stream</td><td>WSPRnet, panadapter</td></tr>
<tr><td>FST4W, FST4 (630 m, 2200 m)</td><td>the same slice as WSPR</td><td>WSPRnet / PSKReporter, panadapter</td></tr>
<tr><td>FT8, FT4</td><td>a slice, or an IQ stream</td><td>PSKReporter, panadapter, WSJT-X UDP</td></tr>
<tr><td>CW</td><td>a 48-192 kHz IQ stream</td><td>panadapter, telnet (RBN Aggregator), PSKReporter</td></tr>
<tr><td>RTTY (45 baud)</td><td>the CW skimmer's IQ streams</td><td>panadapter, telnet (RBN Aggregator), PSKReporter</td></tr>
<tr><td>APRS (2 m)</td><td>an FM slice (XVTR port or a transverter)</td><td>APRS map, APRS-IS (iGate)</td></tr>
<tr><td>HF APRS (30, 20, 40 m)</td><td>the band's IQ stream, or a USB slice</td><td>APRS map, APRS-IS (iGate)</td></tr></table>
"""
    download = f"""
<h1>Download</h1>
<p class="lead">The current release is OctoSkim {VER}. Every release, with its notes, is on
<a href="{REPO}/releases">GitHub Releases</a>.</p>
<div class="btns"><a class="btn primary" href="{latest}">OctoSkim {VER} on GitHub</a><a class="btn" href="releases.html">What's new</a></div>
<h2>Windows 10 and 11 (64-bit)</h2>
<p><b>OctoSkim-{VER}-setup.zip</b> holds the installer: unzip it and run <b>OctoSkim-{VER}-setup.exe</b>. It installs OctoSkim into Program Files with a Start menu entry, lets it through Windows Firewall on
your home network, and can start it when you sign in. Updating is the same: run the new installer, your settings are kept.</p>
<p>Prefer no installer? <b>OctoSkim-{VER}-windows.zip</b> runs from any folder. Unzip new versions over the same folder.</p>
<div class="note">OctoSkim isn't code-signed yet, so Windows may say "Windows protected your PC": click <b>More info</b>, then
<b>Run anyway</b>. Some antivirus programs flag new unsigned programs; add the OctoSkim folder to its exclusions.</div>
<h2>Linux (Mint, Ubuntu, Debian, Raspberry Pi OS 64-bit)</h2>
<p><b>Source code (tar.gz)</b> on the release page is the source. Unpack it and run <code>sh install.sh</code>: it installs what it needs, builds
OctoSkim and runs it as a service that starts at boot.</p>
<h2>What you need</h2>
<ul><li>A FlexRadio FLEX-6000, FLEX-8000 or Aurora series radio on your network (SmartSDR v3 or v4 firmware).</li>
<li>A PC on the same network. About 1 CPU core for 8 WSPR bands; more for CW skimming.</li>
<li>Your callsign and grid square, for uploading spots.</li></ul>
<p>Then open the <a href="guide.html#quick">Quick start</a>.</p>
"""
    notes = "## " + open(os.path.join(ROOT, "CHANGELOG.md")).read().split("\n## ", 1)[1]  # versions only, not the intro
    rel = f"""<h1>Release notes</h1><p class="lead">What changed in each version. Downloads are on
<a href="{REPO}/releases">GitHub Releases</a>.</p><div class="rel">{md(notes)}</div>"""
    support = f"""
<h1>Support</h1>
<ol>
<li><b>Read the <a href="guide.html">User Guide</a></b>, especially <a href="guide.html#trouble">Troubleshooting</a>. It is also built into OctoSkim (the Help tab).</li>
<li><b>Ask in <a href="{REPO}/discussions">GitHub Discussions</a></b>: questions, ideas and how others run their stations.</li>
<li><b>Report a bug in <a href="{REPO}/issues">GitHub Issues</a></b>. Please attach a support report: in OctoSkim, Settings &gt; Advanced &gt;
<i>Save support report</i>. It holds your radio model, settings (log files by name only) and the recent log, which usually shows the cause.</li>
</ol>
<div class="note">OctoSkim has been run mostly on FLEX-6700s. Other models were tested against a simulated radio, so reports from
6400, 6600, 8400, 8600 and Aurora owners are especially welcome.</div>
"""
    about = f"""
<h1>About OctoSkim</h1>
<p class="lead">OctoSkim was designed and tested on the air by VE6KDX (DO34). The code was written by Claude (Anthropic) using Claude Code. It started as a way to decode WSPR on all 8
slices of a FLEX-6700 without running 8 copies of WSJT-X, and grew from there.</p>
<h2>Licence</h2>
<p>OctoSkim is free software under the <a href="{REPO}/blob/main/LICENSE">GNU General Public License v3</a>. The source is on
<a href="{REPO}">GitHub</a>.</p>
<h2>Thanks</h2>
<table><tr><th>Part</th><th>From</th><th>Licence</th></tr>
<tr><td>WSPR, FST4 and FST4W decoders</td><td>WSJT-X by K1JT, K9AN, G4WJS and the WSJT Development Group</td><td>GPL-3.0</td></tr>
<tr><td>FT8 and FT4 decoder</td><td>ft8_lib by Kārlis Goba, YL3JG</td><td>MIT</td></tr>
<tr><td>CW decoder model</td><td>DeepCW</td><td>MIT</td></tr>
<tr><td>Neural network runtime</td><td>ONNX Runtime (Microsoft)</td><td>MIT</td></tr>
<tr><td>RTTY threshold method</td><td>after fldigi (W1HKJ and contributors) and Kok Chen W7AY</td><td>GPL-3.0</td></tr>
<tr><td>FFT</td><td>FFTW</td><td>GPL-2.0+</td></tr>
<tr><td>Country file</td><td>AD1C, country-files.com</td><td></td></tr>
<tr><td>Super Check Partial</td><td>supercheckpartial.com</td><td></td></tr>
<tr><td>APRS map</td><td>Leaflet; map data © OpenStreetMap contributors</td><td>BSD-2 / ODbL</td></tr></table>
<h2>Trademarks</h2>
<p>OctoSkim is an independent program. It is not made, endorsed or supported by FlexRadio. FlexRadio, SmartSDR, FLEX-6000,
FLEX-8000 and Aurora are trademarks of their owners and are used here only to say which radios OctoSkim works with.</p>
"""
    for f, t, b in [("index.html", "WSPR, FST4, FT8/FT4 and CW skimmer for FlexRadio", home), ("download.html", "Download", download),
                    ("releases.html", "Release notes", rel), ("support.html", "Support", support), ("about.html", "About", about)]:
        open(os.path.join(OUT, f), "w").write(page(f, t, b))
    print(f"site for {VER} in {OUT}")

main()
