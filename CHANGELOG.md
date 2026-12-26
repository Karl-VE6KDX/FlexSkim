# OctoSkim changes

The version is set once, in `CMakeLists.txt` (`project(octoskim VERSION x.y.z ...)`). It appears in the log, on the
web page header, in WSPRnet's User-Agent (`OctoSkim-x.y.z`; the spot list's Version column gets `OctoSkim` + the middle number, e.g. `OctoSkim32`) and in the .deb package name. `octoskim --version` prints it.
Bump the last number for fixes and the middle one for new features.

## 0.38.1 (2026-12-25): RBN Aggregator sign-in fix

- **RBN Aggregator works with OctoSkim's telnet port**: Aggregator asks `SKIMMER/SETT` as soon as it connects, before it signs in, and forwards nothing from a skimmer that doesn't answer it. OctoSkim took that question for a callsign, so Aggregator sat at "Waiting for connection to the primary Skimmer". OctoSkim now answers SETT at any time, also lists the RTTY segments it skims in the answer, and skips telnet option bytes cleanly. Aggregator also reads the sign-in greeting line by line and accepts only a Skimmer Server-style one, so the telnet port now greets, prompts and writes spot lines in Skimmer Server's layout (OctoSkim and its version are named in the operator field). A client that asks SETT gets CW and RTTY spots only; FT8/FT4 go to Aggregator over the WSJT-X UDP output.
- RTTY: a call is not spotted again within 2 kHz for 10 minutes (a station that moved 1 kHz showed twice).

## 0.38.0 (2026-12-25): RTTY skimmer, Amplifier and Antennas modules

- **RTTY skimmer** (new module, off until you switch it on under Settings > Modules). OctoSkim copies every RTTY signal at 45 baud and 170 Hz shift in the RTTY part of each band its CW skimmer streams cover, and spots the calls: on the radio's panadapters (mode RTTY), on the new **RTTY page** (spots, plus every signal being copied with its text and how clean the copy is), on the Console (RTTY parts shaded pink with the calls on them), to PSKReporter and on the telnet port (`RTTY 12 dB 45 BPS CQ`, the way RTTY skimmers report to RBN Aggregator). It takes no extra receivers: it listens to the CW skimmer's IQ streams, and the CW module can be off. With RTTY on, those streams are made wide enough to reach the RTTY sub-band (192 kHz on 80, 40, 20, 15 and 10 m), a little more load on the radio. Frequencies are the mark tone, as on the clusters and RBN. Reversed (upside-down) stations are copied too and marked "rev". Calls follow the CW skimmer's rules (two copies after CQ or DE, three elsewhere, one fewer for calls in the Super Check Partial list) and are only read from signals with a clean copy, so noise doesn't make up calls. Light on the CPU. The automatic threshold follows fldigi's (after W7AY); the rest is OctoSkim's own.
- **Amplifier module**: the "Amplifier band data follows" setting moves to its own Settings > Amplifier section, and each **time slot on the Schedule page can pick its own amp band** (Amp drop-down: for example 40 m at night, 20 m by day). OctoSkim makes the slot's slice on that band the TX slice at the slot's start, so an amplifier that follows the radio's band data (SPE, ACOM...) goes to that band. A band that comes from an IQ stream can't carry band data; the page says so in red. The Status page has an Amplifier card showing which slice carries the band data. An existing amp setting switches the module on by itself.
- **Antennas module**: Settings > Antennas gives each antenna input a name, the bands it hears, and a "Through the amp" tick. Names show under the antennas on the Schedule page and in Settings > Bands and slices. A band an antenna isn't marked for is striped and asks before you use it, and a **red warning** shows under the slot and in the bar at the top when a band is put on an antenna behind the amplifier while the amp is on another band (VE6KDX's 40 m going deaf on ANT1 with the SPE on 20 m was the reason).
- The CW skimmer settings are now "CW and RTTY" (shown with either module on).

## 0.37.0 (2026-12-23): antennas by time

