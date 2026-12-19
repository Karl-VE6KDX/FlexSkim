// SPDX-License-Identifier: GPL-3.0-or-later
/// @file logring.h
/// @brief Keeps the last part of OctoSkim's log (stdout + stderr) in memory for the support report, while still
/// writing it to the console as before.
#ifndef OCTOSKIM_LOGRING_H
#define OCTOSKIM_LOGRING_H
#include <stddef.h>

/// Routes stdout and stderr through a pipe: a thread copies everything to the original console and into a 512 KB
/// ring. Call once, early. If anything fails, the log simply isn't kept (output is unchanged).
void logring_start(void);

/// Copies the kept log (oldest first, starting at a line boundary) into a malloc'd buffer. Returns NULL if none.
char *logring_copy(size_t *len);
#endif
