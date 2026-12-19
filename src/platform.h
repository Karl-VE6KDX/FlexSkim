// SPDX-License-Identifier: GPL-3.0-or-later
/// @file platform.h
/// @brief The few places where Linux and Windows differ: sockets, sleeping, folders.
///
/// On Windows (MinGW-w64, posix thread model) Winsock replaces BSD sockets. Socket handles are kept in an int, which
/// is safe on Windows in practice (handles are small kernel object indexes) and keeps the rest of the code unchanged.
#ifndef OCTOSKIM_PLATFORM_H
#define OCTOSKIM_PLATFORM_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <direct.h>
#include <io.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#define poll WSAPoll
typedef int socklen_compat_t;

static inline int sock_close(int fd) { return closesocket((SOCKET) fd); }
static inline int sock_valid(int fd) { return fd >= 0 && (SOCKET) fd != INVALID_SOCKET; }
/// Receive timeout in milliseconds.
static inline int sock_set_rcvtimeo(int fd, int ms) {
    DWORD t = (DWORD) ms;
    return setsockopt((SOCKET) fd, SOL_SOCKET, SO_RCVTIMEO, (const char *) &t, sizeof(t));
}
static inline int make_dir(const char *p) { return _mkdir(p); }
static inline int platform_init(void) {
    WSADATA w;
    return WSAStartup(MAKEWORD(2, 2), &w) == 0 ? 0 : -1;
}
#define OCTOSKIM_PATH_SEP '\\'
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif

#else // POSIX

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static inline int sock_close(int fd) { return close(fd); }
static inline int sock_valid(int fd) { return fd >= 0; }
static inline int sock_set_rcvtimeo(int fd, int ms) {
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}
static inline int make_dir(const char *p) { return mkdir(p, 0755); }
static inline int platform_init(void) { return 0; }
#define OCTOSKIM_PATH_SEP '/'

#endif

#endif // OCTOSKIM_PLATFORM_H
