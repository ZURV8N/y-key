#include "totp.h"

#include <ctype.h>
#include <stdio.h>
#include "mbedtls/md.h"

size_t base32_decode(const char *encoded, uint8_t *out, size_t max_out_len) {
  if (!encoded || !out || max_out_len == 0) {
    return 0;
  }

  uint32_t buffer = 0;
  int bits_left = 0;
  size_t out_idx = 0;

  for (const char *p = encoded; *p != '\0'; ++p) {
    char c = *p;
    if (c == ' ' || c == '-' || c == '=') {
      continue;
    }

    int val = -1;
    if (c >= 'A' && c <= 'Z') {
      val = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      val = c - 'a';
    } else if (c >= '2' && c <= '7') {
      val = (c - '2') + 26;
    } else {
      return 0;  // Invalid Base32 character
    }

    buffer = (buffer << 5) | static_cast<uint32_t>(val);
    bits_left += 5;

    if (bits_left >= 8) {
      bits_left -= 8;
      if (out_idx >= max_out_len) {
        return 0;  // Output buffer overflow
      }
      out[out_idx++] = static_cast<uint8_t>((buffer >> bits_left) & 0xFF);
    }
  }

  return out_idx;
}

uint32_t totp_generate(const uint8_t *secret, size_t secret_len, uint64_t unix_time,
                       uint32_t period) {
  uint64_t step = unix_time / period;

  // Pack 64-bit time step as 8-byte big-endian
  uint8_t msg[8];
  for (int i = 7; i >= 0; --i) {
    msg[i] = static_cast<uint8_t>(step & 0xFF);
    step >>= 8;
  }

  // Compute HMAC-SHA1(secret, msg) -> 20-byte digest
  uint8_t hash[20];
  const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
  mbedtls_md_hmac(md_info, secret, secret_len, msg, sizeof(msg), hash);

  // RFC 4226 / 6238 dynamic truncation
  uint8_t offset = hash[19] & 0x0F;
  uint32_t bin_code =
      (static_cast<uint32_t>(hash[offset] & 0x7F) << 24) |
      (static_cast<uint32_t>(hash[offset + 1] & 0xFF) << 16) |
      (static_cast<uint32_t>(hash[offset + 2] & 0xFF) << 8) |
      static_cast<uint32_t>(hash[offset + 3] & 0xFF);

  return bin_code % 1000000UL;
}

bool totp_generate_from_base32(const char *base32_secret, uint64_t unix_time,
                               char out_code[7], uint32_t period) {
  uint8_t secret[64];
  size_t secret_len = base32_decode(base32_secret, secret, sizeof(secret));
  if (secret_len == 0) {
    return false;
  }

  uint32_t code = totp_generate(secret, secret_len, unix_time, period);
  snprintf(out_code, 7, "%06lu", static_cast<unsigned long>(code));
  return true;
}
