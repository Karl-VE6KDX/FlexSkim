/// @file sha256.h
/// @brief Small SHA-256 (FIPS 180-4) for the optional web password (0.28.0).
#ifndef OCTOSKIM_SHA256_H
#define OCTOSKIM_SHA256_H
#include <stddef.h>
#include <stdint.h>

/// SHA-256 of data, as 64 lowercase hex characters plus NUL in hex[65].
void sha256_hex(const void *data, size_t len, char hex[65]);

#endif // OCTOSKIM_SHA256_H
