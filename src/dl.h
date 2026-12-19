// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dl.h
/// @brief Downloads a URL to a file (WinINet on Windows, libcurl on Linux), through a .tmp file.
#ifndef OCTOSKIM_DL_H
#define OCTOSKIM_DL_H

#include <stddef.h>

/// Downloads url to path. Returns 0, or -1 with a short reason in err.
int dl_file(const char *url, const char *path, char *err, size_t errlen);

#endif
