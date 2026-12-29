#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT

// Copy this file to include/secrets.h and edit the copy before building.
// include/secrets.h is ignored by Git. Do not commit your own values.

// Password-protected Wi-Fi network created by the ESP32 itself.
#define BRIDGE_AP_SSID "RGB-ESP32"
// Choose a password of 8 to 63 printable ASCII characters (0x20 to 0x7E).
#define AP_PASSWORD "YOUR_AP_PASSWORD"

// Optional home Wi-Fi (2.4 GHz). Leave both empty to enter them later on the
// board's /wifi page. Networks saved on that page take priority over these.
// To preconfigure, replace these empty strings with YOUR_WIFI_SSID and
// YOUR_WIFI_PASSWORD.
#define HOME_WIFI_SSID ""
#define HOME_WIFI_PASSWORD ""

// Access token for the web page and the HTTP API. Required: 16 to 64 characters.
// Use only letters, digits, and . _ ~ - . Use a long random value. Every control request and every read of
// network, location or Bluetooth details needs it. The web page asks for it once.
#define BRIDGE_API_TOKEN "YOUR_API_TOKEN"

// Extra password for wireless firmware and web page updates. Required: 12 to 64
// characters, using only letters, digits, and . _ ~ - . Use a long random value. Updates need both the access token and this password.
#define BRIDGE_OTA_PASSWORD "YOUR_OTA_PASSWORD"

// Bluetooth address of your controller, as shown by a Bluetooth scanner app.
// Leave empty to use the controller saved from the pairing page (/pair), or to
// find a MELK-OF21 controller automatically by its advertised name when none is saved.
// If several compatible controllers are nearby, put YOUR_CONTROLLER_BLE_ADDRESS
// here (six hexadecimal pairs separated by colons).
#define CONTROLLER_BLE_ADDRESS ""
// Advertised-name prefix used for automatic discovery.
#define CONTROLLER_NAME_PREFIX "MELK-OF21"

// Time zone used by schedules.
// A POSIX TZ string includes the UTC offset and daylight-saving rules.
// The UTC offset sign is reversed from the usual notation: EST5 means UTC-5.
//   US Eastern:           "EST5EDT,M3.2.0,M11.1.0"
//   US Central:           "CST6CDT,M3.2.0,M11.1.0"
//   US Mountain:          "MST7MDT,M3.2.0,M11.1.0"
//   US Pacific:           "PST8PDT,M3.2.0,M11.1.0"
//   UK:                   "GMT0BST,M3.5.0/1,M10.5.0"
//   Central Europe:       "CET-1CEST,M3.5.0,M10.5.0/3"
//   UTC (default):        "UTC0"
#define BRIDGE_TZ_POSIX "UTC0"
// Display name only. Change it to match the POSIX string above.
#define BRIDGE_TZ_NAME "UTC"

// Default location for sunrise and sunset schedules.
// You can also change the location later in the Routines tab.
#define BRIDGE_LOCATION_NAME "Not set"
#define BRIDGE_LOCATION_LAT 0.0
#define BRIDGE_LOCATION_LON 0.0
