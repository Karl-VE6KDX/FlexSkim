// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform.h"
#include <dirent.h>
#include <sys/stat.h>

#include "json.h"
#include "sched.h"
#include "iq.h"

void config_defaults(struct config *c) {
    memset(c, 0, sizeof(*c));
    c->first_dax = 1;
    c->gain = 50;
    c->decoders = 2;
    snprintf(c->upload_url, sizeof(c->upload_url), "https://wsprnet.org/post");
    c->http_port = 8080;
    c->autostart = true;
    snprintf(c->antenna, sizeof(c->antenna), "ANT1");
    snprintf(c->keep_slice, sizeof(c->keep_slice), "A");
    c->multiflex = 1;
    snprintf(c->modules, sizeof(c->modules), "wspr,ft8");
    c->setup_done = true; // main() clears it when there is no settings file yet
    c->max_slices = 8;
    c->narrow_filter = true;
    c->light_display = true;
    c->mute_slices = true;
    snprintf(c->slice_agc, sizeof(c->slice_agc), "slow");
    c->dsp_off = true;
    c->scp = true;
    c->ftx = true;
    c->telnet_port = 0;
    c->n1mm_port = 12060;
    c->cluster_pan = 1;
    c->wspr_deep = true;
    c->ftx_depth = 3;
    c->spot_color = true;
    c->pan_zoom_khz = 3;
    c->iq_rate = 192000;
    c->iq_auto = true;
    c->remote_control = true;
    c->scus = 2;
    c->aprs_mhz = 144.390;
    snprintf(c->aprs_ant, sizeof(c->aprs_ant), "XVTR");
    snprintf(c->igate_server, sizeof(c->igate_server), "rotate.aprs2.net:14580");
    c->igate_beacon = true;
    snprintf(c->igate_comment, sizeof(c->igate_comment), "OctoSkim RX-only iGate");
}

static bool ant_name_ok(const char *v) {
    const size_t n = strlen(v);
    if (n == 0 || n > 7) return false;
    for (size_t i = 0; i < n; ++i)
        if (!isalnum((unsigned char) v[i]) && v[i] != '_') return false;
    return true;
}

const char *config_band_ant(const struct config *c, int i) {
    return (i < c->nants && c->ants[i][0]) ? c->ants[i] : c->antenna;
}

static int parse_ants(struct config *c, const char *v) {
    char a[MAX_FREQS][8] = {{0}};
    int n = 0;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", v);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ", ;", &save); t; t = strtok_r(NULL, ", ;", &save)) {
        if (n == MAX_FREQS || !ant_name_ok(t)) return -1;
        for (char *q = t; *q; ++q) *q = (char) toupper((unsigned char) *q);
        if (c->ant_list[0]) { // once the radio has reported its antennas, only accept those
            char l[80];
            snprintf(l, sizeof(l), ",%s,", c->ant_list);
            char k[12];
            snprintf(k, sizeof(k), ",%s,", t);
            if (!strstr(l, k)) return -1;
        }
        snprintf(a[n++], 8, "%s", t);
    }
    memcpy(c->ants, a, sizeof(a));
    c->nants = n;
    return 0;
}

static int parse_freqs(struct config *c, const char *v) {
    double f[MAX_FREQS];
    int n = 0;
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%s", v);
    char *save = NULL;
    for (char *t = strtok_r(tmp, ", ;", &save); t; t = strtok_r(NULL, ", ;", &save)) {
        char *end;
        const double x = strtod(t, &end);
        if (end == t || *end || x < 0.1 || x > 60.0 || n == MAX_FREQS) return -1; // HF + 6 m
        f[n++] = x;
    }
    memcpy(c->freqs, f, sizeof(double) * (size_t) n);
    c->nfreqs = n;
    return 0;
}

void config_default_path(char *out, size_t len) {
#ifdef _WIN32
    const char *appdata = getenv("APPDATA");
    snprintf(out, len, "%s\\OctoSkim\\octoskim.conf", appdata && appdata[0] ? appdata : ".");
    return;
#endif
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(out, len, "%s/octoskim/octoskim.conf", xdg);
    else snprintf(out, len, "%s/.config/octoskim/octoskim.conf", home ? home : ".");
}

/// OctoSkim was called FlexSkim up to 0.31.0. On the first start after the rename, copy the old settings folder's files
/// (settings, country file, SCP list, panadapter notes...) into the new one, so nothing has to be set up again. The old
/// folder is left as it was, so an older FlexSkim still finds its own settings. Sub-folders (saved slot audio) are not
/// copied. Returns 1 when settings were copied.
int config_migrate_old(const char *new_path) {
    FILE *t = fopen(new_path, "rb");
    if (t) { fclose(t); return 0; }
    char olddir[1024], newdir[1024];
#ifdef _WIN32
    const char *appdata = getenv("APPDATA");
    if (!appdata || !appdata[0]) return 0;
    snprintf(olddir, sizeof(olddir), "%s\\FlexSkim", appdata);
    snprintf(newdir, sizeof(newdir), "%s\\OctoSkim", appdata);
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) { snprintf(olddir, sizeof(olddir), "%s/flexskim", xdg); snprintf(newdir, sizeof(newdir), "%s/octoskim", xdg); }
    else { snprintf(olddir, sizeof(olddir), "%s/.config/flexskim", home ? home : "."); snprintf(newdir, sizeof(newdir), "%s/.config/octoskim", home ? home : "."); }
