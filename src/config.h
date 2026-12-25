// SPDX-License-Identifier: GPL-3.0-or-later
/// @file config.h
/// @brief OctoSkim settings, kept in a key=value file (default ~/.config/octoskim/octoskim.conf).
#ifndef OCTOSKIM_CONFIG_H
#define OCTOSKIM_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_PLANS 16 ///< 8 time slots, each with up to two band sets (0.37.0); was 8
#define MAX_FREQS 16 ///< ticked band/mode frequencies (a band in an IQ stream takes no slice, so more than 8 fit)
#define MAX_SCHED 12

/// A saved band plan: the managed slices (frequencies + antennas) and the CW skimmer bands, under a name.
struct plan {
    char name[24];
    int nfreqs;
    double freqs[MAX_FREQS];
    int nants;
    char ants[MAX_FREQS][8];
    char cw_bands[48];
    int iq_rate;
    bool has_lf;     ///< the plan carries its own 630 m / 2200 m modes (0.28.1); old plans follow Settings
    char lf630[24];  ///< same format as config lf630
    char lf2200[24];
};

struct config {
    char host[128];        ///< Radio IP
    char station[64];      ///< SmartSDR station to follow ("" = first found)
    char slices[16];       ///< Slice letters to skim ("" = all of the station's slices)
    int first_dax;         ///< Lowest DAX channel to use
    int gain;              ///< DAX audio gain 0-100
    int udp_port;          ///< 0 = any free port
    int decoders;          ///< Old "decoders" key (before 0.25.0); read but no longer used
    int wspr_threads;      ///< WSPR decoder threads, one band each at a time; 0 = auto (CPU threads - 1, max 8)
    char call[16];         ///< Reporter callsign
    char grid[8];          ///< Reporter locator
    bool upload;           ///< Report to WSPRnet
    char upload_url[160];  ///< WSPRnet endpoint (changeable for testing)
    int http_port;         ///< Web GUI port, 0 = off
    bool autostart;        ///< Start skimming when the program starts
    bool manage_slices;    ///< OctoSkim opens its own slices at freqs[] (and closes them on stop)
    int nfreqs;
    double freqs[MAX_FREQS]; ///< Dial frequencies in MHz for managed slices
    char antenna[8];       ///< Default RX antenna for managed slices (ANT1, ANT2, RX_A, RX_B)
    int nants;
    char ants[MAX_FREQS][8]; ///< Per-band RX antenna, parallel to freqs[] ("" = default antenna)
    char ant_list[64];     ///< Antennas the radio reported (ant list); set by OctoSkim
    int scus;              ///< Receivers (SCUs) the radio has = most antennas at once; set by OctoSkim
    char radio_model[24];  ///< Last model the radio reported (e.g. FLEX-6700); set by OctoSkim
    int max_slices;        ///< Slices that model has (2, 4 or 8); set by OctoSkim, 8 until known
    char stop_profile[64]; ///< SmartSDR global profile to load on Stop/exit ("" = none, "*saved*" = layout from before Start)
    bool remote_control;   ///< Other devices may change settings/start/stop (false = they can only look)
    char pw_salt[33];      ///< Optional password for other devices (0.28.0): random salt, hex ("" = no password)
    char pw_hash[65];      ///< sha256(salt + password), hex ("" = no password). Never sent to the page.
    double amp_mhz;        ///< Make the OctoSkim slice nearest this dial frequency the TX slice, so a band-switched amp
                           ///< (CAT/BCD cable on "TX Slice") follows that band; 0 = no TX slice (default)
    int pan_zoom_khz;      ///< Panadapter width around the WSPR window, kHz (0 = leave the radio's width)
    bool cw_decode;        ///< runtime (config_effective): decode CW on the CW bands' streams (CW module on)
    bool rtty;             ///< runtime (config_effective): decode RTTY on the CW bands' streams (RTTY module on, 0.38.0)
    bool scp;              ///< CW: use (and download weekly) the Super Check Partial known-calls list
    bool ftx;              ///< also decode FT8/FT4 where the CW IQ streams cover them
    bool psk;              ///< report CW/FT8/FT4 spots to PSKReporter
    int telnet_port;       ///< CW Skimmer-style telnet spot port, 0 = off
    char wsjtx_udp[64];    ///< "host:port" for WSJT-X-style UDP decode messages, "" = off
    char slice_agc[8];     ///< AGC on OctoSkim's slices: "slow" (default), "off" (fixed gain) or "radio" (leave it)
    bool dsp_off;          ///< turn the radio's noise tools (NR, NB, ANF and friends) off on OctoSkim's slices
    bool wnb;              ///< wideband noise blanker on OctoSkim's slices' panadapters
    char rfgain[64];       ///< preamp per antenna, "ANT1:10,RX_B:0" ("" or a missing antenna = leave as the radio has it)
    bool mute_slices;      ///< Mute OctoSkim's slices on the radio's headphones/speaker (DAX is not affected)
    bool light_display;    ///< Slowest FPS and waterfall rate on OctoSkim's panadapters, so the radio has time for DAX
    bool narrow_filter;    ///< Set OctoSkim's slices to a 1300-1700 Hz filter and slow AGC
    bool standalone;       ///< Sign in as OctoSkim's own station instead of following SmartSDR (works with the PC off)
    char gui_client_id[48];///< Client id the radio gave OctoSkim's own station (kept between runs)
    char cw_bands[48];     ///< Bands to open a DAX IQ stream on for CW, e.g. "20,17,15/ANT2,10" ("" = none, max 4)
    bool iq_auto;          ///< A band with 2+ digital modes ticked gets one IQ stream instead of a slice per mode
    int iq_rate;           ///< DAX IQ sample rate, Hz (24000, 48000, 96000 or 192000)
    int multiflex;         ///< Share the radio: run as a second station (multiFLEX, switched on in the radio if off)
    char keep_slice[9];    ///< Slices kept for the operator in managed mode ("AB"): never closed, receivers left free
    int nplans;
    struct plan plans[MAX_PLANS]; ///< plan1..plan16 in the file: "Name|freqs|ants|cw_bands|iq_rate[|lf630|lf2200]"
    bool sched_on;         ///< change plans automatically by the schedule
    char sched[600];       ///< "06:00>Day,sunset-60>Night|Night set 2|6": time slots, each a start (UTC hh:mm, or
                           ///< sunrise/sunset +-minutes) and a band set, or two band sets that take turns every N minutes (0.37.0)
    char sched_plan[24];   ///< plan the scheduler applied last (set by OctoSkim)
    char adif_path[400];   ///< the operator's ADIF log export (N1MM Logger+ File > Export > ADIF), "" = none
    char lotw_path[400];   ///< LoTW confirmations ADIF (lotwreport.adi), "" = none
    int n1mm_port;         ///< UDP port for N1MM contact broadcasts, 0 = off
    char cluster[300];     ///< DX clusters "host:port,host:port" (up to 4), "" = off
    char cluster_call[16]; ///< call to log in to the cluster with ("" = call)
    int cluster_pan;       ///< cluster spots on the panadapters: 0 none, 1 needed only, 2 all
    bool spot_color;       ///< colour panadapter spots by DXCC need
    bool log_detail;       ///< detailed log for troubleshooting (every stream, command and radio message)
    bool wspr_deep;        ///< WSPR decoder depth: 1 = WSJT-X Deep (default), 0 = Normal
    int ftx_depth;         ///< FT8/FT4 decoder depth (0.34.0): 3 Deep (default), 2 Normal, 1 Fast, as WSJT-X
    char wspr60[12];       ///< 60m WSPR dial: "" = by grid (Americas 5.3647, else 5.2872), or "5.2872" / "5.3647"
    char lf630[24];        ///< 630 m slice modes: "W" (WSPR, default), "FW120".."FW1800" (FST4W), "F60"/"F120"/"F300" (FST4), space separated
    char lf2200[24];       ///< same for 2200 m
    char save_wspr[8];     ///< save each WSPR slot's audio as a WAV for this band ("20m"), "" = off
    // APRS on 2 m (0.29.0)
    bool aprs;             ///< open an FM slice for APRS (it takes one slice/panadapter and one receiver)
    double aprs_mhz;       ///< APRS frequency (144.390 in North America, 144.800 in Europe)
    char aprs_ant[8];      ///< its antenna (XVTR: the 6700's 2 m receive is on the XVTR port)
    double aprs_hf;        ///< HF APRS dial in MHz (USB, 300 baud 1600/1800 Hz), 0 = off (0.30.0)
    bool igate;            ///< receive-only iGate: packets heard go to APRS-IS
    char igate_call[16];   ///< iGate call with SSID ("" = call-10)
    char igate_server[64]; ///< APRS-IS server host:port
    bool igate_beacon;     ///< send the iGate's own position (from the grid) every 30 minutes
    char igate_comment[48];///< comment on that position
    bool ag;               ///< Antenna Genius: pick its antennas for OctoSkim's bands (0.33.0)
    char ag_host[128];     ///< its address ("" = find it on the LAN)
    char ag_map[64];       ///< ports without a Flex binding in the AG: "A=ANT1,B=ANT2" ("" = bound ports only)
    char ant_info[400];    ///< Antennas module (0.38.0): "ANT1=name|bands|amp;RX_B=630 Inv-L|2200,630|" (bands "" = all)
    char position[48];     ///< exact station position (lat, lon) for the APRS map and iGate; "" = middle of the grid square
    // Modules (0.35.0): what the operator chose to use. Off = hidden on the page and never started; settings are kept.
    char modules[128];     ///< "wspr,ft8,fst4,cw,rtty,aprs,spots,sched,ag,amp,antennas" (any of them, comma separated)
    bool setup_done;       ///< the first-start setup page was finished (false on a new install)
};
/// Every module name, in page order.
#define CONFIG_MODULES "wspr,ft8,fst4,cw,rtty,aprs,spots,sched,ag,amp,antennas"
/// True if module m ("cw") is switched on in c.
bool config_module_on(const struct config *c, const char *m);

