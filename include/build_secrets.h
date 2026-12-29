#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
// Credential checks shared by firmware builds and filesystem-only builds.
#include <stddef.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy include/secrets.example.h to include/secrets.h and edit it before building"
#endif

#ifndef AP_PASSWORD
#error "Add AP_PASSWORD to include/secrets.h (see include/secrets.example.h)"
#endif

constexpr bool sameText(const char* a, const char* b) {
  return *a == *b && (*a == 0 || sameText(a + 1, b + 1));
}
constexpr bool apPasswordCharsOk(const char* s, size_t length) {
  return length == 0 ? *s == 0 :
      (static_cast<unsigned char>(*s) >= 0x20 && static_cast<unsigned char>(*s) <= 0x7E &&
       apPasswordCharsOk(s + 1, length - 1));
}
template <size_t N>
constexpr bool apPasswordOk(const char (&password)[N]) {
  return N >= 9 && N <= 64 && apPasswordCharsOk(password, N - 1);
}
static_assert(!sameText(AP_PASSWORD, "YOUR_AP_PASSWORD"), "Set your own AP_PASSWORD in include/secrets.h");
static_assert(sizeof(AP_PASSWORD) >= 9 && sizeof(AP_PASSWORD) <= 64, "AP_PASSWORD must be 8 to 63 characters");
static_assert(apPasswordCharsOk(AP_PASSWORD, sizeof(AP_PASSWORD) - 1),
              "AP_PASSWORD may only use printable ASCII characters (0x20 to 0x7E)");
static_assert(!sameText(HOME_WIFI_SSID, "YOUR_WIFI_SSID"), "Set HOME_WIFI_SSID or leave it empty");


#ifndef BRIDGE_API_TOKEN
#error "Add BRIDGE_API_TOKEN to include/secrets.h (see include/secrets.example.h)"
#endif
#ifndef BRIDGE_OTA_PASSWORD
#error "Add BRIDGE_OTA_PASSWORD to include/secrets.h (see include/secrets.example.h)"
#endif
// Build-time checks for the secrets. Any value still starting with "YOUR_" is a placeholder.
constexpr bool startsWithYour(const char* s) {
  return s[0] == 'Y' && s[1] == 'O' && s[2] == 'U' && s[3] == 'R' && s[4] == '_';
}
// Only characters that are safe in headers, cookies and JSON without escaping: [A-Za-z0-9._~-]
constexpr bool secretCharsOk(const char* s) {
  for (; *s; ++s) {
    char c = *s;
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '~' || c == '-';
    if (!ok) return false;
  }
  return true;
}
constexpr size_t textLen(const char* s) { return *s ? 1 + textLen(s + 1) : 0; }

static_assert(!startsWithYour(BRIDGE_API_TOKEN), "Set your own BRIDGE_API_TOKEN in include/secrets.h");
static_assert(!startsWithYour(BRIDGE_OTA_PASSWORD), "Set your own BRIDGE_OTA_PASSWORD in include/secrets.h");
static_assert(!startsWithYour(AP_PASSWORD), "Set your own AP_PASSWORD in include/secrets.h");
static_assert(!startsWithYour(HOME_WIFI_SSID), "Set HOME_WIFI_SSID in include/secrets.h or leave it empty");
static_assert(!startsWithYour(HOME_WIFI_PASSWORD), "Set HOME_WIFI_PASSWORD in include/secrets.h or leave it empty");
static_assert(!startsWithYour(CONTROLLER_BLE_ADDRESS), "Set CONTROLLER_BLE_ADDRESS in include/secrets.h or leave it empty");
static_assert(textLen(BRIDGE_API_TOKEN) >= 16, "BRIDGE_API_TOKEN must be at least 16 characters; use a long random value");
static_assert(textLen(BRIDGE_API_TOKEN) <= 64, "BRIDGE_API_TOKEN must be at most 64 characters");
static_assert(textLen(BRIDGE_OTA_PASSWORD) >= 12, "BRIDGE_OTA_PASSWORD must be at least 12 characters; use a long random value");
static_assert(textLen(BRIDGE_OTA_PASSWORD) <= 64, "BRIDGE_OTA_PASSWORD must be at most 64 characters");
static_assert(secretCharsOk(BRIDGE_API_TOKEN), "BRIDGE_API_TOKEN may only use letters, digits, and . _ ~ -");
static_assert(secretCharsOk(BRIDGE_OTA_PASSWORD), "BRIDGE_OTA_PASSWORD may only use letters, digits, and . _ ~ -");