#endif
    // only for the default place: a --config path elsewhere is left alone
    const size_t nl = strlen(newdir);
    if (strncmp(new_path, newdir, nl) != 0 || (new_path[nl] != '/' && new_path[nl] != '\\')) return 0;
    char oldconf[1100];
    snprintf(oldconf, sizeof(oldconf), "%s%cflexskim.conf", olddir, OCTOSKIM_PATH_SEP);
    t = fopen(oldconf, "rb");
    if (!t) return 0;
    fclose(t);
    DIR *d = opendir(olddir);
    if (!d) return 0;
    make_dir(newdir);
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char src[1400], dst[1400];
        snprintf(src, sizeof(src), "%s%c%s", olddir, OCTOSKIM_PATH_SEP, e->d_name);
        struct stat st;
        if (stat(src, &st) || !S_ISREG(st.st_mode)) continue;
        const char *name = strcmp(e->d_name, "flexskim.conf") ? e->d_name : "octoskim.conf";
        snprintf(dst, sizeof(dst), "%s%c%s", newdir, OCTOSKIM_PATH_SEP, name);
        FILE *in = fopen(src, "rb");
        if (!in) continue;
        FILE *out = fopen(dst, "wb");
        if (!out) { fclose(in); continue; }
        char buf[65536];
        size_t k;
        while ((k = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, k, out);
        fclose(in);
        fclose(out);
        ++n;
    }
    closedir(d);
    fprintf(stderr, "[config] OctoSkim used to be called FlexSkim: copied %d file(s) of its settings from %s to %s\n", n, olddir, newdir);
    return 1;
}

static bool parse_bool(const char *v) {
    return strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 || strcasecmp(v, "on") == 0;
}

static int parse_int(const char *v, int lo, int hi, int *out) {
    char *end;
    errno = 0;
    const long x = strtol(v, &end, 10);
    if (errno || end == v || *end || x < lo || x > hi) return -1;
    *out = (int) x;
    return 0;
}

static bool plan_name_ok(const char *v);
static int parse_plan(struct config *c, int k, const char *v);
static int check_sched(const char *v);

static int copy_str(char *dst, size_t len, const char *v) {
    if (strlen(v) >= len) return -1;
    for (const char *p = v; *p; ++p)
        if ((unsigned char) *p < 0x20) return -1; // no control characters (they'd break the file format)
    snprintf(dst, len, "%s", v);
    return 0;
}

