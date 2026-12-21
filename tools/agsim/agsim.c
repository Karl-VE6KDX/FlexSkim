// agsim: a small 4O3A Antenna Genius 8x2 simulator for trying OctoSkim's Antenna Genius control without one.
// It speaks the subset of the AG TCP/IP API that OctoSkim uses (TCP 9007, UDP 9007 discovery broadcast).
//
//   agsim                 listen on TCP 9007, send discovery broadcasts, use the built-in antennas
//   agsim antennas.txt    use your own antennas (see README.md)
//
// While it runs, type:  tx 1 / tx 2 (toggle transmit on port A / B), src 1 FLEX (set a port's band source),
//                       show, quit
//
// Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code. GPL-3.0.
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#define BADSOCK INVALID_SOCKET
static void sleep_ms(int ms) { Sleep((DWORD) ms); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define CLOSESOCK close
#define BADSOCK (-1)
static void sleep_ms(int ms) { usleep((useconds_t) ms * 1000); }
#endif

#define AG_PORT 9007
#define MAX_CLIENTS 8
#define MAX_ANTS 16

struct band { int id; const char *name; double lo, hi; };
static const struct band BANDS[] = {
    {0, "None", 0, 0},          {1, "160m", 1.8, 2.0},     {2, "80m", 3.5, 4.0},      {3, "60m", 5.25, 5.45},
    {4, "40m", 7.0, 7.3},       {5, "30m", 10.1, 10.15},   {6, "20m", 14.0, 14.35},   {7, "17m", 18.068, 18.168},
    {8, "15m", 21.0, 21.45},    {9, "12m", 24.89, 24.99},  {10, "10m", 28.0, 29.7},   {11, "6m", 50.0, 54.0},
    {12, "2200m", 0.1357, 0.1378}, {13, "630m", 0.472, 0.479},
};
#define NBANDS ((int) (sizeof(BANDS) / sizeof(BANDS[0])))

struct ant { char name[32]; unsigned rx, tx; };
static struct ant ants[MAX_ANTS];
static int nants;

struct port { int autom, band, rxant, txant, tx; char source[32]; };
static struct port ports[3]; // 1 and 2

static sock_t clients[MAX_CLIENTS];
static char inbuf[MAX_CLIENTS][2048];
static size_t inlen[MAX_CLIENTS];
static int subbed[MAX_CLIENTS];

static void logf_(const char *fmt, ...) {
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    printf("%02d:%02d:%02dZ  ", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static int band_by_name(const char *s) {
    for (int i = 1; i < NBANDS; ++i) if (!strcasecmp(BANDS[i].name, s)) return BANDS[i].id;
    return -1;
}

static const char *ant_name(int id) { return id >= 1 && id <= nants ? ants[id - 1].name : "none"; }

static void add_ant(const char *name, const char *rx, const char *tx) {
    if (nants >= MAX_ANTS) return;
    struct ant *a = &ants[nants++];
    snprintf(a->name, sizeof(a->name), "%s", name);
    for (char *p = a->name; *p; ++p) if (*p == ' ') *p = '_';
    char tmp[256];
    for (int k = 0; k < 2; ++k) {
        snprintf(tmp, sizeof(tmp), "%s", k ? tx : rx);
        unsigned m = 0;
        for (char *t = strtok(tmp, " +/;|"); t; t = strtok(NULL, " +/;|")) {
            const int b = band_by_name(t);
            if (b > 0) m |= 1u << b;
            else if (*t) printf("  (unknown band \"%s\" for %s ignored)\n", t, name);
        }
        if (k) a->tx = m; else a->rx = m;
    }
}

static void default_ants(void) {
    add_ant("Tribander", "20m 15m 10m", "20m 15m 10m");
    add_ant("40m Yagi", "40m", "40m");
    add_ant("Multiband Vertical", "40m 30m 20m 17m 15m 12m 10m", "40m 30m 20m 17m 15m 12m 10m");
    add_ant("80m Dipole", "80m 60m", "80m 60m");
    add_ant("Beverage", "160m 80m", "");
    add_ant("160m Vertical", "160m 2200m 630m", "160m");
    add_ant("30m Dipole", "30m", "30m");
    add_ant("6m Yagi", "6m", "6m");
}

static int load_ants(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { printf("Can't open %s\n", path); return 0; }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *s = line;
        while (isspace((unsigned char) *s)) ++s;
        if (!*s || *s == '#') continue;
        char *c1 = strchr(s, ','), *c2 = c1 ? strchr(c1 + 1, ',') : NULL;
        if (!c1) { printf("  skipped (needs name, RX bands, TX bands): %s\n", s); continue; }
        *c1 = 0;
        if (c2) *c2 = 0;
        add_ant(s, c1 + 1, c2 ? c2 + 1 : "");
    }
    fclose(f);
    return nants;
}

static void send_to(int i, const char *s) {
    if (clients[i] == BADSOCK) return;
    send(clients[i], s, (int) strlen(s), 0);
}

static void port_line(int p, char *out, size_t n) {
    const struct port *P = &ports[p];
    snprintf(out, n, "port %d auto=%d source=%s band=%d rxant=%d txant=%d tx=%d inhibit=0", p, P->autom, P->source,
             P->band, P->rxant, P->txant, P->tx);
}

static void push_port(int p) {
    char l[200], m[220];
    port_line(p, l, sizeof(l));
    snprintf(m, sizeof(m), "S0|%s\r\n", l);
    for (int i = 0; i < MAX_CLIENTS; ++i) if (subbed[i]) send_to(i, m);
}

static void show(void) {
    for (int p = 1; p <= 2; ++p) {
        const struct port *P = &ports[p];
        logf_("Port %c: %s%s  band %s  RX %s  TX %s%s", 'A' + p - 1, P->autom ? "auto " : "", P->source,
              BANDS[P->band < NBANDS ? P->band : 0].name, ant_name(P->rxant), ant_name(P->txant), P->tx ? "  TRANSMITTING" : "");
    }
}

static int busy_other(int p, int a) { const struct port *o = &ports[3 - p]; return a && (a == o->rxant || a == o->txant); }

// What a real AG does when a port gets a band: the first antenna for that band that the other port isn't using.
static void auto_pick(int p, int set_rx, int set_tx) {
    struct port *P = &ports[p];
    const unsigned bit = 1u << P->band;
    if (set_rx) {
        P->rxant = 0;
        for (int a = 1; a <= nants && P->band; ++a)
            if ((ants[a - 1].rx & bit) && !busy_other(p, a)) { P->rxant = a; break; }
    }
    if (set_tx) {
        P->txant = 0;
        if (P->rxant && (ants[P->rxant - 1].tx & bit)) P->txant = P->rxant;
        else for (int a = 1; a <= nants && P->band; ++a)
            if ((ants[a - 1].tx & bit) && !busy_other(p, a)) { P->txant = a; break; }
    }
}

static const char *kv(const char *line, const char *key, char *out, size_t n) {
    const size_t kl = strlen(key);
    for (const char *p = line; (p = strstr(p, key)); ++p) {
        if ((p == line || p[-1] == ' ') && p[kl] == '=') {
            p += kl + 1;
            size_t k = 0;
            while (*p && *p != ' ' && k + 1 < n) out[k++] = *p++;
            out[k] = 0;
            return out;
        }
    }
    return NULL;
}

static void command(int ci, const char *seq, const char *cmd) {
    char out[4096] = "", l[320], v[32];
    size_t o = 0;
#define R(...) do { snprintf(l, sizeof(l), __VA_ARGS__); o += (size_t) snprintf(out + o, sizeof(out) - o, "R%s|%s\r\n", seq, l); } while (0)
#define RE(code, ...) do { snprintf(l, sizeof(l), __VA_ARGS__); o += (size_t) snprintf(out + o, sizeof(out) - o, "R%s|%x|%s\r\n", seq, code, l); } while (0)
    if (!strcmp(cmd, "band list")) {
        for (int i = 0; i < NBANDS; ++i)
            R("0|band %d name=%s freq_start=%.6f freq_stop=%.6f", BANDS[i].id, BANDS[i].name, BANDS[i].lo, BANDS[i].hi);
        R("0|");
    } else if (!strcmp(cmd, "antenna list")) {
        for (int a = 1; a <= nants; ++a)
            R("0|antenna %d name=%s tx=%04x rx=%04x inband=0000", a, ants[a - 1].name, ants[a - 1].tx, ants[a - 1].rx);
        R("0|");
    } else if (!strncmp(cmd, "flex get ", 9)) {
        R("0|flex %d serial= ant= ptt=LAN", atoi(cmd + 9)); // not bound: pick the ports in OctoSkim's Settings
    } else if (!strncmp(cmd, "port get ", 9)) {
        const int p = atoi(cmd + 9);
        if (p < 1 || p > 2) RE(0x10, "bad port");
        else { char pl[200]; port_line(p, pl, sizeof(pl)); R("0|%s", pl); }
    } else if (!strncmp(cmd, "sub port", 8)) {
        subbed[ci] = 1;
        R("0|");
    } else if (!strncmp(cmd, "port set ", 9)) {
        const int p = atoi(cmd + 9);
        if (p < 1 || p > 2) { RE(0x10, "bad port"); goto done; }
        struct port *P = &ports[p];
        const int want_auto = kv(cmd, "auto", v, sizeof(v)) ? atoi(v) : P->autom;
        if (kv(cmd, "rxant", v, sizeof(v)) && busy_other(p, atoi(v))) {
            RE(0x31, "antenna in use on the other port");
            logf_("REFUSED %s (antenna %s is on the other port)", cmd, ant_name(atoi(v)));
            goto done;
        }
        if (want_auto && kv(cmd, "band", v, sizeof(v))) { RE(0x32, "band can't be set in AUTO"); goto done; }
        if (P->tx && (kv(cmd, "band", v, sizeof(v)) || kv(cmd, "rxant", v, sizeof(v)))) {
            RE(0x33, "port is transmitting");
            logf_("REFUSED %s (port is transmitting)", cmd);
            goto done;
        }
        P->autom = want_auto;
        if (kv(cmd, "source", v, sizeof(v))) snprintf(P->source, sizeof(P->source), "%s", v);
        const int had_band = kv(cmd, "band", v, sizeof(v)) != NULL;
        if (had_band) P->band = atoi(v);
        if (kv(cmd, "rxant", v, sizeof(v))) P->rxant = atoi(v);
        if (kv(cmd, "txant", v, sizeof(v))) P->txant = atoi(v);
        if (had_band) auto_pick(p, !kv(cmd, "rxant", v, sizeof(v)), !kv(cmd, "txant", v, sizeof(v)));
        if (strcasecmp(P->source, "MANUAL") != 0 && !had_band) { P->band = 0; P->rxant = P->txant = 0; }
        R("0|");
        logf_("OctoSkim: %s", cmd);
        show();
        push_port(p);
    } else {
        R("0|"); // ping, unsub and anything else
    }
done:
    send_to(ci, out);
#undef R
#undef RE
}

static void on_data(int ci) {
    char *b = inbuf[ci];
    char *nl;
    while ((nl = memchr(b, '\n', inlen[ci]))) {
        *nl = 0;
        if (nl > b && nl[-1] == '\r') nl[-1] = 0;
        if (b[0] == 'C') {
            char *bar = strchr(b, '|');
            if (bar) { *bar = 0; command(ci, b + 1, bar + 1); }
        }
        const size_t used = (size_t) (nl + 1 - b);
        memmove(b, nl + 1, inlen[ci] - used);
        inlen[ci] -= used;
    }
}

static void console_cmd(char *line) {
    char w0[16] = "", w2[16] = "";
    int n = 0;
    if (sscanf(line, "%15s %d %15s", w0, &n, w2) < 1) return;
    if (!strcasecmp(w0, "quit") || !strcasecmp(w0, "exit")) exit(0);
    if (!strcasecmp(w0, "show")) { show(); return; }
    if (n < 1 || n > 2) { printf("Commands: tx 1, tx 2, src 1 FLEX|AUTO|MANUAL, show, quit\n"); return; }
    if (!strcasecmp(w0, "tx")) {
        ports[n].tx = !ports[n].tx;
        logf_("Port %c %s transmitting", 'A' + n - 1, ports[n].tx ? "is now" : "stopped");
        push_port(n);
    } else if (!strcasecmp(w0, "src") && w2[0]) {
        for (char *p = w2; *p; ++p) *p = (char) toupper((unsigned char) *p);
        snprintf(ports[n].source, sizeof(ports[n].source), "%s", w2);
        ports[n].autom = strcmp(w2, "MANUAL") != 0;
        logf_("Port %c band source is now %s", 'A' + n - 1, w2);
        push_port(n);
    }
}

#ifdef _WIN32
static DWORD WINAPI stdin_thread(LPVOID arg) {
#else
static void *stdin_thread(void *arg) {
#endif
    (void) arg;
    char line[128];
    while (fgets(line, sizeof(line), stdin)) console_cmd(line);
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Antenna Genius simulator for OctoSkim (not a 4O3A product)\n\n");
    if (argc > 1 && strcmp(argv[1], "-h") && strcmp(argv[1], "--help")) load_ants(argv[1]);
    else if (argc > 1) { printf("Usage: agsim [antennas.txt]\n"); return 0; }
    if (!nants) default_ants();
    printf("Antennas:\n");
    for (int a = 1; a <= nants; ++a) {
        printf("  %d %-20s RX:", a, ants[a - 1].name);
        for (int b = 1; b < NBANDS; ++b) if (ants[a - 1].rx >> BANDS[b].id & 1) printf(" %s", BANDS[b].name);
        printf("   TX:");
        int any = 0;
        for (int b = 1; b < NBANDS; ++b) if (ants[a - 1].tx >> BANDS[b].id & 1) { printf(" %s", BANDS[b].name); any = 1; }
        printf("%s\n", any ? "" : " (receive only)");
    }
    for (int p = 1; p <= 2; ++p) { ports[p].autom = 1; snprintf(ports[p].source, sizeof(ports[p].source), "FLEX"); }
    for (int i = 0; i < MAX_CLIENTS; ++i) clients[i] = BADSOCK;

    sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(AG_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *) &a, sizeof(a)) != 0 || listen(srv, 4) != 0) {
        printf("\nCan't listen on TCP port %d. Is another simulator (or an AG program) already running?\n", AG_PORT);
        printf("Press Enter to close.\n");
        getchar();
        return 1;
    }
    sock_t ub = socket(AF_INET, SOCK_DGRAM, 0);
    setsockopt(ub, SOL_SOCKET, SO_BROADCAST, (const char *) &one, sizeof(one));

    printf("\nListening on TCP port %d. In OctoSkim: Settings > Radio, tick Antenna Genius, leave the address empty\n"
           "(or type 127.0.0.1 if it runs on this PC), set Port A = ANT1 and Port B = ANT2, Save.\n"
           "Type: tx 1 | tx 2 (toggle transmit), src 1 FLEX (band source), show, quit\n\n", AG_PORT);
#ifdef _WIN32
    CreateThread(NULL, 0, stdin_thread, NULL, 0, NULL);
#else
    pthread_t th;
    pthread_create(&th, NULL, stdin_thread, NULL);
#endif
    time_t last_disc = 0;
    for (;;) {
        const time_t now = time(NULL);
        if (now != last_disc) { // discovery broadcast once a second, like the real AG
            last_disc = now;
            char m[200];
            snprintf(m, sizeof(m), "AG ip=127.0.0.1 port=%d v=4.0.22 serial=00-00-00 name=AG_Simulator ports=2 antennas=%d", AG_PORT, nants);
            struct sockaddr_in d = {0};
            d.sin_family = AF_INET;
            d.sin_port = htons(AG_PORT);
            d.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            sendto(ub, m, (int) strlen(m), 0, (struct sockaddr *) &d, sizeof(d));
        }
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(srv, &rs);
        int mx = (int) srv;
        for (int i = 0; i < MAX_CLIENTS; ++i)
            if (clients[i] != BADSOCK) { FD_SET(clients[i], &rs); if ((int) clients[i] > mx) mx = (int) clients[i]; }
        struct timeval tv = {0, 250000};
        if (select(mx + 1, &rs, NULL, NULL, &tv) <= 0) continue;
        if (FD_ISSET(srv, &rs)) {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            sock_t c = accept(srv, (struct sockaddr *) &from, &fl);
            int slot = -1;
            for (int i = 0; i < MAX_CLIENTS; ++i) if (clients[i] == BADSOCK) { slot = i; break; }
            if (c != BADSOCK && slot >= 0) {
                clients[slot] = c;
                inlen[slot] = 0;
                subbed[slot] = 0;
                send_to(slot, "V4.0.22 AG\r\n");
                logf_("OctoSkim connected from %s", inet_ntoa(from.sin_addr));
            } else if (c != BADSOCK) CLOSESOCK(c);
        }
        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (clients[i] == BADSOCK || !FD_ISSET(clients[i], &rs)) continue;
            const int n = recv(clients[i], inbuf[i] + inlen[i], (int) (sizeof(inbuf[i]) - 1 - inlen[i]), 0);
            if (n <= 0) {
                CLOSESOCK(clients[i]);
                clients[i] = BADSOCK;
                subbed[i] = 0;
                logf_("OctoSkim disconnected");
                show();
                continue;
            }
            inlen[i] += (size_t) n;
            on_data(i);
            if (inlen[i] >= sizeof(inbuf[i]) - 1) inlen[i] = 0;
        }
        sleep_ms(0);
    }
}
