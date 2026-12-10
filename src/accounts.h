#pragma once

#include <stddef.h>

struct Account {
  const char *name;
  const char *base32_secret;
};

// Demo accounts using safe RFC 4648 Base32 test secrets
static constexpr Account ACCOUNTS[] = {
    {"Cloudflare",  "JBSWY3DPEHPK3PXP"},
    {"GitHub",      "GEZDGNBVGY3TQOJQ"},
    {"BYU CAS",     "MFRGGZDFMZTWQ2LK"},
    {"Homelab",     "NBSWY3DPEB3W64TMMQ"},
    {"Vaultwarden", "KRSXG5CTMVRXEZLU"},
};

static constexpr size_t NUM_ACCOUNTS = sizeof(ACCOUNTS) / sizeof(ACCOUNTS[0]);