int config_set(struct config *c, const char *key, const char *v) {
    if (!strcmp(key, "host")) return copy_str(c->host, sizeof(c->host), v);
    if (!strcmp(key, "station")) return copy_str(c->station, sizeof(c->station), v);
    if (!strcmp(key, "slices")) {
        char tmp[16];
        size_t j = 0;
        for (const char *p = v; *p && j + 1 < sizeof(tmp); ++p)
            if (isalpha((unsigned char) *p)) tmp[j++] = (char) toupper((unsigned char) *p);
        tmp[j] = '\0';
        return copy_str(c->slices, sizeof(c->slices), tmp);
    }
    if (!strcmp(key, "first_dax")) return parse_int(v, 1, 8, &c->first_dax);
    if (!strcmp(key, "gain")) return parse_int(v, 0, 100, &c->gain);
    if (!strcmp(key, "udp_port")) return parse_int(v, 0, 65535, &c->udp_port);
    if (!strcmp(key, "decoders")) return parse_int(v, 1, 16, &c->decoders);
    if (!strcmp(key, "wspr_threads")) return parse_int(v, 0, 16, &c->wspr_threads);
    if (!strcmp(key, "call")) {
        if (copy_str(c->call, sizeof(c->call), v)) return -1;
        for (char *p = c->call; *p; ++p) *p = (char) toupper((unsigned char) *p);
        return 0;
    }
    if (!strcmp(key, "grid")) {
        const size_t n = strlen(v);
        if (n != 0 && n != 4 && n != 6) return -1;
        // Maidenhead: field A-R, square 0-9, optional subsquare a-x.
        for (size_t k = 0; k < n; ++k) {
            const char ch = (char) toupper((unsigned char) v[k]);
            const bool ok = k < 2 ? (ch >= 'A' && ch <= 'R') : k < 4 ? (ch >= '0' && ch <= '9') : (ch >= 'A' && ch <= 'X');
            if (!ok) return -1;
        }
        return copy_str(c->grid, sizeof(c->grid), v);
    }
    if (!strcmp(key, "upload")) return c->upload = parse_bool(v), 0;
    if (!strcmp(key, "upload_url")) return copy_str(c->upload_url, sizeof(c->upload_url), v);
    if (!strcmp(key, "http_port")) return parse_int(v, 0, 65535, &c->http_port);
    if (!strcmp(key, "autostart")) return c->autostart = parse_bool(v), 0;
    if (!strcmp(key, "manage_slices")) return c->manage_slices = parse_bool(v), 0;
    if (!strcmp(key, "freqs")) return parse_freqs(c, v);
    if (!strcmp(key, "ants")) return parse_ants(c, v);
    if (!strcmp(key, "ant_list")) return copy_str(c->ant_list, sizeof(c->ant_list), v);
    if (!strcmp(key, "scus")) return parse_int(v, 1, 4, &c->scus);
    if (!strcmp(key, "radio_model")) return copy_str(c->radio_model, sizeof(c->radio_model), v);
    if (!strcmp(key, "max_slices")) return parse_int(v, 1, 8, &c->max_slices);
    if (!strcmp(key, "stop_profile")) {
        for (const char *q = v; *q; ++q)
            if (*q == '"' || (unsigned char) *q < 0x20) return -1;
        return copy_str(c->stop_profile, sizeof(c->stop_profile), v);
    }
    if (!strcmp(key, "narrow_filter")) return c->narrow_filter = parse_bool(v), 0;
    if (!strcmp(key, "remote_control")) return c->remote_control = parse_bool(v), 0;
    if (!strcmp(key, "pw_salt")) return strspn(v, "0123456789abcdef") == strlen(v) ? copy_str(c->pw_salt, sizeof(c->pw_salt), v) : -1;
    if (!strcmp(key, "pw_hash")) return strspn(v, "0123456789abcdef") == strlen(v) ? copy_str(c->pw_hash, sizeof(c->pw_hash), v) : -1;
    if (!strcmp(key, "amp_mhz")) {
        const double f = atof(v);
        if (f < 0 || f > 60) return -1;
        return c->amp_mhz = f, 0;
    }
    if (!strcmp(key, "pan_zoom_khz")) {
        const int z = atoi(v);
        if (z < 0 || z > 200) return -1;
        return c->pan_zoom_khz = z, 0;
    }
    if (!strcmp(key, "scp")) return c->scp = parse_bool(v), 0;
    if (!strcmp(key, "adif_path")) return copy_str(c->adif_path, sizeof(c->adif_path), v);
    if (!strcmp(key, "lotw_path")) return copy_str(c->lotw_path, sizeof(c->lotw_path), v);
    if (!strcmp(key, "n1mm_port")) {
        const int pt = atoi(v);
        if (pt < 0 || pt > 65535) return -1;
        return c->n1mm_port = pt, 0;
    }
    if (!strcmp(key, "cluster")) {
        if (strlen(v) >= sizeof(c->cluster)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '.' && *q != ':' && *q != '-' && *q != ',') return -1;
        snprintf(c->cluster, sizeof(c->cluster), "%s", v);
        return 0;
    }
    if (!strcmp(key, "cluster_call")) {
        if (strlen(v) >= sizeof(c->cluster_call)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '/' && *q != '-') return -1;
        snprintf(c->cluster_call, sizeof(c->cluster_call), "%s", v);
        return 0;
    }
    if (!strcmp(key, "cluster_pan")) {
        const int m = atoi(v);
        if (m < 0 || m > 2) return -1;
        return c->cluster_pan = m, 0;
    }
    if (!strcmp(key, "spot_color")) return c->spot_color = parse_bool(v), 0;
    if (!strcmp(key, "log_detail")) return c->log_detail = parse_bool(v), 0;
    if (!strcmp(key, "wspr_deep")) return c->wspr_deep = parse_bool(v), 0;
    if (!strcmp(key, "ftx_depth")) {
        const int d = atoi(v);
        if (d < 1 || d > 3) return -1;
        return c->ftx_depth = d, 0;
    }
    if (!strcmp(key, "lf630") || !strcmp(key, "lf2200")) {
        bool w;
        int a, b;
        if (config_lf_parse(v, &w, &a, &b) != 0) return -1;
        char *dst = !strcmp(key, "lf630") ? c->lf630 : c->lf2200;
        snprintf(dst, 24, "%s", v);
        return 0;
    }
    if (!strcmp(key, "wspr60")) {
        if (v[0] && fabs(atof(v) - WSPR60_EU) > 0.0002 && fabs(atof(v) - WSPR60_NA) > 0.0002) return -1;
        snprintf(c->wspr60, sizeof(c->wspr60), "%s", v[0] ? (fabs(atof(v) - WSPR60_EU) < 0.0002 ? "5.2872" : "5.3647") : "");
        return 0;
    }
    if (!strcmp(key, "save_wspr")) return snprintf(c->save_wspr, sizeof(c->save_wspr), "%s", v), 0;
    if (!strcmp(key, "ftx")) return c->ftx = parse_bool(v), 0;
    if (!strcmp(key, "psk")) return c->psk = parse_bool(v), 0;
    if (!strcmp(key, "telnet_port")) {
        const int pt = atoi(v);
        if (pt < 0 || pt > 65535) return -1;
        return c->telnet_port = pt, 0;
    }
    if (!strcmp(key, "wsjtx_udp")) {
        if (strlen(v) >= sizeof(c->wsjtx_udp)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '.' && *q != ':' && *q != '-') return -1;
        snprintf(c->wsjtx_udp, sizeof(c->wsjtx_udp), "%s", v);
        return 0;
    }
    if (!strcmp(key, "light_display")) return c->light_display = parse_bool(v), 0;
    if (!strcmp(key, "mute_slices")) return c->mute_slices = parse_bool(v), 0;
    if (!strcmp(key, "slice_agc")) {
        if (strcmp(v, "slow") && strcmp(v, "off") && strcmp(v, "radio") && strcmp(v, "med") && strcmp(v, "fast")) return -1;
        return snprintf(c->slice_agc, sizeof(c->slice_agc), "%s", v), 0;
    }
    if (!strcmp(key, "dsp_off")) return c->dsp_off = parse_bool(v), 0;
    if (!strcmp(key, "aprs")) return c->aprs = parse_bool(v), 0;
    if (!strcmp(key, "aprs_mhz")) {
        const double f = atof(v);
        if (f < 50.0 || f > 450.0) return -1;
        return c->aprs_mhz = f, 0;
    }
    if (!strcmp(key, "aprs_hf")) {
        const double f = atof(v);
        if (f != 0.0 && (f < 1.8 || f > 30.0)) return -1;
        return c->aprs_hf = f, 0;
    }
    if (!strcmp(key, "aprs_ant")) {
        if (!ant_name_ok(v)) return -1;
        return snprintf(c->aprs_ant, sizeof(c->aprs_ant), "%s", v), 0;
    }
    if (!strcmp(key, "igate")) return c->igate = parse_bool(v), 0;
    if (!strcmp(key, "igate_beacon")) return c->igate_beacon = parse_bool(v), 0;
    if (!strcmp(key, "igate_call")) { // CALL or CALL-SSID, letters/digits
        if (strlen(v) >= sizeof(c->igate_call)) return -1;
        int dash = 0;
        for (const char *q = v; *q; ++q) {
            if (*q == '-') { if (dash++ || q == v || !q[1]) return -1; continue; }
            if (!isalnum((unsigned char) *q)) return -1;
        }
        snprintf(c->igate_call, sizeof(c->igate_call), "%s", v);
        for (char *q = c->igate_call; *q; ++q) *q = (char) toupper((unsigned char) *q);
        return 0;
    }
    if (!strcmp(key, "igate_server")) {
        if (strlen(v) >= sizeof(c->igate_server)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '.' && *q != ':' && *q != '-') return -1;
        return snprintf(c->igate_server, sizeof(c->igate_server), "%s", v), 0;
    }
    if (!strcmp(key, "ag")) return c->ag = parse_bool(v), 0;
    if (!strcmp(key, "ag_host")) {
        if (strlen(v) >= sizeof(c->ag_host)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '.' && *q != ':' && *q != '-') return -1;
        return snprintf(c->ag_host, sizeof(c->ag_host), "%s", v), 0;
    }
    if (!strcmp(key, "ant_info")) {
        if (strlen(v) >= sizeof(c->ant_info)) return -1;
        for (const char *q = v; *q; ++q)
            if ((unsigned char) *q < 32 || *q == '"' || *q == '\\' || *q == '<' || *q == '>') return -1;
        return snprintf(c->ant_info, sizeof(c->ant_info), "%s", v), 0;
    }
    if (!strcmp(key, "ag_map")) {
        if (strlen(v) >= sizeof(c->ag_map)) return -1;
        for (const char *q = v; *q; ++q)
            if (!isalnum((unsigned char) *q) && *q != '=' && *q != ',') return -1;
        return snprintf(c->ag_map, sizeof(c->ag_map), "%s", v), 0;
    }
    if (!strcmp(key, "position")) {
        double la, lo;
        if (strlen(v) >= sizeof(c->position) || (v[0] && parse_latlon(v, &la, &lo) != 0)) return -1;
        for (const char *q = v; *q; ++q)
            if ((unsigned char) *q < 32 || *q == '\n') return -1;
        return snprintf(c->position, sizeof(c->position), "%s", v), 0;
    }
    if (!strcmp(key, "igate_comment")) {
        if (strlen(v) >= sizeof(c->igate_comment)) return -1;
        for (const char *q = v; *q; ++q)
            if ((unsigned char) *q < 32 || (unsigned char) *q > 126 || *q == '|' || *q == '~') return -1;
        if (!strcmp(v, "FlexSkim RX-only iGate")) v = "OctoSkim RX-only iGate"; // old default, renamed in 0.32.0
        return snprintf(c->igate_comment, sizeof(c->igate_comment), "%s", v), 0;
    }
    if (!strcmp(key, "wnb")) return c->wnb = parse_bool(v), 0;
    if (!strcmp(key, "rfgain")) { // "ANT1:10,RX_B:0": antenna names are letters, digits and _; gain -40..60 dB
        if (strlen(v) >= sizeof(c->rfgain)) return -1;
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%s", v);
        for (char *sv = NULL, *t = strtok_r(tmp, ",", &sv); t; t = strtok_r(NULL, ",", &sv)) {
            char *colon = strchr(t, ':');
            if (!colon || colon == t || colon - t > 8) return -1;
            for (char *q = t; q < colon; ++q) if (!isalnum((unsigned char) *q) && *q != '_') return -1;
            char *end;
            const long gdb = strtol(colon + 1, &end, 10);
            if (end == colon + 1 || *end || gdb < -40 || gdb > 60) return -1;
        }
        return snprintf(c->rfgain, sizeof(c->rfgain), "%s", v), 0;
    }
    if (!strcmp(key, "cw_bands")) {
        // Comma-separated band names (meters) that iq_band_centre() knows; at most 4 (the radio's DAX IQ channels).
        // A band can name its antenna, "20/ANT2", and appear twice on two antennas, side by side (0.37.0).
        char tmp[96], out[sizeof(c->cw_bands)] = "";
        if (strlen(v) >= sizeof(tmp)) return -1;
        snprintf(tmp, sizeof(tmp), "%s", v);
        int n = 0;
        for (char *save = NULL, *t = strtok_r(tmp, ", ", &save); t; t = strtok_r(NULL, ", ", &save)) {
            char *sl = strchr(t, '/');
            if (sl) {
                *sl = '\0';
                if (!ant_name_ok(sl + 1)) return -1;
                for (char *q = sl + 1; *q; ++q) *q = (char) toupper((unsigned char) *q);
            }
            if (iq_band_centre(t) <= 0 || !strcmp(t, "60") || !strcmp(t, "60m") || ++n > 4) return -1; // 60 m: IQ for digital modes only
            const size_t l = strlen(out);
            snprintf(out + l, sizeof(out) - l, "%s%s%s%s", l ? "," : "", t, sl ? "/" : "", sl ? sl + 1 : "");
        }
        return copy_str(c->cw_bands, sizeof(c->cw_bands), out);
    }
    if (!strcmp(key, "iq_auto")) return c->iq_auto = parse_bool(v), 0;
    if (!strcmp(key, "iq_rate")) {
        const int r = atoi(v);
        if (r != 24000 && r != 48000 && r != 96000 && r != 192000) return -1;
        return c->iq_rate = r, 0;
    }
    if (!strcmp(key, "standalone")) return c->standalone = parse_bool(v), 0;
    if (!strcmp(key, "gui_client_id")) {
        for (const char *q = v; *q; ++q)
            if (!isxdigit((unsigned char) *q) && *q != '-') return -1;
        return copy_str(c->gui_client_id, sizeof(c->gui_client_id), v);
    }
    if (!strcmp(key, "modules_ver")) return 0; // read by config_load
    if (!strcmp(key, "modules")) {
        // keep only known names, in a tidy comma list
        char buf[160], out[128] = "";
        snprintf(buf, sizeof(buf), "%s", v);
        for (char *save = NULL, *t = strtok_r(buf, " ,", &save); t; t = strtok_r(NULL, " ,", &save)) {
            char pat[16];
            snprintf(pat, sizeof(pat), ",%s,", t);
            if (strlen(t) > 8 || !strstr("," CONFIG_MODULES ",", pat) || strstr(out, t)) continue;
            snprintf(out + strlen(out), sizeof(out) - strlen(out), "%s%s", out[0] ? "," : "", t);
        }
        snprintf(c->modules, sizeof(c->modules), "%s", out);
        return 0;
    }
    if (!strcmp(key, "setup_done")) {
        c->setup_done = parse_bool(v);
        return 0;
    }
    if (!strcmp(key, "multiflex")) {
        c->multiflex = parse_bool(v);
        return 0;
    }
    if (!strcmp(key, "keep_slice")) { // letters of the slices kept for the operator, e.g. "AB" ("" / "none" = none)
        char out[sizeof(c->keep_slice)] = "";
        size_t n = 0;
        if (strcasecmp(v, "none") != 0)
            for (const char *q = v; *q; ++q) {
                if (*q == ',' || *q == ' ') continue;
                const char l = (char) toupper((unsigned char) *q);
                if (l < 'A' || l > 'H') return -1;
                if (!strchr(out, l) && n + 1 < sizeof(out)) out[n++] = l, out[n] = '\0';
            }
        // keep them in A..H order
        size_t m = 0;
        for (char l = 'A'; l <= 'H'; ++l)
            if (strchr(out, l)) c->keep_slice[m++] = l;
        c->keep_slice[m] = '\0';
        return 0;
    }
    if (!strncmp(key, "plan", 4) && isdigit((unsigned char) key[4]) && key[4] != '0' &&
        (!key[5] || (isdigit((unsigned char) key[5]) && !key[6]))) {
        const int k = atoi(key + 4) - 1;
        if (k < 0 || k >= MAX_PLANS) return -1;
        if (parse_plan(c, k, v)) return -1;
        // keep the list packed: count = last used slot
        c->nplans = 0;
        for (int i = 0; i < MAX_PLANS; ++i)
            if (c->plans[i].name[0]) c->nplans = i + 1;
        return 0;
    }
    if (!strcmp(key, "sched_on")) return c->sched_on = parse_bool(v), 0;
    if (!strcmp(key, "sched")) {
        if (check_sched(v)) return -1;
        return copy_str(c->sched, sizeof(c->sched), v);
    }
    if (!strcmp(key, "sched_plan")) {
        if (v[0] && !plan_name_ok(v)) return -1;
        return copy_str(c->sched_plan, sizeof(c->sched_plan), v);
    }
    if (!strcmp(key, "antenna")) {
        if (!ant_name_ok(v)) return -1;
        snprintf(c->antenna, sizeof(c->antenna), "%s", v);
        for (char *q = c->antenna; *q; ++q) *q = (char) toupper((unsigned char) *q);
        return 0;
    }
    return -1;
}

