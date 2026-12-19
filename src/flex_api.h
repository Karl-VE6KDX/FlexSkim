// SPDX-License-Identifier: GPL-3.0-or-later
/// @file flex_api.h
/// @brief Minimal SmartSDR TCP/IP API client (port 4992).
///
/// Protocol, from the flexradio/smartsdr-api-docs wiki (SmartSDR-TCPIP-API):
///   radio -> client on connect: "V<version>", "H<handle>"
///   client -> radio:            "C<seq>|<command>\n"
///   radio -> client:            "R<seq>|<hex code>|<message>"   (code 0 = OK)
///                               "S<handle>|<object> key=value ..." status
///                               "M<code>|<text>" messages
/// Spaces inside values travel as byte 0x7F; flex_api decodes them back to spaces in status lines.
#ifndef OCTOSKIM_FLEX_API_H
#define OCTOSKIM_FLEX_API_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/// Status callback. tokens[0..ntok) is the status line split on spaces, e.g. {"slice","0","RF_frequency=14.0956",..}.
/// Runs on the reader thread: keep it short and don't call flex_api_call from it (it would deadlock waiting for a
/// response the same thread has to read). flex_api_send is fine.
typedef void (*flex_status_cb)(uint32_t from_handle, int ntok, char **tokens, void *user);

#define FLEX_MAX_PENDING 32

struct flex_pending {
    uint32_t seq;
    bool used;
    bool done;
    uint32_t code;
    char msg[1024];
};

struct flex_api {
    int fd;
    char host[256];
    uint32_t handle;
    char version[32];
    pthread_mutex_t lock;        // send serialisation + pending table
    pthread_cond_t cond;
    struct flex_pending pending[FLEX_MAX_PENDING];
    pthread_t reader;
    bool reader_running;
    _Atomic bool closed;
    _Atomic uint32_t seq;
    flex_status_cb status_cb;
    void *user;
    bool log_status;             // print every status line (debug)
};

int flex_api_connect(struct flex_api *api, const char *host, flex_status_cb cb, void *user);
void flex_api_close(struct flex_api *api);

/// Fire-and-forget command. Returns the sequence number or -1. Failures are logged by the reader thread.
int flex_api_send(struct flex_api *api, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/// Sends a command and waits for its response.
/// @return 0 if a response arrived (check *code), -1 on timeout or connection error
int flex_api_call(struct flex_api *api, uint32_t *code, char *msg, size_t msglen, int timeout_ms, const char *fmt, ...)
    __attribute__((format(printf, 6, 7)));

/// Finds key=value in a token list. Returns the value or NULL.
const char *flex_kv(int ntok, char **tokens, const char *key);

#endif // OCTOSKIM_FLEX_API_H
