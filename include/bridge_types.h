#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <ArduinoJson.h>
#include <string>
#include <vector>
#include <ctime>
#include "melk_packets.h"
#include "melk_color.h"

#include "build_secrets.h"
#include "firmware_project.h"


static constexpr const char* APP_VERSION = BRIDGE_APP_VERSION;
static constexpr const char* TZ_POSIX    = BRIDGE_TZ_POSIX;
static constexpr const char* TZ_NAME     = BRIDGE_TZ_NAME;
static constexpr int         STRIP_ROWS_MAX = 4;
static constexpr int         MAX_ROUTINES   = 200;
static constexpr int         MAX_STEPS      = 50;
static constexpr int         SPACING_MS     = 75;

struct LocationCfg {
  std::string name = BRIDGE_LOCATION_NAME;
  double lat = BRIDGE_LOCATION_LAT;
  double lon = BRIDGE_LOCATION_LON;
};

struct AppSettings {
  int total_pixels = melk::DEFAULT_TOTAL_PIXELS;
  bool vivid = true;
  int strip_rows = 2;
  bool restore_last_state = false; // ESP32: keep off by default so boot never sends packets
  int prestep_lead_s = 60;
  LocationCfg location;
};

struct TwinkleCfg {
  bool valid = false;
  int n = 24;
  std::vector<std::string> base_colors = {"#ffb46b"};
  std::vector<std::string> grid; // empty if not set
  std::string effect = "dim";    // "dim" | "flash"
  int dim_level = 0;
  std::string flash_color = "#ffffff";
  int fraction = 20;
  int interval_ms = 1500;
};

struct Routine {
  std::string id;
  std::string name;
  std::string kind; // "color" | "effect" | "pattern" | "twinkle"
  int brightness = -1; // -1 = unset

  // color
  std::string color;

  // effect
  int effect = 0;
  int speed = 50;

  // pattern
  std::vector<std::string> colors;
  int mode = 3;
  int gradient = 0;
  int sections_limit = -1; // -1 = unset

  // twinkle
  TwinkleCfg twinkle;
};

struct ScheduleStep {
  std::string id;
  std::string name;
  bool enabled = true;
  std::vector<int> days = {0, 1, 2, 3, 4, 5, 6}; // 0=Mon..6=Sun (Python weekday)

  // trigger
  std::string trigger_type = "time"; // "time" | "sunrise" | "sunset"
  std::string trigger_time = "18:00";
  int offset_min = 0;

  // action
  std::string action_type = "off"; // "on" | "off" | "routine"
  std::string routine_id;

  int brightness = -1; // -1 = unset
};

struct HistoryEntry {
  std::string at;
  std::string step_id;
  std::string name;
  std::string result;
  std::string reason;
};

inline bool timeSynced() {
  return time(nullptr) > 1700000000L;
}

inline int pyWeekday(const struct tm& t) {
  return (t.tm_wday + 6) % 7; // Sun=0 -> 6, Mon=1 -> 0
}

inline std::string fmtIsoLocal(time_t t) {
  struct tm lt;
  localtime_r(&t, &lt);
  char buf[40];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &lt);
  // Format timezone offset using strftime %z
  char zbuf[10];
  strftime(zbuf, sizeof(zbuf), "%z", &lt); // e.g. -0500 or -0400
  std::string out(buf);
  if (strlen(zbuf) == 5) {
    out += std::string(zbuf, 3) + ":" + std::string(zbuf + 3, 2);
  } else {
    out += "Z";
  }
  return out;
}

inline std::string fmtHHMM(time_t t) {
  struct tm lt;
  localtime_r(&t, &lt);
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", lt.tm_hour, lt.tm_min);
  return std::string(buf);
}

inline std::string fmtNextRunLabel(time_t t) {
  static const char* DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* MONS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  struct tm lt;
  localtime_r(&t, &lt);
  char tzBuf[12] = "EST";
  strftime(tzBuf, sizeof(tzBuf), "%Z", &lt);
  char buf[48];
  snprintf(buf, sizeof(buf), "%s %s %d, %02d:%02d %s",
           DAYS[lt.tm_wday], MONS[lt.tm_mon], lt.tm_mday, lt.tm_hour, lt.tm_min, tzBuf);
  return std::string(buf);
}

inline std::string genHexId() {
  char buf[17];
  uint32_t r1 = esp_random();
  uint32_t r2 = esp_random();
  snprintf(buf, sizeof(buf), "%08lx%08lx", (unsigned long)r1, (unsigned long)r2);
  return std::string(buf);
}

inline std::string cleanName(const std::string& raw, bool allowEmpty, std::string* err = nullptr) {
  std::string out;
  bool inSpace = true;
  for (unsigned char c : raw) {
    if (c < 32 || c == 127) continue;
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      if (!inSpace) { out.push_back(' '); inSpace = true; }
    } else {
      out.push_back((char)c);
      inSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  if (!allowEmpty && out.empty()) {
    if (err) *err = "name is required";
    return "";
  }
  if (out.size() > 40) {
    if (err) *err = "name must be at most 40 characters";
    return "";
  }
  return out;
}

inline bool iequals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++) {
    if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
  }
  return true;
}

inline bool isAlnumId(const std::string& s) {
  if (s.empty() || s.size() > 64) return false;
  for (unsigned char c : s) {
    if (!std::isalnum(c)) return false;
  }
  return true;
}