static bool plan_name_ok(const char *v) {
    const size_t n = strlen(v);
    if (n == 0 || n >= 24) return false;
    for (size_t i = 0; i < n; ++i)
        if (!isalnum((unsigned char) v[i]) && !strchr(" -_.'/", v[i])) return false;
    return true;
}

void config_plan_text(const struct plan *p, char *out, size_t len) {
    size_t o = (size_t) snprintf(out, len, "%s|", p->name);
    for (int i = 0; i < p->nfreqs && o < len; ++i) o += (size_t) snprintf(out + o, len - o, "%s%.6f", i ? "," : "", p->freqs[i]);
    if (o < len) o += (size_t) snprintf(out + o, len - o, "|");
    for (int i = 0; i < p->nants && o < len; ++i) o += (size_t) snprintf(out + o, len - o, "%s%s", i ? "," : "", p->ants[i]);
    if (o < len) o += (size_t) snprintf(out + o, len - o, "|%s|%d", p->cw_bands, p->iq_rate);
    if (p->has_lf && o < len) snprintf(out + o, len - o, "|%s|%s", p->lf630, p->lf2200);
}

/// "Name|freqs|ants|cw_bands|iq_rate" (empty = no plan). Checked with the same rules as the settings themselves.
static int parse_plan(struct config *c, int k, const char *v) {
    if (!v[0]) {
        memset(&c->plans[k], 0, sizeof(c->plans[k]));
        return 0;
    }
    char tmp[512];
    if (strlen(v) >= sizeof(tmp)) return -1;
    snprintf(tmp, sizeof(tmp), "%s", v);
    char *f[7] = {0};
    int n = 0;
    for (char *q = tmp; n < 7;) {
        f[n++] = q;
        char *bar = strchr(q, '|');
        if (!bar) break;
        *bar = '\0';
        q = bar + 1;
    }
    if (n < 2 || !plan_name_ok(f[0])) return -1;
    struct config t = *c; // borrow the checks of freqs=, ants=, cw_bands=, iq_rate=
    if (parse_freqs(&t, f[1])) return -1;
    t.nants = 0;
    if (n > 2 && f[2][0] && parse_ants(&t, f[2])) return -1;
    t.cw_bands[0] = '\0';
    if (n > 3 && f[3][0] && config_set(&t, "cw_bands", f[3])) return -1;
    if (t.nfreqs == 0 && !t.cw_bands[0]) return -1; // a plan needs a band: a slice or a CW stream (CW only: 0.28.0)
    t.iq_rate = c->iq_rate ? c->iq_rate : 96000;
    if (n > 4 && f[4][0] && config_set(&t, "iq_rate", f[4])) return -1;
    const bool has_lf = n > 6; // 630 m / 2200 m modes of its own (0.28.1)
    if (has_lf && (config_set(&t, "lf630", f[5]) || config_set(&t, "lf2200", f[6]))) return -1;
    struct plan *p = &c->plans[k];
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", f[0]);
    p->nfreqs = t.nfreqs;
    memcpy(p->freqs, t.freqs, sizeof(p->freqs));
    p->nants = t.nants;
    memcpy(p->ants, t.ants, sizeof(p->ants));
    snprintf(p->cw_bands, sizeof(p->cw_bands), "%s", t.cw_bands);
    p->iq_rate = t.iq_rate;
    p->has_lf = has_lf;
    if (has_lf) {
        snprintf(p->lf630, sizeof(p->lf630), "%s", t.lf630);
        snprintf(p->lf2200, sizeof(p->lf2200), "%s", t.lf2200);
    }
    return 0;
}

