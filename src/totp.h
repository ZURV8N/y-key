#pragma once

#include <stddef.h>
#include <stdint.h>

// Decodes an RFC 4648 Base32 string (case-insensitive, ignores spaces/hyphens/'=').
// Returns the number of decoded bytes written to `out`, or 0 on invalid input / overflow.
size_t base32_decode(const char *encoded, uint8_t *out, size_t max_out_len);

// Computes a 6-digit RFC 6238 TOTP code (SHA-1, 30-second step) from a raw secret.
uint32_t totp_generate(const uint8_t *secret, size_t secret_len, uint64_t unix_time,
                       uint32_t period = 30);

// Convenience wrapper that accepts a Base32-encoded secret and writes a null-terminated
// 6-digit string (e.g. "042918") into `out_code` (must be at least 7 bytes).
bool totp_generate_from_base32(const char *base32_secret, uint64_t unix_time,
                               char out_code[7], uint32_t period = 30);