The Schedule page is now **antennas by time** (VE6KDX's design).
- **Time slots** replace "plans" and "when to switch". Each slot starts at a UTC time or at sunrise or sunset, and has an **antenna matrix**: one row per antenna (ANT1, ANT2, RX_A, RX_B on a 6700), one column per band, tick where each band listens. Modes per band sit under the matrix (WSPR, FT8, FT4, CW; WSPR, FST4W, FST4, CW on 630 and 2200 m).
- **Two band sets that take turns**: give a slot a swap time (4, 6, 8 or 10 min) and Set 1 and Set 2 alternate for as long as the slot lasts, so more bands get skimmed than the radio has receivers. Set 1 is teal, Set 2 amber, everywhere on the page. Each band shows automatically whether it STAYS, is in SET 1 ONLY or SET 2 ONLY, runs SIDE BY SIDE or MOVES ANT.
- **Turns retune in place**: a fraction of a second after the even minute, before any WSPR transmission starts, OctoSkim retunes only the receivers that change (frequency, antenna, panadapter centre and IQ stream width) without closing anything. Bands in both sets are not touched, and the changed bands still get their whole slot. A WSPR decode of the slot that just ended carries on with its own copy of the audio. If the two sets need different numbers of slices or IQ streams, a turn sets the radio up again instead (the page warns about this).
- **Side by side**: tick a band on two antennas and it gets a receiver on each SCU. WSPRnet gets one spot per station: the better copy (spots are held 30 s to compare). The new **Antenna comparison** card shows, per band, stations heard on each antenna, on both and on only one, and the average dB difference, also within the same slot.
- **The radio's limits are checked as you tick**: receivers (slices plus IQ streams, less any slices you keep) and antennas per SCU, including your SmartSDR slices and the 2 m APRS slice. A tick that won't fit is refused.
- CW bands can name their antenna (`cw_bands=20/ANT2,630/RX_B`); a band can be in the list twice, once per antenna.
- Up to 16 band sets (was 8). Old plans carry over: those in the schedule become one-set time slots, the rest are listed under "Band sets not on a time slot".
- The header pill shows the slot and set ("Night: Set 2 → Set 1 04:30").
- **One band editor** (VE6KDX): Settings > Bands and slices now uses the same antenna matrix instead of the old band tiles with an antenna drop-down each, so side by side and a band on any antenna work there too, and the CW mode in the matrix is the CW skimmer band. While the schedule is on, the page shows the band set running now (it follows each turn) with an **Edit on the Schedule page** button, and leaves the bands and CW bands to the schedule; saving other settings no longer sends the bands, so it can't undo a turn that happened since the page loaded.
- **Easier to see** (VE6KDX): tick boxes and round choices are drawn in OctoSkim's own style with a clear blue tick, instead of the browser's small white ones, and "How OctoSkim uses the radio" is three cards like the setup page. Buttons and drop-downs keep their size, so pages don't need more scrolling.
- FST4 shows where it runs (VE6KDX): the tab is "FT8/FT4/FST4" when the FST4 module is on, and the Console names a 630/2200 m slice "WSPR+FST4" (or +FST4W). Bands that come from an IQ stream are marked **IQ** next to the band name on the Schedule page and in Settings > Bands and slices.
- **IQ streams always listen on the right antenna**: the radio could open an IQ stream's panadapter on the antenna it last used for that band and ignore the one asked for, so a band could sit on the wrong input all night. OctoSkim now checks what the radio reports and moves it, and the Status page shows each stream's antenna (red while it is being fixed). This also makes the per-antenna preamp setting work: it was being ignored because OctoSkim misread the radio's antenna field.
- **Console labels**: band segment names (FT8, FT4, WSPR) no longer print on top of each other.
- **No more false FST4 decodes with your own call**: the FST4 decoder no longer uses your call as a decoding hint (OctoSkim never transmits), so made-up lines like "VE6KDX 5R9KDS/R JB99 ?" stop appearing. Hints for CQ calls stay on.
- **Switch a time slot off**: each slot has a Slot on / Slot off switch. An off slot keeps its band sets but never runs, shows greyed out, and the slot before it simply carries on. Handy for keeping Day and Night only without deleting the other slots.
- **Edits go live by themselves**: change the band set that is on the air (add CW to a band, say) and the schedule puts the change on the radio at the next even minute, retuning in place where it can. Before, it waited for the next turn or time slot.
- **"Gone quiet" warning**: when a WSPR or FT8/FT4 receiver that was decoding well (10 or more in an hour) goes a whole hour with no decodes while its audio keeps coming, the run bar turns amber and names the band, its WSPR card says "Gone quiet", and the log has a `[watch]` line. A wrong antenna, preamp or amplifier band is the usual reason; a band that has simply closed is the other. It clears with the next decode.
- **CW skimmer ignores steady carriers**: carriers that fade slowly or sit just above the noise (a comb of carriers leaking through a filter, say) no longer show as signals "being copied". Keyed CW goes up and down within every half second; a carrier doesn't.
- **Compact Schedule page** (VE6KDX): the switch, status and today's timeline share one strip, the time slots are a row of small buttons, and the slot's settings (name, start, swap, Set 1 / Set 2, Slot on, Run now, Delete) sit on one line. Modes are small buttons two by two, and the three summary cards are one line under the matrix, with the legend behind a ?. The whole slot editor fits on the screen without scrolling. The Antenna comparison can be folded away, and it updates by itself.
- **More swap times**: every 4, 6, 8, 10, 12, 16, 20, 30 or 60 minutes (a drop-down).
- **Antenna changes that move an SCU go live**: moving a band from RX_B to RX_A while ANT1 stays on the air means ANT1 has to move from SCU A to SCU B. The radio doesn't do that by itself, so OctoSkim now sets the radio up again for that turn or edit (a few seconds) instead of retuning in place. Before, nothing happened until a Stop and Start.
- Console: back to full height after a visit to the WSPR or FT8 page, and IQ streams in its list show their antenna (two 20 m streams side by side can be told apart).
- Fix: IQ stream band names were cut to 3 characters inside the engine ("220" for 2200 m).

## 0.36.0 (2026-12-23): CW skimming on 630 m and 2200 m

- New: tick 630m or 2200m under Settings > CW skimmer to copy CW on the LF bands too (VE6KDX's request). Each band gets a narrow 24 kHz IQ stream that covers the whole band (472-479 kHz, 135.7-137.8 kHz) on the panadapter of the band's WSPR slice, so it costs no extra receiver and listens on the same antenna (often an RX-only loop). WSPR, FST4W and FST4 on those slices carry on unchanged. Spots go to the CW page, the panadapter, PSKReporter and the telnet port like the other CW bands. It counts as one of the 4 IQ streams.
- Includes 0.35.1 (no more duplicate WSPR spots).

## 0.35.1 (2026-12-22): no more duplicate WSPR spots

- Strong WSPR stations were also reported 12 Hz either side of their real frequency, 15-20 dB weaker (wspr.rocks counts them as "dupes"; about 9% of spots). OctoSkim placed each audio packet in the slot with a clock offset that moved slightly on every packet, so samples slipped about 12 times a second and made ghost copies that the decoder found. The audio now stays in one unbroken line and the offset only steps when it has drifted 20 ms. Affected slices and IQ bands alike, back to the FlexSkim days.

## 0.35.0 (2026-12-22): easier to learn, modules, and SmartSDR stays smooth

### Easier to learn
- **First-start setup**: a new install opens four short steps: the radio (found radios offered with one click), your call and grid, how OctoSkim uses the radio, and modules. **Later** skips it; **Settings > Modules > Run the setup again** brings it back. A **Getting started** card then ticks off what's left (bands, uploads, first Start) and goes away when done.
- **Modules** (Settings > Modules): WSPR, FT8 and FT4, FST4 and FST4W, CW skimmer, APRS, Spots and alerts, Schedule, Antenna Genius. A module that is off is hidden everywhere (its page, Settings section, band chips and pill) and never starts: no slices or IQ streams for its modes, no decoder, uploads or connections. Its settings are kept for when you switch it back on. New installs start with WSPR and FT8/FT4; an update switches on every module your settings already use, so nothing disappears.
- **Settings in setup order**: Radio, Your station (call, grid, position, moved from Reporting and APRS), Modules, Bands and slices, Reporting, the module sections, Appearance, then Advanced split into **Start-up and devices**, **Performance** and **Troubleshooting**.
- **Older PC settings** switch (Settings > Performance): on = Normal decoding, 2 WSPR decoder threads, slow panadapters and a slow Console waterfall; off = back to the normal settings.
- **Radio receivers bar** on Bands and slices: one box per panadapter, showing yours, OctoSkim's slices and IQ streams and what's free, green, amber when full, red when bands won't fit. The count line under it is grey unless something won't fit.
- **Plain words**: slice, panadapter, DAX, IQ stream, multiFLEX, SCU and other terms have a dotted underline that explains them on hover or tap, and a new Help section 16 lists them all. Long hints show their first sentence with **More**. Each Settings section has a **?** to its part of the guide, and each page has a one-line description at the top.
- Links are readable on the dark background (the "Change under Radio" link was dark blue on grey).
- Help guide updated for all of the above, with new screenshots.

### Changes without restarting
- **Save and apply no longer closes and reopens every slice for small changes**, the way SmartSDR changes one slice without touching the others. A band's antenna (when it has a slice of its own), AGC, the noise tools, WNB, preamp, mute, the narrow filter and the panadapter zoom are now changed on the running slices, and every band keeps decoding. Adding or removing a band, IQ stream changes, how OctoSkim uses the radio and a few others still set the slices up again; the Save line says which happened.

### Fixes
- Windows: Stop sometimes never finished, so OctoSkim stayed "running". Closing the radio connection now wakes the waiting reader at once.
- The "too many" message in Share mode now says when receivers you kept for yourself are what's short.
- **When stopping, load profile** showed only the saved choice with multiFLEX on: the radio sends its profile list to a station of its own only after it signs in, so OctoSkim now asks again then. The setting is hidden while OctoSkim is its own station, since it can't change SmartSDR's layout from there.

### Who runs the radio, and slices kept for you (tested as 0.34.1, not released on its own)

- **Share the radio with me** now signs OctoSkim in as a second station (multiFLEX) when the radio allows it: SmartSDR no longer draws OctoSkim's panadapters and IQ streams, and OctoSkim never touches any SmartSDR slice. On VE6KDX's i7-4790 this cleared SmartSDR's choppy audio with 4 IQ streams. A **multiFLEX** on/off switch under Share the radio (on by default) switches multiFLEX on in the radio when needed; off, or if the radio refuses, OctoSkim joins your SmartSDR station as before. A green **multiFLEX** pill in the header shows when OctoSkim is its own station (amber "multiFLEX off" when it fell back).
- Fixed: SmartSDR's audio broke up and its waterfalls skipped while OctoSkim followed it, even with one IQ stream. OctoSkim no longer asks for reduced-bandwidth DAX audio when it shares the radio with SmartSDR.
- **Settings > Radio > How OctoSkim uses the radio** replaces "Run without SmartSDR" and the two choices at the top of Bands and slices with three plain ones: **OctoSkim runs the radio** (SmartSDR can be off), **Share the radio with me** (OctoSkim opens its slices next to yours) and **I tune the slices, OctoSkim listens** (you open the slices; was "Skim the slices I open in SmartSDR"). Your settings carry over.
- **Keep these slices for me** (with Share the radio with me): tick any of A to H for talking, monitoring or another program. OctoSkim never closes or retunes them, never takes their DAX channel, and plans its slices and IQ streams around their receivers and panadapters (a 6700 with A and B kept leaves 6 for OctoSkim). Replaces "When stopping, keep", which could keep only slice A. Bands and slices counts against what is left.
- **I tune the slices, OctoSkim listens** now decodes only slices in DIGU or USB on a WSPR, FT8, FT4 or FST4 frequency (all of 2200 m and 630 m). An SSB, CW or monitoring slice is left alone, where before it was skimmed as WSPR and had its DAX channel changed. Open, close or retune a slice and OctoSkim follows within 15 seconds (before, only when no slice was skimmed). Letters under "Only these slices" still pick slices by hand.
- **Following SmartSDR, OctoSkim waits for SmartSDR to finish starting** (its panadapters and slices steady for 6 s, at most 90 s) before it saves "OctoSkim saved layout" or opens anything. Before, OctoSkim could find the station seconds after SmartSDR connected, take the panadapters SmartSDR was about to open and save an almost empty layout, leaving SmartSDR with noise and no slices.
- **SmartSDR's audio no longer breaks up while OctoSkim decodes on the same PC**: the decoder threads (WSPR, FT8/FT4, FST4, CW) run at a lower priority than other programs, and Auto WSPR decoder threads now uses half the PC's CPU threads (was all but one). Decoding gets the same idle CPU; SmartSDR's audio goes first.
- "My layout from before OctoSkim started" is saved only on the first Start after OctoSkim opens, after closing panadapters an earlier OctoSkim left behind. Before, every Start (Save, a plan switch, a reconnect) saved it again and could save OctoSkim's own leftovers into it.
- Status has a **Your slices** card and the Console a **Yours** list: the slices OctoSkim sees but leaves alone.

## 0.34.0 (2026-12-21): WSJT-X's FT8 and FT4 decoders
- **FT8 and FT4 are now decoded by WSJT-X 3.0.1's own decoders**, compiled into OctoSkim like the WSPR (0.24.0) and FST4 (0.26.0) ones. On 15 minutes of VE6KDX's 20 m FT8 audio, saved by WSJT-X, the old decoder (ft8_lib) found 7 messages and WSJT-X 20; OctoSkim now finds the same 20, message for message. On a busy 60 s 20 m IQ recording: FT8 153 decodes (was 71), FT4 48 (was 41).
- As in WSJT-X: three passes with signal subtraction, OSD, a-priori (AP) decoding with your callsign, and "a7" decodes (a station's next message tried from what it sent the period before, kept per band). AP decodes WSJT-X marks with "?" are not reported.
- **Settings > Advanced > FT8/FT4 decoding**: Deep (default), Normal or Fast, as WSJT-X's Decode menu. All bands share one decoder; a band whose cycle starts decoding late (many busy bands) is decoded at Normal or Fast for that cycle so OctoSkim keeps up. IQ bands queue their cycles for the decoder instead of dropping one while another band decodes.
- **Following SmartSDR:** with no slices to skim, OctoSkim keeps looking for them (every 15 s, then less often) instead of stopping. Slices you open after pressing Start are picked up without Stop and Start.
- Slice cards and the Console say **"DAX audio 3"** (the slice's DAX audio channel), so it isn't mistaken for a DAX IQ channel.
- Builds without a Fortran compiler still decode FT8/FT4 with ft8_lib.
- Tests: three of VE6KDX's 20 m FT8 periods (checked against WSJT-X's decodes) and an FT4 simulation.

## 0.33.1 (2026-12-21): Antenna Genius page
- **Settings > Antenna Genius**: its own page with the link, both ports (binding, who is in charge, bands OctoSkim skims there, band and RX/TX antennas now) and a grid of every antenna's RX/TX bands from the Antenna Genius, with the bands OctoSkim skims and the antennas in use highlighted. The Antenna Genius settings moved here from Radio.
- Antenna Genius: two ports can no longer both feed the same radio input (port B is left alone with a note, and Settings won't pick the same input twice). Both ports get their antennas on the first try (port B sometimes asked for port A's antenna and retried 4 s later).
- tools/agsim: an Antenna Genius simulator, for trying the feature without one.

## 0.33.0 (2026-12-21): Antenna Genius
- **Antenna Genius control** (Settings > Radio, off by default). OctoSkim sets the band of each 4O3A Antenna Genius port it uses to the bands it skims. One band on a radio input: the Antenna Genius picks its own antenna for it. Several bands on one input: OctoSkim picks the antenna whose RX bands cover the most of them, skipping antennas the other port is using. It never changes the TX antenna and leaves a port alone while it transmits.
- Which port belongs to which radio input comes from the Antenna Genius's own Flex binding (SO2R: port A = ANT1, port B = ANT2). A 6400/8400 uses only its own port; two radios on one Antenna Genius each run their own OctoSkim and each takes only its own port. For an Antenna Genius without Flex binding, pick ANT1/ANT2 per port in Settings.
- A port goes back to the band source it had (usually following the radio) when a SmartSDR slice uses the same input, when OctoSkim stops or closes, or when the setting is turned off. After a crash it is handed back on the next start.
- The Antenna Genius is found on the network by itself, or you can type its address. Status page: an Antenna Genius card with each port's band, antennas and why.
- Settings > Bands: the panadapter count now names every IQ stream, including CW-only ones ("20 m CW"), and says to untick a mode or a CW skimmer band when it's over the radio's limit.

## 0.32.0 (2026-12-19): FlexSkim is now OctoSkim
- **New name: OctoSkim**, with a new logo: an octopus with eight arms, one for each slice or mode it listens to. FlexRadio asks developers not to use "Flex" in product names, so the program was renamed before more people start using it. Nothing else changes in how it works.
- **Your settings come with you.** On its first start OctoSkim copies the files in the old FlexSkim settings folder (`%APPDATA%\FlexSkim` on Windows, `~/.config/flexskim` on Linux) into its own folder (`%APPDATA%\OctoSkim`, `~/.config/octoskim`). The old folder is left as it was. Saved slot audio (sub-folders) is not copied.
- **Windows installer:** removes FlexSkim if it is installed (closing it first), then installs OctoSkim into `Program Files\OctoSkim` with its own Start menu entry, desktop icon and firewall rule. If you had "Start when I sign in" ticked, tick it again in the installer.
- **Linux package:** the `octoskim` package replaces `flexskim`, stops and disables the old service and copies its settings from `/var/lib/flexskim`.
- WSPRnet's Version column now shows `OctoSkim32`; PSKReporter, the iGate comment (if you kept the default), the telnet port greeting and WSJT-X UDP ids say OctoSkim.
- Other devices that use the Settings password stay signed in; the page address and port are unchanged.
- The GitHub repository and website move to `github.com/Karl-VE6KDX/OctoSkim` and `karl-ve6kdx.github.io/OctoSkim`. Old FlexSkim links are forwarded by GitHub.

## 0.31.0 (2026-12-19), first public beta
- **First public release.** The code, Help and website were checked for launch: no personal details (addresses, positions, other stations' notes) in the code, docs or screenshots; examples use made-up addresses.
- APRS packet list: an **iGate** column. ✓ when FlexSkim passed the packet to APRS-IS, or why it didn't (TCPIP, NOGATE, RFONLY, internet). APRS-IS keeps the first copy it receives, so on HF another iGate's copy (or the station's own internet copy) often wins.
- Console: the HF APRS slice shows its own packets, packets in the last hour, stations heard and its audio level, as the 2 m slice does. It showed the FT8 view ("Nothing decoded", Audio 0%).
- APRS map: stays under the fixed header and tabs while the page scrolls (it slid over them in 0.30.0).
- APRS: HF bands are named "30m" (they showed as "30"). A packet heard on the air with a `TCPIP*` path (an iGate that keys up its internet path on RF) counts as heard direct, not through a digipeater. A station last heard direct no longer says "via a digipeater" in its pop-up after 30 minutes.
- Help: new and updated Settings screenshots (including APRS), the iGate column, HF APRS in the Console.
- GitHub: bug report and feature request forms.

## 0.30.0 (2026-12-18)
- **HF APRS** (VE6KDX asked): 300 baud AFSK packets on a USB dial, tones 1600/1800 Hz. Settings > APRS > HF APRS: Off, 30 m 10.1476 MHz (the busiest), 20 m 14.0996 or 40 m 7.0326. If that band already has an IQ stream (a CW band, or a band with two or more modes ticked), HF APRS is decoded from it at no extra cost; otherwise FlexSkim opens one USB slice for it (filter 1200-2200 Hz, muted), after the other HF slices and before the 2 m one. Seven demodulators side by side cover transmitters up to about 90 Hz off frequency. HF stations go on the same map with their band beside the call, and HF packets go to the iGate like 2 m ones. Works with or without the 2 m slice. Robust Packet (RPR) is a closed format and is not decoded.
- APRS page: an **On** column (2m, 30m ...) in the station and packet lists, **farthest heard** per band in the last 24 hours above the map, and the HF packet and "tried" counts in the status line.
- APRS page: **"The 2 m slice may be deaf"** note when the 2 m slice goes 60 minutes without a single frame (not even a broken one), with what to do: Stop, then Start, and open SmartSDR's panadapters before FlexSkim (on the 6700 an ANT1/ANT2 panadapter opened after the 2 m one leaves it with only hiss).
- Status page > Spot feeds: the APRS iGate line, with the number of packets gated.
- **Times in lists: UTC or local** (Settings > Appearance, kept per browser, no Save needed). Applies to the WSPR, FT8/FT4, CW, Spots, APRS and Console lists; the header clock stays UTC. The APRS packet list now follows it too (it was always local).
- The **header and tabs stay at the top** while the page scrolls (VE6KDX), on screens 760 px and wider; phones scroll as before.
- APRS signal readout uses the slice's 24 kHz meter (the LEVEL meter stays near -100 dBm on a DFM slice even while packets decode). Help no longer says -100 dBm means deaf: go by the packet and tried counts.
- tools/aprs_replay `--hf` runs recorded HF audio through the HF APRS decoder.
- Tests: 15 synthetic HF packets with tone offsets up to ±75 Hz, baud error and noise (ctest `aprs`).

## 0.29.3 (2026-12-18)
- **Fix: the APRS slice heard nothing** when IQ streams were running (VE6KDX's IC-705 beaconing at S9+40 next to the radio, 0 packets). On the FLEX-6700, a panadapter on ANT1 opened after the 2 m (XVTR) one left the 2 m slice with only hiss; FlexSkim opened its IQ panadapters last. It now opens the HF slices, then the IQ panadapters, then the 2 m slice. Found with VE6KDX's tests: APRS alone, APRS + 3 or 4 HF slices decoded; APRS + IQ streams didn't.
- APRS page: the radio's signal meter for the APRS slice ("signal -100 dBm (peak -35)"), and a log line once a minute with the strongest signal and the frame counts, so a deaf slice shows at once.
- APRS packet list: calls are in the normal text colour (they were bright link blue, VE6KDX); they still find the station on the map when clicked.
- tools/aprs_replay: runs recorded 2 m audio (Save slot audio: 2m) through the APRS decoder, for testing.

## 0.29.2 (2026-12-18)
- APRS tab: a "tried" counter next to the packet count. It counts frames the demodulator found between flags before the checksum test, to tell "no tones reach the decoder" from "tones heard but the checksum fails".
- Settings > Advanced > Save slot audio (was "Save WSPR slot audio") has a new choice, **2m (APRS slice)**. It records the APRS slice in 1-minute WAV files (wspr_slots/2m/APRS, the last hour kept) for checking the decoder on real packets.
- Correction to 0.29.1: on the FLEX-6700, 2 m is on the XVTR port after all (the radio refuses a 2 m panadapter on ANT1). Settings and Help say so again.

## 0.29.1 (2026-12-18)
- The APRS settings and Help said 2 m on the FLEX-6700 is only on the XVTR port. It also works on ANT1 and ANT2.
- New: **Your position** under Settings > APRS (2 m). Type your exact latitude and longitude (decimal, or degrees/minutes/seconds) and the APRS map pin, distances and iGate position use it instead of the middle of your grid square, which can be a couple of km off.
- The APRS slice showed "WSPR" as its mode on the Status page and the Console. It now shows "APRS".
- Console on the APRS slice: the whole 0-3.2 kHz audio (it was the narrow WSPR window), no cycle lines, and the APRS packets on the right.
- The APRS slice no longer counts as a WSPR band in the header countdown.

## 0.29.0 (2026-12-18)
- **APRS on 2 m** (VE6KDX asked): a new **APRS** page with a map (OpenStreetMap), the stations heard and every packet. Settings > APRS (2 m) turns it on: FlexSkim opens one FM slice (DFM, squelch off, muted) on 144.390 MHz, on the XVTR port by default (where the FLEX-6700 receives 2 m), and decodes AFSK 1200 / AX.25 itself. Positions (plain, compressed, Mic-E, NMEA), objects, items, weather, status and messages; course, speed and altitude; tracks of moving stations; distance and bearing from your grid; heard direct or through which digipeater. Other frequencies offered for Europe, Australia, New Zealand, China, Japan, Brazil and Argentina. FlexSkim never transmits on it.
- **Receive-only iGate** (optional, off by default): packets heard here go to APRS-IS (rotate.aprs2.net), so they show on aprs.fi. Call defaults to your call -10, the passcode is worked out from it, and the iGate can show itself on the map (the middle of your grid square, every 30 minutes). Packets from the internet or marked NOGATE/RFONLY are not gated; nothing is ever sent to RF. iGate changes don't restart skimming.
- The APRS slice takes one slice and one panadapter, and one of the radio's receivers (SCUs) for its antenna: with the HF bands already on two antennas it is left out, and the Status message says why. Settings won't save a plan that needs more antennas than the radio has receivers.
- **Fix: per-band antennas were ignored for slices since 0.20.0** whenever "IQ streams for busy bands" was on (the default): every slice opened on the default antenna. A copy of the antenna list onto itself emptied it. Slices now open on the antenna each band is set to.
- Tests: APRS parser examples from the APRS spec, the APRS-IS passcode, and 40 synthetic packets through the demodulator with noise, pre-emphasis tilt and baud error (ctest `aprs`).

## 0.28.2 (2026-12-18)
- False FT8/FT4/FST4 decodes dropped: a message whose callsign has no country and no prefix in the country file even starts like it (VE6KDX's 630 m "TU; J10BEN RC6LWP R 599 7280"), or an FST4 message in contest format ("TU; ...", "5x9"). Special-event calls and DXpeditions pass (8J1RL, TX5S, 3Y0J, VC3T, /MM). Dropped decodes are logged as "[ftx] dropped ..." and not shown, spotted or uploaded. Needs the country file; without it nothing is dropped.
- Noise tools: FlexSkim now switches off only the tools a slice reports as on, and sets AGC only when it differs. 0.28.1 sent "off" for every tool, so the log filled with harmless radio errors (0xE2000000, "Bad field 'rnnoise=0'" on a 6700 without those tools; VE6KDX's log).
- WSPR and FT8/FT4 pages list their cards lowest band first (2200 m ... 6 m), slices and IQ streams mixed, like the Settings grid. Before, slices came first in slice-letter order, then IQ streams (VE6KDX asked).
- WSPR and FT8/FT4 cards: the detail line (DAX/antenna, "From the IQ stream") always sits on its own single line, so the audio bars and activity bars line up across slice and IQ cards (VE6KDX).
- IQ panadapters left open when FlexSkim is killed (the installer updating it, a crash) are closed on the next start, also when following SmartSDR, where they showed up as SmartSDR's own empty pans and left no room: "the radio refused 4" IQ streams (VE6KDX, after installing 0.28.1). FlexSkim lists the IQ-only pans it opens in iq_pans.txt next to the settings; a pan that has a slice on it by then is left alone.
- Preamp per antenna offers the radio's own range (asked with `display pan rfgain_info`; the 6700 goes to +40 dB, VE6KDX), falling back to -10 to +40 dB.

## 0.28.1 (2026-12-18)
- Status > This PC: FlexSkim's CPU bar and figure no longer vanish when two pages (say the PC and an iPad) ask at nearly the same moment; CPU is measured over at least 3 s and the last figure is always shown (VE6KDX found it).
- More decodes from the radio's own settings (VE6KDX asked what else the API offers), under Settings > Bands and slices:
  - AGC on FlexSkim's slices: Slow (default, and now on FT8/FT4 slices too; before, they kept whatever the radio had), Off (fixed gain), Medium, Fast or Leave as the radio has it.
  - The radio's noise tools (NB, NR, ANF, LMS NR/ANF, ANFT, NRF, RNNoise, Speex NR, APF) are switched off on FlexSkim's slices (on by default), and again if band memory turns one back on. The log shows each slice's AGC and noise-tool state.
  - Wideband noise blanker (WNB) option, off by default.
  - Preamp per antenna (rfgain), "As is" by default; the radio shares it between all pans on that antenna. Settings shows what the radio reports.
- Plans now keep their own 630 m / 2200 m modes: the plan editor has the WSPR, FST4W and FST4 chips (with periods), the plan list shows them, and switching to a plan applies them (VE6KDX asked). Settings still has them for what's running now. Plans saved before this keep following Settings until edited. Plan lines in the settings file get two optional fields: `Name|freqs|ants|cw_bands|iq_rate|lf630|lf2200`.
- Console: the decode list of an IQ stream (e.g. 60m WSPR + FT8) is now laid out like a WSPR slice's: an FT8 (or FT4) section with time, message and dB, then a WSPR section with call, grid, dB and km (VE6KDX asked). The old "FT4 and WSPR marked" line, wrong on most bands, is gone.
- Credit now reads "Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code" (About, website, README, installer, start-up line, --version). VE6KDX stays the copyright holder.

## 0.28.0 (2026-12-18)
- **Windows installer**: `FlexSkim-0.28.0-setup.exe` installs into Program Files\FlexSkim with Start menu (and optional desktop) shortcuts, lets FlexSkim through Windows Firewall on private networks, can start FlexSkim at sign-in, and closes a running FlexSkim before updating. Uninstall from Windows Settings > Apps; settings in %APPDATA%\FlexSkim are kept. The zip is still there for those who prefer it.
- **Optional password for other devices** (Settings > Advanced, empty = off). Other devices watch freely; the first change they make asks for the password, which is then remembered on that device ("Forget password on this device" at the bottom of the page). The PC running FlexSkim never asks and is the only one that can set it. Stored salted and hashed; 5 wrong tries lock logins for a minute. View only still wins.
- **CW only**: Settings can be saved with no WSPR/FT8/FT4 band ticked when CW skimmer bands are (VE6KDX found "Pick at least one band" blocking it). Plans can be CW-only too.
- **60 m as an IQ band**: WSPR + FT8 on 60 m now share one 24 kHz IQ stream when "IQ streams for busy bands" is on, instead of two slices (VE6KDX asked). 60 m is never skimmed for CW.
- **630 m FST4 decodes no longer vanish** from the FT8/FT4 page: they shared a 600-message list with FT8, which 4 busy FT8 bands turned over in about 3 minutes. FST4 now has its own list, kept for an hour, so the Decodes view and the 630m FST4 card show them (bug since 0.26.0).
- FT8/FT4 page: audio meters on the IQ-stream cards (when the stream also has WSPR) and on the FST4 card.
- **iPhone/iPad alerts**: iOS pauses or reloads the page in the background, and each reload quietly took everything already in the list as seen. Each device now remembers when it last looked and alerts for what came in meanwhile (up to 10 minutes back).
- **View only**: the Spots page's Clear button is hidden on view-only devices (it did nothing there), and every button now says why when FlexSkim refuses it, or when FlexSkim can't be reached.
- WSPR: the callsign table hashtable.txt is only rewritten when it changed (it was rewritten after every band's decode).
- Code signing ready: `build-windows.sh` signs FlexSkim.exe and the installer when given a certificate (docs/SIGNING.md). This release is not signed yet.
- Website: `tools/site/make_site.py` builds a FlexSkim site (Home, Download, User Guide, Release Notes, Support, About) for GitHub Pages.
- LICENSE file (GPL-3.0) at the top of the source.

## 0.27.0 (2026-12-17)
- **Mute FlexSkim's slices on the radio** (Settings > Bands and slices, on by default; VE6KDX heard slice audio in his headphones). FlexSkim sends `audio_mute=1` to its own slices only; the DAX audio it decodes is not affected. A slice left behind on Stop is unmuted. Setting `mute_slices`.
- Header countdown also shows FST4 and FST4W with their periods ("FST4-60 0:46 · FST4W-120 1:46").
- The slice count above the band grid names 630 m / 2200 m modes ("630m WSPR+FST4W+FST4").
- Console: a 630 m / 2200 m slice gets an "FST4 200-2900" view, FST4W calls tagged at the end of their period and FST4 calls on their signal; the side panel lists WSPR, FST4W and FST4 in separate sections.
- **Band cards in the Console style** on the WSPR and FT8/FT4 pages: slice badge, band, frequency, mode chips and an audio meter in the card's top line (the "Audio captured" row is gone; hover the meter for the number).
- **Compact header pills** on narrow windows, tablets and phones: a pill with nothing to report shows only its dot and a short name; amber or red pills stay full size.
- WSPR drift is now cut to a whole number the way WSJT-X does it (it was rounded), so both programs show the same drift.
- **Automatic decoder tests** (`ctest`): 5 recorded WSPR slots (40 m and VE6KDX's 630 m) must give exactly WSJT-X 2.7's Deep decodes line for line, and 3 of VE6KDX's 630 m FST4-60 recordings plus 2 simulated FST4/FST4W signals must decode as WSJT-X does. The drift difference above was found this way.
- Code tidy-up for people who build it: `main.c` split into `session.c`, `webapi.c`, `ftxlog.c`, `lf.c` and `schedrun.c` with a shared `app.h`; the web page is now built from `web/src/` (page, style, and one script per page). The built page is unchanged.
- iPhone/iPad: "Add to Home Screen" now shows the FlexSkim logo (VE6KDX found a blank icon). Safari ignores SVG icons, so FlexSkim now serves a 180 px PNG at /apple-touch-icon.png. Remove the old shortcut and add it again to see it.
- New README and new Help screenshots.

## 0.26.0 (2026-12-17)
- **FST4W and FST4 on 2200 m and 630 m** (VE6KDX asked). The 2200 m and 630 m tiles under Settings > Bands have FST4W and FST4 chips next to WSPR, each with its period: FST4W 120/300/900/1800 s, FST4 60/120/300 s. They decode from the same slice as WSPR, so they cost no extra slice; each mode keeps its own period. Settings `lf630` and `lf2200` (for example `W,FW120,F60`; empty = WSPR only, as before).
  - The decoder is WSJT-X 3.0.1's own FST4 code (Fortran, GPL-3.0) built into FlexSkim, run at WSJT-X's deepest setting (Deep, with a-priori decoding). FST4W searches 1400-1600 Hz like WSJT-X; FST4 200-2900 Hz. Decodes that WSJT-X would mark "?" are shown but not reported.
  - FST4W decodes go to the WSPR page (marked FST4W-120 and so on), the panadapter and WSPRnet, with WSJT-X's mode numbers (3 = FST4W-120, 5, 15, 30).
  - FST4 messages go to the FT8/FT4 page (a "630m FST4" card, kept for an hour), the panadapter, PSKReporter, the telnet port and the WSJT-X UDP feed.
  - "Save WSPR slot audio" also saves FST4/FST4W periods, in FST4W-120 / FST4-60 sub-folders.
  - Tested with a simulated radio playing FST4W-120 and FST4-60 signals from WSJT-X's fst4sim: every period decoded and uploaded. Not yet tried on real signals.
  - Building from source now needs gfortran (`install.sh` installs it).
- Console: an IQ stream's WSPR/FT8/CW zoom buttons and call tags were about 450 Hz off on 80 m and 30 m (VE6KDX found it): the page got the stream's centre rounded to 3 decimals (3.573 for 3.57255). Now sent exact (/api/iq and /api/wf centre_mhz, 6 decimals).
- Status > Spot feeds lists WSPRnet first: "WSPRnet: N sent, N waiting, N failed" (VE6KDX asked; it was only in the header pill).

## 0.25.0 (2026-12-17)
- **WSPR bands decode in parallel**, one band per CPU core (VE6KDX asked). 0.24 decoded one band after another on one core: about 9 s per band in Deep, so 6 bands took nearly a minute. Now with 6 bands and 6 free cores they all finish in about 9 s.
  - WSJT-X's wsprd was made thread-safe: FFTW plans are made per call (the planner is shared, so plan making is locked program-wide, also for the CW and FT8 code), two demodulator caches became locals, the OSD's generator matrix is filled once under a lock, and the shared callsign hash table has its own lock.
  - Checked on the 29 recorded 40 m slots: decoded as 4 "bands" at once, every band gives exactly WSJT-X 3.0.1's 234 Deep decodes, in the time one band took before.
  - Settings > Advanced > **WSPR decoder threads**: Auto (default: CPU threads less one, at most 8) or 1-8. Setting `wspr_threads` (0 = auto); the old `decoders` setting is ignored. The log says "[wspr] N decoder thread(s)" at start.
- Settings > Bands > **60m WSPR frequency**: Auto by grid (default), 5.2872 (Europe, Africa, Asia) or 5.3647 (the Americas). VE6KDX's 60 m slice heard nothing on 5.2872: North American stations use 5.3647. Changing it moves a ticked 60 m WSPR slice and the plans' 60 m slices. Settings files from before 0.25 are moved to the frequency for their grid once. Setting `wspr60` ("" / "5.2872" / "5.3647").
- Log: lines from different threads no longer mix ("[IQ 30m] 3 deco00de00(s00)" in VE6KDX's log). 0.24.1 wrote the log unbuffered, so Windows wrote lines in pieces; it is now buffered and flushed every 0.1 s.
- Console: **Brightness** works again (VE6KDX found it stuck). With Auto level on (the default) the slider was greyed out. Now moving it turns Auto level off and sets the level; with Auto on, the slider follows the automatic level. Right is now brighter (it was the other way round).

## 0.24.1 (2026-12-16)
- Ready for other FlexRadio models (VE6KDX asked before a beta). Tested against a fake radio set up as a 2-slice radio (FLEX-6400/8400, Aurora AU-510) and a 4-slice radio (6600/8600, AU-520); not yet on real ones.
  - Every slice and IQ stream needs a panadapter, and these radios have as many panadapters as slices. FlexSkim now fits IQ streams into what the slices leave (a CW-only stream sharing a slice's panadapter needs none) instead of asking the radio for panadapters it doesn't have.
  - Bands that don't fit (too many bands, no panadapter left, or an antenna with no free receiver) are named in the message bar, which turns amber: "Left out, no room on the FLEX-8600 (4 slices/panadapters): 30m WSPR FT8, 20m WSPR FT8".
  - Settings counts panadapters against the radio's own number (it said 8 for every model) and log/Status messages name the model instead of "8".
  - If the radio refuses an IQ stream anyway, the message bar says "N of M IQ streams".
  - Model names are matched anywhere in the radio's reply (e.g. "AU-520M").
- Settings > Advanced > **Save support report**: one text file with versions, the radio's model and replies, settings (log file paths cut to their file names), what is running and the last ~500 KB of the log. FlexSkim now keeps that much of its log in memory (the console shows everything as before). Server: GET /api/report.
- Header: the countdown now shows each mode that is running, labelled: "next WSPR 1:16 · FT8 0:06 · FT4 0:06" (it was the WSPR slot only, VE6KDX noticed). On a phone it shows the mode of the page you're on.
- Console: slow waterfalls (WSPR slices, 1 to 4 lines a second) glide smoothly between lines instead of stepping a pixel at a time (VE6KDX asked).

## 0.24.0 (2026-12-16)
- **New WSPR decoder: WSJT-X's own.** FlexSkim now decodes WSPR with wsprd from WSJT-X 2.7.0 (its decoder files are identical in 3.0.1), run as WSJT-X runs it: three passes with subtraction, block demodulation (1, 2 and 3-symbol blocks plus bit-by-bit), the ordered-statistics decoder (OSD) for stations already in the hash table, and in Deep mode more candidate signals.
  - On VE6KDX's 29 recorded 40 m slots: FlexSkim 0.23 found 190 stations, 0.24 Normal 214, Deep 232. These are exactly WSJT-X 3.0.1's decodes (same calls, SNR, frequency), checked line by line.
  - WSJT-X's OSD decoder is Fortran; it is translated to C (third_party/wsprd/osdwspr.c), checked to give identical output to the Fortran on all 29 slots.
  - Settings > Advanced > **WSPR decoding**: Deep (default) or Normal. Deep costs about 9 s of one core per band per slot, Normal about 3 s (0.23: 1.4 s). Setting `wspr_deep`.
  - The callsign hash table (for `<CALL>` type-3 messages and OSD) is kept in hashtable.txt in the settings folder.
  - DT is now WSJT-X's own (0.0 = started 1 s into the slot); no change in meaning.
- Console: the waterfall slides evenly. Lines are held in a short queue (0.3 s, growing to 1.5 s by itself on a slow link) and painted one at a time, instead of in a jump every quarter second (VE6KDX asked).
- Console: an IQ stream that doesn't skim CW no longer shows "CW skimmer" with left-over CW spots (VE6KDX found it); the right side lists that stream's FT8, FT4 and WSPR decodes, and parts it doesn't decode are greyed and marked "(not decoded)".

## 0.23.1 (2026-12-16)
- Console: a **Speed** choice for the waterfall, Fast, Normal or Slow (VE6KDX asked). Slow keeps about 3 minutes on screen (IQ 2.5 lines/s, FT8/FT4 3, WSPR 1) so CW tags stay in view; each slow line averages the spectra taken since the last one, so short keying isn't missed. Remembered on each device. Server: /api/wf sp=f|n|s.
- Settings > Advanced > **Save WSPR slot audio** (off by default, VE6KDX approved): every WSPR slot on the chosen band is saved as a 16-bit 12 kHz WAV (WSJT-X naming, YYMMDD_HHMM.wav) in `wspr_slots/<band>` next to the settings file, newest 180 kept. These recordings are for comparing FlexSkim's WSPR decoder with WSJT-X's before the 0.24.0 decoder upgrade. Setting `save_wspr` ("" or e.g. "20m"); doesn't restart the radio session.

## 0.23.0 (2026-12-16)
- New **Console** page (VE6KDX asked): a radio-console view with live waterfalls. Your slices and IQ streams are down the left; pick one to see its live spectrum and waterfall, with a tag on each decoded signal, and its decodes on the right.
  - FlexSkim draws the waterfall itself from the audio or IQ its decoders already get (src/wf.c, a windowed FFT max-pooled to at most 768 columns), so the radio's load doesn't change. Lines come at 2/s (WSPR), 8/s (FT8/FT4) or 12/s (IQ), about 0.2 s behind the air. Only what a browser is watching is computed, up to 4 views at once, and it stops 15 s after the last look. Server: GET /api/wf (k=s|i, i, lo, hi, since).
  - WSPR slices: 200/300/1000 Hz windows at 0.7 Hz per bin, slot lines, call tags at the end of each slot.
  - FT8/FT4 slices: 0 to 3.2 kHz, cycle lines, call tags on each signal, coloured green (CQ), red (new one), orange (new band/mode), yellow (calling you).
  - IQ streams: the whole stream with the CW, FT8, FT4 and WSPR parts shaded, buttons to zoom to each part, click-to-zoom 12 kHz, CW tags with WPM.
  - Auto level (black level from the band noise), brightness, contrast and four colour sets, remembered on each device.
- Settings > **Appearance** > Start page: open FlexSkim on WSPR or Console (per device). The Console page also has an "Open FlexSkim on this page" box.
- The page's tab bar scrolls sideways on a phone instead of widening the page.

## 0.22.1 (2026-12-16)
- Spots: a **Recent alerts** box above the list (VE6KDX asked). It shows the last 30 minutes, newest first, grows up to 10 rows then scrolls, and hides when there are none. Alerts are sorted by time; before, each batch was added in arrival order.
- Spots: the country file, log and cluster lines are now one slim line of dots (hover for details, click for Status). The details moved to a new **Spots and log** card on the Status page, with each cluster's state and spot count.
- Status page is shorter (VE6KDX asked): Radio | Radio health + This PC | GPS + Time and spot feeds | Spots and log, then the slices and IQ streams.
- FT8/FT4 band cards get the activity bar the WSPR cards have (VE6KDX asked): decodes per 2 minutes over the last hour, FT8 and FT4 stacked in two shades, plus "Decodes, last hour" and "Stations, last hour". FlexSkim keeps the counts (/api/ftx "hist"), so they are there when the page opens.
- Cluster and RBN spots with impossible calls (for example 1A9VO3QEV, a skimmer's bad FT4 decode) are dropped before they reach the list, alerts or panadapters.
- Schedule: the next-change line said "sunrise min" for a change exactly at sunrise.

## 0.22.0 (2026-12-15)
- New **Schedule** page (VE6KDX asked): plans and the schedule moved out of Settings.
  - Plans have their own editor with its own band grid, CW bands and IQ width, so making or changing a plan never touches the radio or the Settings page. "Copy what's running now" starts a plan from the current bands.
  - A big on/off switch for the schedule, with what is running and the next change in your own time.
  - "Run now" on each plan puts it on the radio after a confirm (and turns the schedule off if it was on, so it doesn't switch straight back). Server: POST /api/plan/run.
  - A 24-hour bar shows which plan runs when today, with night at your grid shaded and sunrise/sunset marked.
  - Everything on the page saves as you change it, without restarting the radio session. Renaming a plan carries through to the schedule.
- Settings split into sections with a side menu: Radio, Bands and slices, CW skimmer, Reporting, Spots and log, Advanced. An amber dot marks sections with unsaved changes. Bands and slices says when its bands came from a plan.
- Header pills are shortcuts: Running/Audio/temperature to Status, WSPRnet to WSPR, PSKReporter/Telnet to Settings > Reporting, Plan to Schedule. Settings sections have their own addresses (#settings/report).
- Up to 4 DX cluster / RBN connections at once (VE6KDX asked), e.g. RBN port 7000 (CW) and 7001 (FT8/FT4) plus a cluster node. Spots from several merge into one line. Changing one connection leaves the others connected. The Spots page shows each connection's state.
- Quieter log: the radio's status lines and per-stream detail only show with the new "Detailed log" box (Advanced) or `-v`.
- WSPRnet Version column now shows `FlexSkim` + the middle version number (`FlexSkim22`), so you can see which release a station runs (VE6KDX asked; WSPRnet shows about 10 characters).
- When the schedule switches plans, the Settings page shows the new bands by itself.
- Wording pass across Settings: shorter hints, consistent names.

## 0.21.4 (2026-12-14)
- The connection to the radio has a 5 s limit and logs each step ("connecting...", "connected, waiting for the radio's greeting"), so a stall can't hang FlexSkim; it tries again every 15 s. VE6KDX's first start of each new version stalled while the Windows firewall / Norton prompt for the new program was up.
- If the web port is already taken (most likely by another FlexSkim still running), FlexSkim now says so and doesn't start, instead of running without a web page beside the other copy.

## 0.21.3 (2026-12-14)
- Fix: without SmartSDR, the radio brings back the panadapters FlexSkim had open in its last session (for example its IQ-stream panadapters) when FlexSkim signs in. They were left open and took the room of new ones, so VE6KDX's 30 m and 20 m IQ streams were refused (0x50000009) even after a power cycle. FlexSkim now closes its own station's restored panadapters at sign-in ("[pans] closing N panadapter(s) the radio restored...").
- Spots: alert settings open from a "🔔 Alerts" button next to Clear (it shows "Alerts on" when any are ticked), with a Done button, instead of a fold-out line (VE6KDX asked).

## 0.21.2 (2026-12-14)
- Fix: FlexSkim could hang for ever at "Connecting" when the radio accepted the connection but never sent its greeting (VE6KDX's 6700, likely still holding an old session). It now gives up after 10 s, says so in the log, and tries again every 15 s.

## 0.21.1 (2026-12-14)
- Alerts (VE6KDX asked): under Spots > Alerts, tick New one / New band / New mode / New slot / Unconfirmed, optionally limited to bands, CW / Digital / Phone, or stations heard here. A match brings a banner on any FlexSkim page, a beep and optionally a Windows pop-up; once per call, band and mode every 30 minutes; last 50 under Recent alerts. Kept per browser.
- The spot list holds 20,000 lines (was 1,500, which a Reverse Beacon Network feed filled in under an hour). Filtering now happens in FlexSkim, and the page gets the newest 500 matches.
- LoTW file: a QSO counts as confirmed only when its QSL_RCVD is Y, so an "all QSOs" download no longer marks everything confirmed. A file without QSL_RCVD fields still counts as all confirmed.

## 0.21.0 (2026-12-14)
- New **Spots** page (VE6KDX's idea, like DX Summit): FlexSkim's own CW, FT8, FT4 and WSPR stations plus a DX cluster's spots in one list, one line per call, band and mode, with country, continent, spotter, comment and "Heard here" (mode and SNR when FlexSkim decoded it). Filters: band, mode (CW, Digital, Phone, FT8, FT4, WSPR), source, continent, needed, call or country, last 15 min / hour / 3 h.
- DXCC needs from your log: an ADIF export (N1MM Logger+), N1MM's live contact broadcast (UDP 12060) and a LoTW confirmations ADIF. Each spot shows NEW ONE (red), NEW BAND / NEW MODE / NEW SLOT (orange) or UNCONFIRMED (yellow). Modes count as CW, Phone or Digital. Log files are read again when they change.
- Country lookup from the AD1C country file (cty.dat), downloaded to the settings folder and refreshed weekly.
- DX cluster client (DX Spider, AR-Cluster, CC Cluster): logs in with your call, reconnects by itself.
- Panadapter spots are coloured by need (red, orange, yellow), and cluster spots can go on the panadapters: needed ones only (default), all, or none.
- New settings section "Spots, DX cluster and your log". None of these settings restart the radio session.

## 0.20.3 (2026-12-14)
- Fix: WSPR cards of IQ-stream bands showed a red dot (no audio) and the header's Audio count was short, although they decoded fine. The radio sends 512 IQ pairs per packet, so the "audio arriving" mark was never updated (the fake radio used 128).

## 0.20.2 (2026-12-14)
- Status page: the "CW skimmer: IQ streams" card is now "IQ streams", with a Modes column showing what is decoded from each stream (CW, WSPR, FT8, FT4), VE6KDX asked.

## 0.20.1 (2026-12-14)
- Fix: Save and apply refused more than 8 ticked modes ("Pick 8 bands at most") although bands in an IQ stream take no slice. It now checks slices plus IQ streams against the radio's 8 panadapters, like the line above the band grid. Saved plans keep all ticked modes too (they were cut at 8).

## 0.20.0 (2026-12-14)
- Automatic IQ streams (VE6KDX's idea): a band with two or more modes ticked (WSPR, FT8, FT4) is skimmed from one DAX IQ stream instead of a slice per mode. The stream is only as wide as the ticked modes need (20 m WSPR + FT8 + FT4: 48 kHz; 10 m with FT4: 192 kHz), so it loads the radio less. A CW band takes every mode ticked on it into its CW stream (widened if needed). Up to 4 IQ streams. Setting "Bands with two or more modes use one IQ stream" under Slices (on by default); those band tiles show "IQ".
- WSPR is now decoded from IQ streams too: the stream is mixed down to the same 12 kHz audio a slice gives and goes through the same WSPR decoder, cards, spots and WSPRnet upload. Its card and Status line say "IQ 20m stream". The radio's dropped audio blocks hit slices, not the IQ streams.
- Settings count slices plus IQ streams against the radio's 8 panadapters, and stop you ticking more than fit. Up to 16 frequencies can be ticked (bands in an IQ stream take no slice).
- The start-up line and status show slices and IQ streams separately.

## 0.19.2 (2026-12-13)
- Antennas: FlexSkim now checks each of its slices' receive antenna along with the frequency and mode, and puts it back when the radio changed it (VE6KDX's 630 m slice set to ANT1 came up on RX_A, likely from the radio's band memory). Logged as "[slice X] antenna put back to ANT1 (radio had RX_A)".
- Run without SmartSDR: every slice on the radio is closed only on FlexSkim's first start. A restart (Save, a plan switch, a reconnect) closes only FlexSkim's own slices, so a slice you open in SmartSDR while FlexSkim runs stays open.
- The CW IQ log line names the mode of the slice whose panadapter it shares (FT8, FT4 or WSPR) instead of always "WSPR".

## 0.19.1 (2026-12-13)
- Fix: VE6KDX's 10 m slice stayed at 28.0755 MHz (the middle of its panadapter) and decoded nothing, because the radio ignored FlexSkim's tune. FlexSkim now unlocks each slice before tuning it, checks the radio's answer (and logs a refusal), and checks for a moved slice 15 s after start (then 15 s, then once a minute) from the slice's last report, even when the radio sends no new one.
- The web page shows each slice by the mode FlexSkim runs on it, so an FT8 slice the radio has moved no longer shows up as a WSPR card.
- FT8/FT4 cards show the slice's last cycle and "0 decodes" on a quiet band instead of "waiting".
- Plans table: each plan's bands go on their own line under its name, no longer hidden behind the buttons.
- Radio load and help: WSPR needs close to 100% audio when the radio drops audio blocks (as with CW IQ streams); "at its limit" now says WSPR loses decodes.

## 0.19.0 (2026-12-13)
- Plans and schedule (Settings > Plans and schedule): save the band grid and CW bands as named plans (up to 8), and let FlexSkim switch between them at UTC times or at sunrise/sunset (plus or minus minutes) worked out every day for your grid square. Switches happen just after an even UTC minute and are logged as [sched]. The header shows the plan in use and the next change.
- 630 m (0.4742 MHz) and 2200 m (0.1360 MHz) WSPR in the band grid.
- PSKReporter: the server's address is looked up without holding the feeds' lock (and kept for an hour), so a slow or failing name lookup (internet down) can no longer hold up decoding, the web page or a reconnect.
- Saving settings that only change plans, the schedule, the known-calls list or the spot feeds no longer restarts the radio session.

## 0.18.1 (2026-12-13)
- Fix: a slice's mode (WSPR, FT8, FT4) now comes from the frequency in Settings, not from the radio's first report. VE6KDX's 10 m FT4 slice came up as WSPR because the radio still reported the previous run's 28.0755 MHz. Panadapters are also centred on the frequency FlexSkim tuned, so they no longer drag a slice back to its old frequency.
- FT8/FT4 page has Bands and Decodes views, like the WSPR page. Bands has a card for each FT8/FT4 slice and each IQ stream that decodes FT8/FT4. FT8/FT4 slices no longer show on the WSPR page.
- Settings > Slices: the WSPR/FT8/FT4 tick boxes follow a click on the box itself straight away (before, they only changed after Save).
- Status: a Mode column in "FlexSkim's slices". The IQ box is now called "CW skimmer: IQ streams".
- Start-up log says how many slices run each mode (for example "8 slice(s): 8 FT4").
- Settings: the CW skimmer box is renamed "CW skimmer (wide IQ streams)", with wording based on what the 6700 was measured to handle and an amber warning when the slices plus IQ streams are likely too much.
- Header: a PSKReporter pill (reports sent, amber or red on send errors) and a Telnet pill (programs connected) when those feeds are on. The WSPRnet pill hides while no slice is on WSPR.
- Removed the one-off diagnostic files code (packet CSV, WSPR slot WAV) that was never shipped.
## 0.18.0 (2026-12-13)
- New: each slice can be WSPR, FT8 or FT4, in any mix (VE6KDX's idea). Settings' band grid has WSPR / FT8 / FT4 chips
  per band; every ticked chip is a slice on that mode's dial frequency (FT8 14.074, FT4 14.080 ...). FlexSkim picks
  the decoder from the slice's frequency, so slices opened in SmartSDR on FT8/FT4 frequencies work too.
- FT8/FT4 slices are decoded from their 24 kHz DAX audio with ft8_lib (15 s captures; FT4 as two 7.5 s slots) by a
  worker thread of their own, so they never wait behind WSPR decodes. They get a 100-3100 Hz filter. Their messages
  go to the FT8/FT4 tab, panadapter spots, PSKReporter, telnet and WSJT-X UDP like the IQ-stream ones.
- A CW IQ stream leaves out FT8/FT4 on a band where a slice already decodes that mode (no duplicates).
- Bands view: FT8/FT4 slices get a small card (last cycle, audio) pointing to the FT8/FT4 tab.
- Test env FTX_DUMP=<prefix> writes FT8/FT4 slices' captured audio.

## 0.17.0 (2026-12-13)
- New: PSKReporter upload of CW, FT8 and FT4 spots (IPFIX over UDP to report.pskreporter.info:4739; every 5 min,
  each call/band/mode at most every 30 min; templates in the first 3 packets, then hourly). Setting psk.
- New: CW Skimmer style telnet spot port (setting telnet_port, e.g. 7300): banner, "Please enter your callsign:",
  "DX de CALL-#:" lines for CW spots and FT8/FT4 panadapter spots, SKIMMER/SETT answered with the CW ranges
  ("SETT: vlNormal 14000.0-14070.0"), BYE. For RBN Aggregator, N1MM, Log4OM, cluster nodes.
- New: WSJT-X style UDP output of every FT8/FT4 decode (heartbeat, status with dial frequency, decode), one id per
  band and mode ("FlexSkim 20m FT8"). Setting wsjtx_udp (host:port). For Aggregator's FT# tab, GridTracker, JTAlert.
- Changing these, or the SCP switch, no longer restarts the radio session.
- Status: "Spot feeds" section; Radio load says "at its limit, WSPR still decoding" between 70 and 98 % audio
  (WSPR decodes down to 70 %), "overloaded" only below that.
- Help: section 7c on sending spots out and RBN.

## 0.16.10 (2026-12-13)
- Fixed: re-anchors of +0.5 s every ~20 s on VE6KDX's 6700 (0.16.9). The radio sometimes loses runs of exactly 16 or
  32 audio packets, which its 4-bit packet counter can't see, so the sample clock fell behind. When packets keep
  arriving 50 ms or more late for 0.3 s, FlexSkim now adds the lost runs of 16 in place. The per-minute
  `[udp] per slice spacing` line counts them ("runs of 16 lost packets filled in").
- FT8/FT4 tab shows only the last 2 decode cycles of each band and mode (VE6KDX asked); memory ring cut to 600.
- Settings: the CW bands, IQ width, FT8/FT4 and SCP options are now their own "CW, FT8 and FT4 skimmer" section with
  a short explanation (they were tucked under Slices as "CW skimmer bands").

## 0.16.9 (2026-12-13)
- Fixed: with the 6700's clock not set, its audio timestamps don't move forward, so 0.16.7 and 0.16.8 stacked every
  WSPR packet on the same instant (WSPR decodes collapsed, and the log filled with "the radio's clock is ... behind"
  lines). The radio's clock is now ignored for time of day. Each slice keeps its own sample clock, advanced by the
  radio's timestamps when they move sensibly and otherwise by the packet counter (which also shows lost packets),
  and anchored to the PC clock. Re-anchor messages are capped at 3 per slice; the per-minute line counts the rest.
- Decodes and Bands are now one WSPR tab with Bands / Decodes buttons (old #decodes and #bands links still work).

## 0.16.8 (2026-12-13)
- New: FT8 and FT4 skimming (VE6KDX asked), decoded with ft8_lib (MIT, Kārlis Goba) from the CW skimmer's IQ streams, so it
  needs no extra slices and doesn't touch the WSPR audio. A band's IQ stream must cover the mode's dial frequency
  (at 96 kHz: 20 m and 17 m get FT8 and FT4, 15 m and 10 m FT8). New FT8/FT4 tab (band, mode, call and CQ filters,
  distance), panadapter spots (each station at most every 10 minutes per band and mode), setting "Also decode FT8 and
  FT4" (on by default). About 1% of one core per 192 kHz band. Upload to PSKReporter is not done yet.
- Fixed: Settings > Save and apply did nothing while any CW skimmer band was ticked (0.16.6-0.16.7): the CW tick boxes
  were mistaken for WSPR band tiles.

## 0.16.7 (2026-12-13)
- WSPR with CW on, second try: 0.16.6 still timed VE6KDX's audio by the PC clock, because his 6700's clock isn't set at
  all (its timestamps are nowhere near today's date) and 0.16.6 only trusted timestamps after the year 2001. Now any
  radio timestamp is used for spacing, whatever date it shows. The log and the Status page ("Radio clock") say
  "not set (N days off)" for such a radio; that is harmless.
- The slice note only mentions a DIGU offset other than the usual 1500 Hz.

## 0.16.6 (2026-12-13)
- WSPR with CW on: fixed. When the radio's clock was 30 s or more off the PC's (VE6KDX's 6700 has no GPS and had just
  been power-cycled), FlexSkim ignored the radio's timestamps and packed the audio packets that arrived end to end.
  With the CW IQ streams on, the radio sends only about 86% of the audio packets, so the WSPR audio was squeezed
  together and the 0.68 s symbols smeared: 0-3 decodes per slot instead of 10-25. FlexSkim now always places the
  audio by the radio's timestamps (the PC clock still gives the time of day), so missing audio stays a gap.
  The minute log line also says how many packets were timed by the PC clock.
- Settings: CW skimmer bands are tick boxes (up to 4) instead of a text box.
- Settings: "Save and apply" sits in a bar that stays at the bottom of the screen and turns amber with unsaved changes.

## 0.16.5 (2026-12-13)
- FlexSkim now holds its own slices where it tuned them. If the radio reports a slice on another frequency or not in
  DIGU, FlexSkim logs it ("[slice H] put back to 21.094600 MHz DIGU (radio had ...)") and tunes it back, at most once a
  minute and 5 times per run. Another station's 15 m slice (0.12.2) sat at 21.0976 MHz although set to 21.0946, so every 15 m
  spot was 3 kHz high. RIT or a DIGU offset on a FlexSkim slice is logged too.
- The WSPR panadapter zoom is at least 4 kHz wide, so the slice no longer sits exactly on the panadapter's left edge
  (the 6700 moves slices near an edge).
- WSPR: decodes whose callsign can't exist (Q prefixes, a leading 0, no proper call area digit and suffix, such as
  0X4PEI, 014AJJ, Q66VFY seen at another station) are ignored: not shown on the cards, not spotted, not uploaded. They used to
  show up as the "furthest" or best "km per watt". The log still lists them, marked "not a possible callsign".

## 0.16.4 (2026-12-13)
- "Run without SmartSDR": retries after the radio refuses FlexSkim back off (every 15 s at first, then every minute,
  then every 5 minutes), so the radio's relays don't click every 15 s while another program holds it.
- New log line once a minute when WSPR audio is below 97%: "[udp] per slice by timestamp (ms skipped / skips /
  clock resets)". It shows whether the radio's own timestamps mark the missing audio, to find out why WSPR decodes
  drop so much more than the missing audio explains while CW is on (VE6KDX's A/B test, 17:48Z 13-Dec).

## 0.16.3 (2026-12-13)
- "Run without SmartSDR": if the radio twice doesn't answer "client gui <saved station ID>" (VE6KDX's 6700 after an old
  FlexSkim was killed while signed in, even after a power cycle), FlexSkim asks for a fresh station ID and saves it.
  Waits up to 10 s for the answer (was 5).
- A clearer message when port 8080 is taken (usually another FlexSkim still running).
- CW: contest and activity words after CQ (WES = SKCC Weekend Sprintathon, SKCC, CWT, SST, MST, NS, FOC, FD, NAQP,
  WWFF, IOTA, ...) count as a CQ, like TEST and POTA.

## 0.16.2 (2026-12-13)
- "Run without SmartSDR": when the radio doesn't answer "client gui" (another SmartSDR connected, or the radio still
  dropping an old connection), FlexSkim now retries every 15 s instead of stopping (VE6KDX's run, 16:08Z 13-Dec).
- CW: calls of an unusual shape that aren't in the Super Check Partial list (3 characters like N2Y or M7A, or a
  4-letter suffix like WA7AMTM) need 4 copies before they are spotted.

## 0.16.1 (2026-12-13)
- CW: fixed a lock-up. A CW band finding a call and the web page asking for the CW tab at the same moment could
  wait on each other for ever (0.15.0-0.16.0). On VE6KDX's overnight run that stopped CW decoding and froze the web page
  (it kept showing 00:10Z) while WSPR decoding and uploads went on. Spot history now has its own lock.
- The log window now also shows the status messages from the web page's message bar ("Cannot reach the radio",
  "Stopped. Press Start.", ...), so a stall is explained in the log.

## 0.16.0 (2026-12-12)
- CW: Super Check Partial (VE6KDX asked). FlexSkim downloads MASTER.SCP from www.supercheckpartial.com into the
  settings folder (next to flexskim.conf) on your PC, and again when it is a week old; it isn't shipped with FlexSkim.
  A copy you put there yourself is used too. Setting: "Use the Super Check Partial list" (on by default).
- With the list: a known call is spotted after one copy following CQ/TEST/DE (two elsewhere); calls not in the list
  need the same as before (2 after CQ/DE, 3 elsewhere), so new and casual operators are still spotted. A copy one
  letter off a known call the same signal has sent is counted as that call.
- CW tab: number and date of the known calls; a tick after spotted calls that are in the list.
- Test (VE6KDX's 60 s 20 m recording, stand-in list): 9 spots instead of 4, all real calls.

## 0.15.1 (2026-12-12)
- CW: "DE" run into a call ("DEW0BZ", VE6KDX's first on-air run) is now read as DE + the call (W0BZ).
- CW: a call is never built by joining QSO words: "UR 5NN" was spotted as UR5NN. Words like UR, ES, TU, RST, NR,
  5NN, 599, 73 are not joined, and nothing containing 5NN or 599 counts as a call.
- CW: less memory: ONNX Runtime no longer keeps a memory plan for every batch size (VE6KDX's 0.15.0 used 750 MB with
  4 CW bands; one band in a test went from 326 to 237 MB at the same CPU).
- VE6KDX's first run (0.15.0, 4 x 96 kHz, 8 WSPR bands at 84% audio): about 10 of 12 CW spots real calls in 5 minutes.

## 0.15.0 (2026-12-12)
- CW skimmer: FlexSkim now decodes CW. On each band in "CW skimmer bands" (up to 4) it opens a DAX IQ stream,
  finds every keyed signal in the band's CW segment (e.g. 20 m 14.000-14.070), copies it with the DeepCW neural
  Morse model (third_party/deepcw, MIT, run with ONNX Runtime 1.22, MIT) and posts each callsign as a CW spot on the
  panadapter (comment: speed, CQ, SNR). A call is spotted once it has been copied twice, and again on the same
  frequency after 10 minutes.
- New CW tab: the CW spots (filter by band, call, CQ only) and every signal being copied, with its live text.
- New API: GET /api/cw. "Clear" also clears the CW spots.
- Tested on VE6KDX's 60 s 20 m recording (192 kHz): K0BUF, N5QLZ, K4SWL, NZ0T, W0MM spotted; KA1UUM, KA8HDT, W0GAF,
  WA5ZEG, KF0VZY and others copied. About 9% of one CPU core per 192 kHz band.
- Windows zip now has onnxruntime.dll next to FlexSkim.exe; Linux installs it in /usr/lib/flexskim. Without it
  FlexSkim runs WSPR as before and the CW tab says why CW is off.
- tools/cw_replay: runs a recorded IQ file through the CW skimmer.

## 0.14.7 (2026-12-12)
- CW test: when FlexSkim moved the 10 m panadapter for a 96 kHz IQ stream, the radio moved the WSPR slice on it from
  28.1246 to 28.0834 MHz (it sat 7 kHz from the panadapter's edge). The WSPR slice is now kept at least 8 kHz inside
  the edge, and is tuned back to its WSPR frequency right after the panadapter moves.
- VE6KDX's test: 8 WSPR slices + 4 IQ streams at 96 kHz = 88% WSPR audio, IQ 100%. 4 WSPR + 4 x 192 kHz = 98%.

## 0.14.6 (2026-12-12)
- CW test: a CW band with a WSPR slice always shares its panadapter. At 96 kHz the 10 m WSPR window (28.126 MHz) was
  outside the stream around 28.075, so FlexSkim looked for a 9th panadapter and found none (VE6KDX's test 2). The IQ
  stream now starts 3 kHz below the band edge, where the CW is busiest, and moves up only as far as it must to keep
  the WSPR window inside. At 96 kHz: 20 m 14.013-14.099, 15 m 21.012-21.098, 10 m 28.042-28.128.
  At 192 kHz every band covers its bottom edge and WSPR.
- VE6KDX's tests on the 6700 with 8 WSPR slices: 1 x 192 kHz IQ -> WSPR audio 94%; 3 x 96 kHz -> 92%;
  4 x 192 kHz -> 68% (too little for WSPR).

## 0.14.5 (2026-12-12)
- CW test: IQ arrives on VE6KDX's 6700 (0.14.4: 4 x 192 kHz, 100%, 0 lost, 512 samples a packet). Its floats are
  little-endian on a +-32768 scale; 0.14.4 read them big-endian (level -803 dBFS). Fixed, and the samples are now
  scaled to +-1, in the level and in recordings.
- Known: with 8 WSPR slices plus 4 IQ streams at 192 kHz the 6700 sends only 68% of the WSPR audio, too little to
  decode. Clear the CW bands box for normal WSPR.

## 0.14.4 (2026-12-12)
- CW test: the radio refused the IQ connection's UDP port ("Port/IP pair already in use": it was the WSPR audio's
  port). The IQ now has its own UDP port and receive thread, so it also can't delay the WSPR audio on this PC.

## 0.14.3 (2026-12-12)
- CW test: still no IQ with 0.14.2 on VE6KDX's 6700. The radio sends DAX IQ to a client that is bound to a station (as
  SmartSDR's DAX program is), not to the station's own connection. FlexSkim now opens a second connection to the
  radio, binds it to its station ("client bind"), gives it the same UDP port and creates the IQ streams on it. This is
  how SparkGap does it on a 6700. The log shows the bind with "[iq] second connection".

## 0.14.2 (2026-12-12)
- CW test: IQ now set up in the order the radio needs: create the IQ stream, then put its channel on the panadapter,
  then set the rate. 0.14.0/0.14.1 put the channel on the panadapter first; VE6KDX's 6700 accepted every command but
  sent no IQ. The working order comes from SparkGap (open-source skimmer, GPL-3.0), which streams DAX IQ from a 6700.

## 0.14.1 (2026-12-12)
- CW test: on VE6KDX's 6700 every IQ command was accepted, but no IQ showed up. The log now names every stream the radio
  sends that FlexSkim didn't ask for (once each, with its packet class), and the IQ card says when a stream has had
  no IQ 6 s after it was set up.

## 0.14.0 (2026-12-12)
- CW skimmer, step 1 (VE6KDX asked): DAX IQ streams for testing. New setting "CW test: IQ streams on bands" (Settings,
  e.g. `20,17,15,10`, up to 4) and "IQ stream width" (default 192 kHz). For each band FlexSkim puts a DAX IQ channel
  (1 to 4, in the order given) on the panadapter of that band's WSPR slice, or opens a panadapter of its own if WSPR
  isn't running there, and centres it so the CW segment and the WSPR frequency are both inside (20 m: 14.075 MHz,
  17 m: 18.100, 15 m: 21.075, 10 m: 28.075). No CW decoding yet.
- Status page: new "CW test: IQ streams" card with the IQ arriving (% of the rate), packets per second, packets lost per
  minute by the radio's counter, and the stream's level. Every command the radio refuses is shown there and logged.
- Record 60 s of any IQ stream to an IQ WAV file (I left, Q right, 32-bit float, about 92 MB at 192 kHz) next to the
  settings file. Lost packets are filled with silence so the timing stays right. HDSDR and SDR# can play the file.
- WSPR is unchanged. With no CW bands set, FlexSkim does exactly what 0.13.1 did.

## 0.13.1 (2026-12-12)
- WSPRnet: the Version column on wsprnet.org cut "FlexSkim-0.13.0" down to "FlexSkim-0" (it shows only about
  10 characters). Spots now report the version as just `FlexSkim`. The full version still goes in the upload's
  User-Agent, the log and the web page.

## 0.13.0 (2026-12-12)
- Full Help guide (VE6KDX asked): 14 sections with screenshots covering installing, quick start, every page, every
  setting, SmartSDR vs. own-station mode, phones and View only, amplifier band data, antennas, DAX, clock,
  troubleshooting and long-term running. Built into FlexSkim (Help link next to the tabs, /help, works offline, on
  phones and in View only) and shipped as HELP.html in the Windows zip. Printable.
- WSPRnet: a spot that still fails after its 3 quick tries (timeout or server error) is kept and tried again 2, 5
  and 10 minutes later, after the even-minute rush. Only then is it counted as failed. Queued now includes spots
  waiting for a later try. Spots WSPRnet rejects outright (HTTP 4xx) aren't retried.

## 0.12.2 (2026-12-12)
- WSPRnet: 4 uploads at once instead of one after another (WSPRnet often takes a second or more per spot, so a busy
  slot could still be uploading when the next one arrived). Tested against a server that takes 1 s per spot: 40
  spots in 10 s instead of 40 s. On Windows, WinINet's 2-connections-per-server limit is raised to 8.

## 0.12.1 (2026-12-12)
- View only: the Settings tab is hidden on other devices (VE6KDX's idea), so they see only Decodes, Bands and Status.

## 0.12.0 (2026-12-12)
- View-only for other devices: new setting "Let other devices change settings and start or stop" (Settings >
  Advanced; config remote_control, default on). Off: phones, tablets and other PCs can watch every page but the
  server refuses their changes (HTTP 403), and the page hides Start/Stop, Clear and Save and shows "View only".
  Only the computer running FlexSkim can change this setting. New GET /api/whoami.
- Phone and tablet layout: settings rows stack on narrow screens, one band per line, status cards one per row, and
  wide tables scroll sideways inside their card instead of widening the page (checked at iPhone 13 and iPad sizes).

## 0.11.0 (2026-12-12)
- New setting "Amplifier band data follows" (Settings > Slices; config amp_mhz). For an amplifier switched by the
  radio's USB cables set to "TX Slice" (a band-switched amplifier on CAT cables): FlexSkim makes the chosen band's slice the
  TX slice after start-up, so the amp goes to that band and its antenna instead of whatever band the radio picks.
  FlexSkim never transmits. Default "No TX slice" keeps 0.9.1's behaviour.

## 0.10.5 (2026-12-12)
- Status page, Radio health: new "Radio load" line (light / busy, keeping up / struggling / overloaded) with slices
  and panadapters in use and the worst slice's audio over the last hour. The radio reports no CPU load of its own,
  so this is worked out from what it does report.
- Status page, raw values: long names (e.g. enforce_private_ip_connections) wrap instead of running into the value.

## 0.10.4 (2026-12-12)
- Status page, This PC rearranged: a small table puts CPU and memory for the whole PC and for FlexSkim side by side
  with bars and fixed-width figures, so nothing jumps around as the numbers change; clock items grouped under Time.
- "Signal in filter" renamed "Level in filter (noise)", with a tooltip explaining the S-units.

## 0.10.3 (2026-12-12)
- Status page, This PC: FlexSkim's own CPU use (as a share of the whole PC, so it compares with the PC's figure)
  and memory, next to the PC totals. The Radio clock line also shows when the radio sends no usable timestamps.

## 0.10.2 (2026-12-12)
- Fix: audio was timed by the radio's clock, which can be a second or more off (a radio without GPS that nothing
  sets; VE6KDX's decodes showed DT -1.2 s while his PC was GPS-locked). FlexSkim now uses the radio's timestamps only
  for spacing and the PC clock for the time of day. The log and the Status page show how far the radio's clock is
  off.
- Fix: every DT was reported 1.0 s too low (the vendored wsprd assumes its recording starts 1 s into the slot;
  FlexSkim's starts at the slot boundary). DT now matches WSJT-X, on the page and in WSPRnet reports, so the
  Clock check reads correctly. A station transmitting on time now shows DT near 0.

## 0.10.1 (2026-12-12)
- Credit: "Written by VE6KDX with the use of Claude Code" on the web page footer, at start-up, in --version, in the
  Windows file properties and in the READMEs.

## 0.10.0 (2026-12-12)
- Finds radios on the network by itself (the radio's discovery broadcasts on UDP 4992, as SmartSDR does).
  Settings lists every radio found with a "Use this radio" button; on a fresh install with one radio on the
  network FlexSkim fills in its IP address. FlexSkim listens only while stopped, so it never holds port 4992 while
  SmartSDR, DAX or CAT may need it. API: /api/discovery.
- When stopped with no radio set, the page says it is looking for radios instead of just "Stopped".

## 0.9.3 (2026-12-12)
- Status page, This PC: "Clock check" from the decodes. The median DT of the last hour's decodes sits near 0 s when
  the PC clock is right (green within 0.5 s, amber within 1 s, red beyond). Works on Windows and Linux alike.

## 0.9.2 (2026-12-12)
- Status page: "Audio last minute" is measured over the real time that passed (it showed 103%), the health bars are
  wider, a radio without GPS just says "No GPS fitted", and Windows shows CPU use.

## 0.9.1 (2026-12-12)
- Each slice's receive antenna is shown on the Bands cards and on the Status page (which also marks a TX slice).
- FlexSkim's slices are no longer the transmit slice ("slice set N tx=0"). The radio's USB/accessory band data
  follows the TX slice, so a FlexSkim slice on 160 m was switching the amplifier to 160 m.
- Fix: 0.8.0's Status page styles had squeezed the Bands cards' figures.

## 0.9.0 (2026-12-12)
- Windows version: FlexSkim.exe (64-bit, Windows 7 and later), built from the same code with MinGW-w64
  (build-windows.sh). Opens the web page on start; closing its window closes FlexSkim's slices first. Settings in
  %APPDATA%\FlexSkim\flexskim.conf. WSPRnet upload uses Windows' own WinINet. The Status page shows CPU use and
  memory; load average, CPU temperature and clock sync are Linux-only for now.
- "Run without SmartSDR": FlexSkim's panadapters are opened tiny (64x32 pixels, 1 FPS, slowest waterfall), as
  nobody looks at them, so the radio has more time for the audio.
- WSPRnet upload code no longer needs libcurl for escaping; Linux still uses libcurl to send.

## 0.8.0 (2026-12-12)
- New Status page: the radio (model, name, serial, firmware, uptime, address, available slices and pans, reference
  oscillator, transmit state), radio health meters (PA temperature, supply voltages, fans), GPS, this PC (load,
  memory, CPU temperature, clock sync, dropped packets) and FlexSkim's slices (signal level in the filter, audio
  arriving per minute, packets lost). Everything else the radio reports is under "raw values". API: /api/status.
- The radio's temperature (hottest meter, normally the PA) is shown in the page header.

## 0.7.1 (2026-12-12)
- Fix: 0.6.3/0.7.0 set the waterfall RATE to 100, its fastest; it is now set to 1, the slowest.

## 0.7.0 (2026-12-11)
- Each slice's panadapter zooms in on the WSPR window (dial + 1.4-1.6 kHz) so the traces are visible. Width is a
  Settings choice: 2, 3 (default), 5, 10 or 20 kHz, or leave SmartSDR's width. Sent again once all slices are up.

## 0.6.3 (2026-12-11)
- FlexSkim's panadapters open at 5 FPS with the slowest waterfall (Settings, on by default). With 8 pans at full
  rate the 6700 sent only 76% of the DAX audio; with the displays turned down it sent 92%.

## 0.6.2 (2026-12-11)
- Slots now decode from 70% of the audio (8 slices on a 6700 were arriving at 73-75%, just under 0.6.1's 75%).
- Once a minute, when audio is missing, the log also shows per slice how many packets arrived and how many the
  radio's packet counter says were lost, to tell "lost on the network" from "the radio sent fewer".
- Logs it if the radio refuses reduced-bandwidth DAX.

## 0.6.1 (2026-12-11)
- Fix: with 8 slices on a slower PC about a quarter of the audio packets went missing, and every slot fell below the
  90% needed, so nothing decoded and nothing was logged. Slots now decode from 75% up, a short slot is logged with
  its percentage, and once a minute FlexSkim reports if audio packets are missing and how many this PC dropped.
- FlexSkim's slices get a 1300-1700 Hz filter and slow AGC (Settings, on by default), so strong signals elsewhere
  in the passband don't pump the AGC.
- The installer raises the Linux UDP receive buffer limit (net.core.rmem_max = 8 MB) so the PC can absorb short stalls.

## 0.6.0 (2026-12-11)
- On Stop/exit, optionally load a SmartSDR global profile (picked from the radio's list), or the layout saved
  automatically when FlexSkim started.

## 0.5.1 (2026-12-11)
- When FlexSkim opens the slices (following SmartSDR), it first closes your station's other slices and their
  panadapters (keeping slice A, per "When stopping, keep"), so all receivers are free.
- Each slice's antenna is now also set with `slice set rxant=`, because the radio ignored the antenna given when
  the panadapter was created.

## 0.5.0 (2026-12-11)
- Reads the radio's model, slice count, receivers (SCUs) and antenna list on connect; the page limits bands to match.
- Antenna choice per band (up to as many different antennas as the radio has receivers).
- DAX channel follows the slice letter (A = DAX 1 ... H = DAX 8) and is put back if changed.
- "Run without SmartSDR": FlexSkim signs in as its own station; closes all open slices first.
- Logo, favicon and new page background; more figures on the band cards.
- Installer (`install.sh`, .deb package, background service that starts on boot).
- Version numbering.

## 0.4.0 (2026-12-11)
- Web page on port 8080: decodes, bands and settings; settings file.
- FlexSkim opens slices on chosen bands, each on its own panadapter, and closes them on Stop
  (keeping slice A when following SmartSDR).

## 0.3.0 (2026-12-11)
- WSPRnet upload; one log line per decode; fix for decodes with an unresolved (hashed) callsign.

## 0.2.0 (2026-12-11)
- Headless SmartSDR API client: DAX audio from every slice of one station, wsprd decoder, spots on the panadapter.