/// "06:00>Day,sunset-60>Night|Night 2|6": up to MAX_SCHED time slots, each a UTC time or sunrise/sunset with a minute
/// offset, then a band set (plan), or two band sets and the minutes after which they take turns (0.37.0: 2-60, even, so
/// every swap falls between two WSPR slots).
/// An amp band in a time slot: a band name such as "160", "40", "6" (metres).
static bool band_amp_ok(const char *b) {
    static const char *ok[] = { "160", "80", "60", "40", "30", "20", "17", "15", "12", "10", "6" };
    for (size_t i = 0; i < sizeof(ok) / sizeof(*ok); ++i) if (!strcmp(b, ok[i])) return true;
    return false;
}

static int check_sched(const char *v) {
    char tmp[sizeof(((struct config *) 0)->sched)];
    if (strlen(v) >= sizeof(tmp)) return -1;
    snprintf(tmp, sizeof(tmp), "%s", v);
    int n = 0;
    for (char *save = NULL, *e = strtok_r(tmp, ",", &save); e; e = strtok_r(NULL, ",", &save)) {
        char *gt = strchr(e, '>');
        if (!gt || ++n > MAX_SCHED) return -1;
        *gt = '\0';
        if (*e == '!') ++e; // a time slot switched off (0.37.0): kept, never runs
        char *p1 = gt + 1, *p2 = strchr(p1, '|');
        if (p2) {
            *p2++ = '\0';
            char *mins = strchr(p2, '|');
            if (!mins) return -1;
            *mins++ = '\0';
            char *amp = strchr(mins, '|'); // 0.38.0: "when>P1|P2|N|amp band", or "when>P1|||40" with no swap
            if (amp) {
                *amp++ = '\0';
                if (*amp && !band_amp_ok(amp)) return -1;
            }
            if (*p2 || *mins || !amp) {
                char *end;
                const long m = strtol(mins, &end, 10);
                if (*end || m < 2 || m > 60 || m % 2 || !plan_name_ok(p2) || !strcmp(p1, p2)) return -1;
            }
        }
        if (!plan_name_ok(p1)) return -1;
        int hh, mm, off;
        char sign;
        if (sscanf(e, "%d:%d", &hh, &mm) == 2 && hh >= 0 && hh < 24 && mm >= 0 && mm < 60 && strlen(e) <= 5) continue;
        const char *rest = !strncmp(e, "sunrise", 7) ? e + 7 : !strncmp(e, "sunset", 6) ? e + 6 : NULL;
        if (!rest) return -1;
        if (!*rest) continue;
        if (sscanf(rest, "%c%d", &sign, &off) != 2 || (sign != '+' && sign != '-') || off < 0 || off > 720) return -1;
    }
    return 0;
}

