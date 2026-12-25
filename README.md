<p align="center"><img src="web/logo.svg" width="96" alt="OctoSkim logo"></p>

<h1 align="center">OctoSkim</h1>

<p align="center">A multi-mode skimmer for FlexRadio 6000/8000-series radios: WSPR, FST4W, FST4, FT8, FT4, CW, RTTY and APRS (2 m and HF),<br>
decoded from slices and IQ streams in one program, with spots to the panadapter, WSPRnet, PSKReporter, APRS-IS and cluster software.</p>

<p align="center"><i>OctoSkim was called FlexSkim up to version 0.31.0. Updating keeps your settings.</i></p>

<p align="center">Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code.</p>

<p align="center"><b><a href="https://github.com/Karl-VE6KDX/OctoSkim/releases">⬇ Download OctoSkim</a></b> (Windows installer or zip, and Linux source, under Releases) · <a href="https://karl-ve6kdx.github.io/OctoSkim/">Website</a></p>

<p align="center"><b>Public beta.</b> Running daily on a FLEX-6700. Reports from other Flex models are very welcome: <a href="https://github.com/Karl-VE6KDX/OctoSkim/issues">open an issue</a> and attach a support report (Settings &gt; Troubleshooting &gt; Save support report).</p>

<p align="center"><img src="docs/help-img/console_ft8.png" width="800" alt="OctoSkim Console page"></p>

## What it does

OctoSkim talks to the radio over its network API, opens its own slices, panadapters and DAX streams, and decodes
them all in one process. No SmartSDR, DAX driver or WSJT-X instances are needed (it can also work alongside SmartSDR).

| Mode | Where it comes from | Where the decodes go |
|---|---|---|
| **WSPR** | a slice per band, or a DAX IQ stream for busy bands | WSPR page, panadapter spots, WSPRnet |
| **FST4W** (120/300/900/1800 s) | the 630 m / 2200 m WSPR slice | WSPR page, panadapter, WSPRnet |
| **FST4** (60/120/300 s) | the 630 m / 2200 m WSPR slice | FT8/FT4 page, panadapter, PSKReporter |
| **FT8, FT4** | a slice per band, or an IQ stream | FT8/FT4 page, panadapter, PSKReporter |
| **CW** | DAX IQ streams up to 192 kHz wide | CW page, panadapter, PSKReporter, CW-Skimmer-style telnet port |
| **RTTY** (45 baud, 170 Hz) | the same IQ streams as CW, widened to reach the RTTY sub-band | RTTY page, panadapter, PSKReporter, telnet port |
| **APRS 2 m** (AFSK 1200) | one FM slice on 144.390 MHz (or your region's), on the 6700's XVTR port | APRS page map and lists, receive-only iGate to APRS-IS (aprs.fi) |
| **HF APRS** (AFSK 300) | the band's IQ stream, or one USB slice (30 m 10.1476, 20 m 14.0996, 40 m 7.0326) | same APRS map, marked by band; iGate |

The decoders are the real ones: WSPR is WSJT-X 3.0.1's `wsprd` (Normal or Deep), FST4/FST4W is WSJT-X 3.0.1's own
Fortran decoder, FT8/FT4 is WSJT-X 3.0.1's own FT8 and FT4 decoders (since 0.34.0; [ft8_lib](https://github.com/kgoba/ft8_lib) in builds without Fortran), CW uses the DeepCW neural model, and APRS
uses OctoSkim's own AFSK demodulators (several running side by side, like Dire Wolf) with a full APRS parser (Mic-E,
compressed, objects, weather, messages).
Automatic tests decode real recordings on every build and check them against WSJT-X line for line.

Also: a live **Console** with waterfalls drawn from OctoSkim's own audio, a **Spots** page with DX cluster/RBN feeds
and DXCC "needed" colours from your N1MM or LoTW log, a **Schedule** that switches band plans by time or by
sunrise/sunset, an **APRS** page (2 m and HF APRS on one map, stations and packets, optional receive-only iGate), optional **Antenna Genius** control (picks antennas for the bands it skims, never touches TX), WSJT-X-style UDP output, a status page with the radio's health, and a web page that works on a PC,
iPad or iPhone, with times in UTC or local. The built-in **Help** page (also `HELP.html` in the Windows zip) explains every setting.

## Radios

Tested on FLEX-6700s (SmartSDR v4.x). OctoSkim reads the model when it connects and fits its slices, panadapters and
IQ streams to it: 8 slices on a 6700, 4 on a 6600/6500/8600/AU-520, 2 on a 6400/6300/8400/AU-510. Other models
were only tested against a simulated radio, so reports are welcome (Settings > Troubleshooting > Save support report).

## Install