/// Writes plan p as "Name|freqs|ants|cw_bands|iq_rate".
void config_plan_text(const struct plan *p, char *out, size_t len);

void config_defaults(struct config *c);
/// RX antenna for managed band i.
const char *config_band_ant(const struct config *c, int i);
/// Loads key=value pairs; unknown keys are ignored. Returns 0 if the file was read, -1 if it doesn't exist.
int config_load(struct config *c, const char *path);
/// The 60m WSPR dial frequency in use (MHz): the wspr60 setting, or by the grid's longitude when it's "".
double config_wspr60(const struct config *c);
/// Moves every slice and plan frequency at `from` (60m WSPR) to `to`.
void config_move_60m(struct config *c, double from, double to);
/// Reads an lf630/lf2200 value: WSPR on, FST4 period (0 = off), FST4W period (0 = off). Returns 0 if valid.
int config_lf_parse(const char *v, bool *wspr, int *fst4, int *fst4w);
#define WSPR60_EU 5.2872
#define WSPR60_NA 5.3647
int config_save(const struct config *c, const char *path);
/// Sets one setting from text. Returns 0 if the key is known and the value valid.
int config_set(struct config *c, const char *key, const char *value);
/// Default path: $XDG_CONFIG_HOME/octoskim/octoskim.conf or ~/.config/octoskim/octoskim.conf
void config_default_path(char *out, size_t len);
int config_migrate_old(const char *new_path);
/// Writes the settings as a JSON object.
int config_to_json(const struct config *c, char *out, size_t len);

#endif // OCTOSKIM_CONFIG_H