int config_load(struct config *c, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[1024];
    bool had_wspr60 = false, had_modules = false, had_modules38 = false;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (isspace((unsigned char) *p)) p++;
        if (*p == '#' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p, *val = eq + 1;
        for (char *e = key + strlen(key); e > key && isspace((unsigned char) e[-1]); --e) e[-1] = '\0';
        while (isspace((unsigned char) *val)) val++;
        for (char *e = val + strlen(val); e > val && isspace((unsigned char) e[-1]); --e) e[-1] = '\0';
        if (config_set(c, key, val) != 0) fprintf(stderr, "[config] ignoring bad setting %s=%s\n", key, val);
        if (!strcmp(key, "wspr60")) had_wspr60 = true;
        if (!strcmp(key, "modules")) had_modules = true;
        if (!strcmp(key, "modules_ver") && atoi(val) >= 38) had_modules38 = true;
    }
    fclose(f);
    // Settings from before 0.35.0: switch on every module this setup already uses, so nothing disappears on upgrade.
    if (!had_modules) {
        char m[96] = "wspr,ft8";
        bool fst = strchr(c->lf630, 'F') || strchr(c->lf2200, 'F');
        bool sched = c->sched_on || c->nplans > 0;
        for (int k = 0; k < c->nplans; ++k) fst = fst || strchr(c->plans[k].lf630, 'F') || strchr(c->plans[k].lf2200, 'F');
        if (fst) strcat(m, ",fst4");
        if (c->cw_bands[0]) strcat(m, ",cw");
        if (c->aprs || c->aprs_hf > 0) strcat(m, ",aprs");
        if (c->cluster[0] || c->adif_path[0] || c->lotw_path[0] || c->n1mm_port) strcat(m, ",spots");
        if (sched) strcat(m, ",sched");
        if (c->ag) strcat(m, ",ag");
        snprintf(c->modules, sizeof(c->modules), "%s", m);
    }
    // 0.38.0: "Amplifier band data follows" became the Amplifier module; keep it working for setups that use it.
    // Only once: files saved by 0.38.0 or later carry modules_ver=38, so the module can be switched off.
    if (!had_modules38 && c->amp_mhz > 0 && !config_module_on(c, "amp") && strlen(c->modules) + 4 < sizeof(c->modules))
        strcat(c->modules, c->modules[0] ? ",amp" : "amp");
    // Before 0.25.0 the 60m WSPR chip was always 5.2872 (Europe). Files from then get the dial for their grid.
    if (!had_wspr60) config_move_60m(c, WSPR60_EU, config_wspr60(c));
    return 0;
}

bool config_module_on(const struct config *c, const char *m) {
    const size_t n = strlen(m);
    for (const char *p = c->modules; (p = strstr(p, m)) != NULL; p += n)
        if ((p == c->modules || p[-1] == ',') && (p[n] == ',' || !p[n])) return true;
    return false;
}

int config_lf_parse(const char *v, bool *wspr, int *fst4, int *fst4w) {
    *wspr = false, *fst4 = 0, *fst4w = 0;
    if (!v || !v[0]) { *wspr = true; return 0; } // not set: WSPR only, as before 0.26
    char buf[64];
    snprintf(buf, sizeof(buf), "%s", v);
    for (char *save = NULL, *t = strtok_r(buf, " ,+", &save); t; t = strtok_r(NULL, " ,+", &save)) {
        if (!strcmp(t, "W")) *wspr = true;
        else if (!strncmp(t, "FW", 2)) {
            const int p = atoi(t + 2);
            if (p != 120 && p != 300 && p != 900 && p != 1800) return -1;
            *fst4w = p;
        } else if (t[0] == 'F') {
            const int p = atoi(t + 1);
            if (p != 60 && p != 120 && p != 300) return -1;
            *fst4 = p;
        } else if (strcmp(t, "-")) return -1; // "-" = nothing ticked
    }
    return 0;
}

double config_wspr60(const struct config *c) {
    if (c->wspr60[0]) return atof(c->wspr60);
    // Maidenhead field letter: A-I = 180W-0. North and South America are fields A-H west of 20W (G/H reach 20W..40W).
    const char f = (char) toupper((unsigned char) c->grid[0]);
    return f >= 'A' && f <= 'H' ? WSPR60_NA : WSPR60_EU;
}