**Windows:** from the [latest release](https://github.com/Karl-VE6KDX/OctoSkim/releases), unzip `OctoSkim-<version>-setup.zip` and run the `OctoSkim-<version>-setup.exe` inside. It installs into `Program Files\OctoSkim`, adds Start menu and
desktop shortcuts, allows OctoSkim through Windows Firewall on private networks, and can start it at sign-in. Updates
install the same way and keep your settings (`%APPDATA%\OctoSkim`). Or unzip `OctoSkim-<version>-windows.zip` into one
fixed folder and double-click `OctoSkim.exe`. The web page opens at `http://localhost:8080`.

**Linux** (Mint, Ubuntu, Debian, Raspberry Pi OS): download **Source code (tar.gz)** from the release, unpack it and run the installer.

```sh
tar xzf OctoSkim-<version>.tar.gz && cd OctoSkim-<version> && sh install.sh
```

It installs the build tools (gcc, gfortran, cmake, FFTW, libcurl), builds a `.deb` and installs it as a service that
starts on boot. Then open `http://<that computer>:8080`.

- Log: `journalctl -u octoskim -f` · Restart: `sudo systemctl restart octoskim` · Remove: `sudo apt remove octoskim`
- Settings: `/var/lib/octoskim/.config/octoskim/octoskim.conf` (service) or `~/.config/octoskim/octoskim.conf`
- The CW skimmer needs ONNX Runtime (x64 only, in `third_party/onnxruntime`); the other modes don't.

## Build

```sh
sudo apt install build-essential gfortran cmake libfftw3-dev libcurl4-openssl-dev
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cd build && ctest            # unit tests + decoder regression tests
```

Windows zip and installer, cross-built on Linux: `sudo apt install mingw-w64 gfortran-mingw-w64-x86-64 cmake zip nsis`,
then `sh build-windows.sh` (output in `build-win/`). Code signing: see [docs/SIGNING.md](docs/SIGNING.md).
Website: `python3 tools/site/make_site.py` (output in `build/site/`, published on the `gh-pages` branch).

Command line (everything is also in the web page):

| Option | Meaning |
|---|---|
| `-h <ip>` | Radio IP (found automatically on a fresh install) |
| `-f 14.0956,7.0386` | Open OctoSkim's own slices on these dial frequencies (MHz) |
| `-s <name>` / `-l ABCD` | Skim the open slices of this SmartSDR station instead |
| `-p <port>` | Web page port (default 8080, 0 = off) |
| `--upload --call <CALL> --grid <GRID>` | Report to WSPRnet |
| `--config <file>` | Settings file |
| `-j <n>` | WSPR decoder threads (default: CPU threads less one, at most 8) |
| `--no-autostart`, `--no-browser`, `-v` | Wait for Start; don't open the page; log every API line |

Decodes are also printed on stdout, one line each, WSJT-X style.

## Source

```
src/main.c          program start, radio status thread, UDP/VITA-49 receive, slot assembly, decoder threads
src/session.c       one radio session: sign in, open slices/panadapters/DAX and IQ streams, keep them in place, close
src/webapi.c        the /api/* web handlers, settings changes, support report
src/lf.c            FST4/FST4W on 630 m and 2200 m
src/ftxlog.c        FT8/FT4/FST4 message log, activity history, spots
src/schedrun.c      band-plan scheduler thread
src/app.h           shared program state
src/decoder_*.c     WSPR (wsprd) and FST4 (WSJT-X Fortran) wrappers
src/ftx.c, cw*.c    FT8/FT4 (WSJT-X decoder, ft8_lib fallback) and the CW skimmer (DeepCW + ONNX Runtime)
src/rtty.c          RTTY skimmer: finds 170 Hz tone pairs, FSK demodulator with fldigi-style threshold, Baudot
src/iq.c, wf.c      DAX IQ streams, Console waterfalls
src/aprs.c          APRS: AFSK 1200 (2 m) and 300 (HF) demodulators, AX.25/APRS parser, receive-only iGate
src/outfeed.c       PSKReporter, telnet spot port, WSJT-X UDP; wsprnet.c: WSPRnet
src/cluster.c, dxcc.c, dxlog.c, spotlist.c, scp.c   DX cluster, cty.dat, ADIF/N1MM log, spot list, Super Check Partial
web/src/            the web page: index.html, style.css, js/*.js (joined and built into the program at compile time)
tools/help/         the Help page source and its builder (make_help.py)
tools/site/         the website builder (make_site.py)
packaging/windows/  installer (NSIS), icon, Windows README
tests/              unit tests and decoder regression tests (tests/data: real 40 m and 630 m recordings)
third_party/        wsprd, fst4 (WSJT-X), ft8_lib, deepcw, onnxruntime, Windows FFTW
```

## Licence

GPL-3.0-or-later. OctoSkim includes code from WSJT-X (GPL-3.0), ft8_lib (MIT), DeepCW (MIT), ONNX Runtime (MIT),
FFTW (GPL) and Leaflet (BSD-2, the APRS map; map pictures from OpenStreetMap); their licences are in `third_party/`
and `web/src/vendor/`.

OctoSkim is an independent program and is not made, endorsed or supported by FlexRadio. FlexRadio, FLEX-6700,
SmartSDR and SmartLink are trademarks of FlexRadio, Inc. and are used here only to say which radios OctoSkim works with.