void config_move_60m(struct config *c, double from, double to) {
    if (fabs(from - to) < 0.0002) return;
    for (int i = 0; i < c->nfreqs; ++i)
        if (fabs(c->freqs[i] - from) < 0.0002) c->freqs[i] = to;
    for (int p = 0; p < c->nplans; ++p)
        for (int i = 0; i < c->plans[p].nfreqs; ++i)
            if (fabs(c->plans[p].freqs[i] - from) < 0.0002) c->plans[p].freqs[i] = to;
}

static void mkdirs_for(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; ++p)
        if (*p == '/' || *p == '\\') {
            const char c = *p;
            *p = '\0';
            make_dir(tmp);
            *p = c;
        }
}

int config_save(const struct config *c, const char *path) {
    mkdirs_for(path);
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "# OctoSkim settings. Edited by the web page; you can also edit this file by hand.\n");
    fprintf(f, "host=%s\nstation=%s\nslices=%s\nfirst_dax=%d\ngain=%d\nudp_port=%d\nwspr_threads=%d\n", c->host,
            c->station, c->slices, c->first_dax, c->gain, c->udp_port, c->wspr_threads);
    fprintf(f, "call=%s\ngrid=%s\nupload=%d\nupload_url=%s\nhttp_port=%d\nautostart=%d\n", c->call, c->grid,
            c->upload, c->upload_url, c->http_port, c->autostart);
    fprintf(f, "radio_model=%s\nmax_slices=%d\nscus=%d\nant_list=%s\nants=", c->radio_model, c->max_slices, c->scus,
            c->ant_list);
    for (int i = 0; i < c->nants; ++i) fprintf(f, "%s%s", i ? "," : "", c->ants[i][0] ? c->ants[i] : c->antenna);
    fprintf(f, "\n");
    fprintf(f, "stop_profile=%s\n", c->stop_profile);
    fprintf(f, "narrow_filter=%d\n", c->narrow_filter);
    fprintf(f, "light_display=%d\n", c->light_display);
    fprintf(f, "mute_slices=%d\nslice_agc=%s\ndsp_off=%d\nwnb=%d\nrfgain=%s\n", c->mute_slices, c->slice_agc, c->dsp_off, c->wnb, c->rfgain);
    fprintf(f, "scp=%d\n", c->scp);
    fprintf(f, "adif_path=%s\nlotw_path=%s\nn1mm_port=%d\n", c->adif_path, c->lotw_path, c->n1mm_port);
    fprintf(f, "cluster=%s\ncluster_call=%s\ncluster_pan=%d\nspot_color=%d\n", c->cluster, c->cluster_call,
            c->cluster_pan, c->spot_color);
    fprintf(f, "log_detail=%d\n", c->log_detail);
    fprintf(f, "save_wspr=%s\n", c->save_wspr);
    fprintf(f, "aprs_hf=%.4f\n", c->aprs_hf);
    fprintf(f, "aprs=%d\naprs_mhz=%.4f\naprs_ant=%s\nigate=%d\nigate_call=%s\nigate_server=%s\nigate_beacon=%d\nigate_comment=%s\nposition=%s\n",
            c->aprs, c->aprs_mhz, c->aprs_ant, c->igate, c->igate_call, c->igate_server, c->igate_beacon, c->igate_comment,
            c->position);
    fprintf(f, "ag=%d\nag_host=%s\nag_map=%s\n", c->ag, c->ag_host, c->ag_map);
    fprintf(f, "ant_info=%s\n", c->ant_info);
    fprintf(f, "wspr_deep=%d\nwspr60=%s\nlf630=%s\nlf2200=%s\n", c->wspr_deep, c->wspr60, c->lf630, c->lf2200);
    fprintf(f, "ftx=%d\nftx_depth=%d\n", c->ftx, c->ftx_depth);
    fprintf(f, "psk=%d\ntelnet_port=%d\nwsjtx_udp=%s\n", c->psk, c->telnet_port, c->wsjtx_udp);
    fprintf(f, "pan_zoom_khz=%d\n", c->pan_zoom_khz);
    fprintf(f, "cw_bands=%s\niq_rate=%d\niq_auto=%d\n", c->cw_bands, c->iq_rate, c->iq_auto);
    fprintf(f, "amp_mhz=%.6f\n", c->amp_mhz);
    fprintf(f, "remote_control=%d\npw_salt=%s\npw_hash=%s\n", c->remote_control, c->pw_salt, c->pw_hash);
    fprintf(f, "standalone=%d\ngui_client_id=%s\n", c->standalone, c->gui_client_id);
    fprintf(f, "multiflex=%d\n", c->multiflex);
    fprintf(f, "modules=%s\nmodules_ver=38\nsetup_done=%d\n", c->modules, c->setup_done);
    fprintf(f, "manage_slices=%d\nantenna=%s\nkeep_slice=%s\nfreqs=", c->manage_slices, c->antenna,
            c->keep_slice[0] ? c->keep_slice : "none");
    for (int i = 0; i < c->nfreqs; ++i) fprintf(f, "%s%.6f", i ? "," : "", c->freqs[i]);
    fprintf(f, "\n");
    for (int i = 0; i < c->nplans; ++i) {
        char pt[512] = "";
        if (c->plans[i].name[0]) config_plan_text(&c->plans[i], pt, sizeof(pt));
        fprintf(f, "plan%d=%s\n", i + 1, pt);
    }
    fprintf(f, "sched_on=%d\nsched=%s\nsched_plan=%s\n", c->sched_on, c->sched, c->sched_plan);
    if (fclose(f) != 0) return -1;
#ifdef _WIN32
    return MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) ? 0 : -1; // rename() won't replace a file on Windows
#else
    return rename(tmp, path);
#endif
}

int config_to_json(const struct config *c, char *out, size_t len) {
    struct jbuf j;
    jbuf_init(&j, out, len);
    jbuf_raw(&j, "{");
    jbuf_kv_str(&j, "host", c->host);
    jbuf_kv_str(&j, "station", c->station);
    jbuf_kv_str(&j, "slices", c->slices);
    jbuf_kv_int(&j, "first_dax", c->first_dax);
    jbuf_kv_int(&j, "gain", c->gain);
    jbuf_kv_int(&j, "udp_port", c->udp_port);
    jbuf_kv_int(&j, "wspr_threads", c->wspr_threads);
    jbuf_kv_str(&j, "call", c->call);
    jbuf_kv_str(&j, "grid", c->grid);
    jbuf_kv_bool(&j, "upload", c->upload);
    jbuf_kv_str(&j, "upload_url", c->upload_url);
    jbuf_kv_int(&j, "http_port", c->http_port);
    jbuf_kv_bool(&j, "autostart", c->autostart);
    jbuf_kv_bool(&j, "manage_slices", c->manage_slices);
    jbuf_kv_str(&j, "antenna", c->antenna);
    jbuf_kv_str(&j, "keep_slice", c->keep_slice);
    jbuf_kv_bool(&j, "multiflex", c->multiflex);
    jbuf_kv_str(&j, "modules", c->modules);
    jbuf_kv_bool(&j, "setup_done", c->setup_done);
    jbuf_kv_bool(&j, "standalone", c->standalone);
    jbuf_kv_bool(&j, "narrow_filter", c->narrow_filter);
    jbuf_kv_bool(&j, "light_display", c->light_display);
    jbuf_kv_bool(&j, "mute_slices", c->mute_slices);
    jbuf_kv_str(&j, "slice_agc", c->slice_agc);
    jbuf_kv_bool(&j, "dsp_off", c->dsp_off);
    jbuf_kv_bool(&j, "wnb", c->wnb);
    jbuf_kv_str(&j, "rfgain", c->rfgain);
    jbuf_kv_bool(&j, "aprs", c->aprs);
    jbuf_kv_num(&j, "aprs_mhz", c->aprs_mhz, 4);
    jbuf_kv_str(&j, "aprs_ant", c->aprs_ant);
    jbuf_kv_num(&j, "aprs_hf", c->aprs_hf, 4);
    jbuf_kv_bool(&j, "igate", c->igate);
    jbuf_kv_str(&j, "igate_call", c->igate_call);
    jbuf_kv_str(&j, "igate_server", c->igate_server);
    jbuf_kv_bool(&j, "igate_beacon", c->igate_beacon);
    jbuf_kv_str(&j, "igate_comment", c->igate_comment);
    jbuf_kv_str(&j, "position", c->position);
    jbuf_kv_bool(&j, "ag", c->ag);
    jbuf_kv_str(&j, "ag_host", c->ag_host);
    jbuf_kv_str(&j, "ag_map", c->ag_map);
    jbuf_kv_str(&j, "ant_info", c->ant_info);
    jbuf_kv_bool(&j, "scp", c->scp);
    jbuf_kv_str(&j, "adif_path", c->adif_path);
    jbuf_kv_str(&j, "lotw_path", c->lotw_path);
    jbuf_kv_int(&j, "n1mm_port", c->n1mm_port);
    jbuf_kv_str(&j, "cluster", c->cluster);
    jbuf_kv_str(&j, "cluster_call", c->cluster_call);
    jbuf_kv_int(&j, "cluster_pan", c->cluster_pan);
    jbuf_kv_bool(&j, "spot_color", c->spot_color);
    jbuf_kv_bool(&j, "log_detail", c->log_detail);
    jbuf_kv_str(&j, "save_wspr", c->save_wspr);
    jbuf_kv_bool(&j, "wspr_deep", c->wspr_deep);
    jbuf_kv_int(&j, "ftx_depth", c->ftx_depth);
    jbuf_kv_str(&j, "wspr60", c->wspr60);
    jbuf_kv_str(&j, "lf630", c->lf630);
    jbuf_kv_str(&j, "lf2200", c->lf2200);
    jbuf_kv_num(&j, "wspr60_mhz", config_wspr60(c), 4);
    jbuf_kv_bool(&j, "ftx", c->ftx);
    jbuf_kv_bool(&j, "psk", c->psk);
    jbuf_kv_int(&j, "telnet_port", c->telnet_port);
    jbuf_kv_str(&j, "wsjtx_udp", c->wsjtx_udp);
    jbuf_kv_int(&j, "pan_zoom_khz", c->pan_zoom_khz);
    jbuf_kv_str(&j, "cw_bands", c->cw_bands);
    jbuf_kv_int(&j, "iq_rate", c->iq_rate);
    jbuf_kv_bool(&j, "iq_auto", c->iq_auto);
    jbuf_kv_num(&j, "amp_mhz", c->amp_mhz, 6);
    jbuf_kv_bool(&j, "remote_control", c->remote_control);
    jbuf_kv_bool(&j, "password_set", c->pw_hash[0] != 0); // never the hash itself
    jbuf_kv_str(&j, "stop_profile", c->stop_profile);
    jbuf_kv_str(&j, "radio_model", c->radio_model);
    jbuf_kv_int(&j, "max_slices", c->max_slices);
    jbuf_kv_int(&j, "scus", c->scus);
    jbuf_kv_str(&j, "ant_list", c->ant_list);
    jbuf_key(&j, "ants");
    jbuf_raw(&j, "[");
    for (int i = 0; i < c->nants; ++i) {
        jbuf_raw(&j, i ? ",\"" : "\"");
        jbuf_raw(&j, c->ants[i]);
        jbuf_raw(&j, "\"");
    }
    jbuf_raw(&j, "]");
    jbuf_key(&j, "plans");
    jbuf_raw(&j, "[");
    for (int i = 0; i < c->nplans; ++i) {
        char pt[512] = "";
        if (c->plans[i].name[0]) config_plan_text(&c->plans[i], pt, sizeof(pt));
        jbuf_item_begin(&j);
        jbuf_kv_str(&j, "text", pt);
        jbuf_item_end(&j);
    }
    jbuf_raw(&j, "]");
    jbuf_kv_bool(&j, "sched_on", c->sched_on);
    jbuf_kv_str(&j, "sched", c->sched);
    jbuf_kv_str(&j, "sched_plan", c->sched_plan);
    jbuf_key(&j, "freqs");
    jbuf_raw(&j, "[");
    for (int i = 0; i < c->nfreqs; ++i) {
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "%s%.6f", i ? "," : "", c->freqs[i]);
        jbuf_raw(&j, tmp);
    }
    jbuf_raw(&j, "]");
    jbuf_raw(&j, "}");
    return jbuf_done(&j);
}
