#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "bridge_types.h"
#include "effects_valid.h"

namespace storage {

static constexpr const char* SETTINGS_PATH = "/settings.json";
static constexpr const char* ROUTINES_PATH = "/routines.json";
static constexpr const char* SCHEDULE_PATH = "/schedule.json";

inline bool atomicWrite(const char* path, const JsonDocument& doc) {
  String tmp = String(path) + ".tmp";
  File f = LittleFS.open(tmp, "w");
  if (!f) return false;
  size_t n = serializeJson(doc, f);
  f.close();
  if (n == 0) {
    LittleFS.remove(tmp);
    return false;
  }
  LittleFS.remove(path);
  return LittleFS.rename(tmp, path);
}

inline void loadSettings(AppSettings& s) {
  if (!LittleFS.exists(SETTINGS_PATH)) return;
  File f = LittleFS.open(SETTINGS_PATH, "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f) == DeserializationError::Ok && doc.is<JsonObject>()) {
    if (doc["total_pixels"].is<int>()) {
      int tp = doc["total_pixels"].as<int>();
      if (tp >= 1 && tp <= melk::MAX_TOTAL_PIXELS) s.total_pixels = tp;
    }
    if (doc["vivid"].is<bool>()) s.vivid = doc["vivid"].as<bool>();
    if (doc["strip_rows"].is<int>()) {
      int sr = doc["strip_rows"].as<int>();
      if (sr >= 1 && sr <= STRIP_ROWS_MAX) s.strip_rows = sr;
    }
    if (doc["restore_last_state"].is<bool>()) s.restore_last_state = doc["restore_last_state"].as<bool>();
    if (doc["prestep_lead_s"].is<int>()) {
      int pl = doc["prestep_lead_s"].as<int>();
      if (pl >= 5 && pl <= 3600) s.prestep_lead_s = pl;
    }
    if (doc["location"].is<JsonObject>()) {
      JsonObject loc = doc["location"];
      if (loc["name"].is<const char*>()) s.location.name = loc["name"].as<const char*>();
      if (loc["lat"].is<double>()) s.location.lat = loc["lat"].as<double>();
      if (loc["lon"].is<double>()) s.location.lon = loc["lon"].as<double>();
    }
  }
  f.close();
}

inline bool saveSettings(const AppSettings& s) {
  JsonDocument doc;
  doc["total_pixels"] = s.total_pixels;
  doc["vivid"] = s.vivid;
  doc["strip_rows"] = s.strip_rows;
  doc["restore_last_state"] = s.restore_last_state;
  doc["prestep_lead_s"] = s.prestep_lead_s;
  JsonObject loc = doc["location"].to<JsonObject>();
  loc["name"] = s.location.name;
  loc["lat"] = s.location.lat;
  loc["lon"] = s.location.lon;
  return atomicWrite(SETTINGS_PATH, doc);
}

inline bool parseTwinkleCfg(JsonObjectConst obj, TwinkleCfg& out, std::string& err) {
  TwinkleCfg t;
  t.valid = true;
  if (obj["n"].is<int>()) t.n = obj["n"].as<int>();
  if (t.n < melk::DIY_MIN_COLORS || t.n > melk::DIY_MAX_COLORS) { err = "n must be 10-30"; return false; }

  if (obj["base_colors"].is<JsonArrayConst>()) {
    t.base_colors.clear();
    for (JsonVariantConst v : obj["base_colors"].as<JsonArrayConst>()) {
      if (!v.is<const char*>()) { err = "base_colors must be hex strings"; return false; }
      std::string norm;
      if (!melk::normalizeHex(v.as<const char*>(), norm)) { err = "bad hex color in base_colors"; return false; }
      t.base_colors.push_back(norm);
    }
    if (t.base_colors.empty() || t.base_colors.size() > 5) { err = "base_colors must have 1-5 colors"; return false; }
  }
  if (obj["grid"].is<JsonArrayConst>()) {
    t.grid.clear();
    for (JsonVariantConst v : obj["grid"].as<JsonArrayConst>()) {
      if (!v.is<const char*>()) { err = "grid must be hex strings"; return false; }
      std::string norm;
      if (!melk::normalizeHex(v.as<const char*>(), norm)) { err = "bad hex color in grid"; return false; }
      t.grid.push_back(norm);
    }
    if ((int)t.grid.size() != t.n) { err = "grid length must equal n"; return false; }
  }
  if (obj["effect"].is<const char*>()) {
    t.effect = obj["effect"].as<const char*>();
    if (t.effect != "dim" && t.effect != "flash") { err = "effect must be dim or flash"; return false; }
  }
  if (obj["dim_level"].is<int>()) t.dim_level = obj["dim_level"].as<int>();
  if (t.dim_level < 0 || t.dim_level > 100) { err = "dim_level must be 0-100"; return false; }
  if (obj["flash_color"].is<const char*>()) {
    std::string norm;
    if (!melk::normalizeHex(obj["flash_color"].as<const char*>(), norm)) { err = "bad flash_color"; return false; }
    t.flash_color = norm;
  }
  if (obj["fraction"].is<int>()) t.fraction = obj["fraction"].as<int>();
  if (t.fraction < 5 || t.fraction > 90) { err = "fraction must be 5-90"; return false; }
  if (obj["interval_ms"].is<int>()) t.interval_ms = obj["interval_ms"].as<int>();
  if (t.interval_ms < 100 || t.interval_ms > 60000) { err = "interval_ms must be 100-60000"; return false; }
  out = t;
  return true;
}

inline void writeTwinkleCfg(JsonObject obj, const TwinkleCfg& t) {
  obj["n"] = t.n;
  JsonArray bc = obj["base_colors"].to<JsonArray>();
  for (const auto& c : t.base_colors) bc.add(c);
  if (!t.grid.empty()) {
    JsonArray g = obj["grid"].to<JsonArray>();
    for (const auto& c : t.grid) g.add(c);
  }
  obj["effect"] = t.effect;
  obj["dim_level"] = t.dim_level;
  obj["flash_color"] = t.flash_color;
  obj["fraction"] = t.fraction;
  obj["interval_ms"] = t.interval_ms;
}

inline bool parseRoutine(JsonObjectConst obj, Routine& out, std::string& err, bool requireId = false) {
  Routine r;
  if (requireId) {
    if (!obj["id"].is<const char*>() || !isAlnumId(obj["id"].as<const char*>())) { err = "bad id"; return false; }
    r.id = obj["id"].as<const char*>();
  }
  if (!obj["name"].is<const char*>()) { err = "name is required"; return false; }
  r.name = cleanName(obj["name"].as<const char*>(), false, &err);
  if (r.name.empty()) return false;

  if (!obj["brightness"].isNull()) {
    if (!obj["brightness"].is<int>()) { err = "brightness must be 0-100"; return false; }
    r.brightness = obj["brightness"].as<int>();
    if (r.brightness < 0 || r.brightness > 100) { err = "brightness must be 0-100"; return false; }
  }

  if (!obj["kind"].is<const char*>()) { err = "kind is required"; return false; }
  r.kind = obj["kind"].as<const char*>();

  if (r.kind == "color") {
    if (!obj["color"].is<const char*>() || !melk::normalizeHex(obj["color"].as<const char*>(), r.color)) {
      err = "valid hex color required"; return false;
    }
  } else if (r.kind == "effect") {
    if (!obj["effect"].is<int>()) { err = "effect code required"; return false; }
    r.effect = obj["effect"].as<int>();
    if (!isValidEffectCode(r.effect)) { err = "unknown effect code"; return false; }
    r.speed = obj["speed"].is<int>() ? obj["speed"].as<int>() : 50;
    if (r.speed < 0 || r.speed > 100) { err = "speed must be 0-100"; return false; }
  } else if (r.kind == "pattern") {
    if (!obj["colors"].is<JsonArrayConst>()) { err = "colors array required"; return false; }
    for (JsonVariantConst v : obj["colors"].as<JsonArrayConst>()) {
      if (!v.is<const char*>()) { err = "bad color"; return false; }
      std::string norm;
      if (!melk::normalizeHex(v.as<const char*>(), norm)) { err = "bad hex color"; return false; }
      r.colors.push_back(norm);
    }
    if ((int)r.colors.size() < melk::DIY_MIN_COLORS || (int)r.colors.size() > melk::DIY_MAX_COLORS) {
      err = "pattern needs 10-30 colors"; return false;
    }
    r.mode = obj["mode"].is<int>() ? obj["mode"].as<int>() : 3;
    if (!melk::isValidDiyMode(r.mode)) { err = "invalid mode"; return false; }
    r.gradient = obj["gradient"].is<int>() ? obj["gradient"].as<int>() : 0;
    if (!melk::isValidDiyGradient(r.gradient)) { err = "invalid gradient"; return false; }
    r.speed = obj["speed"].is<int>() ? obj["speed"].as<int>() : 50;
    if (r.speed < 0 || r.speed > 100) { err = "speed must be 0-100"; return false; }
    if (!obj["sections_limit"].isNull()) {
      if (!obj["sections_limit"].is<int>()) { err = "sections_limit must be 1-255"; return false; }
      r.sections_limit = obj["sections_limit"].as<int>();
      if (r.sections_limit < 1 || r.sections_limit > melk::DIY_MAX_SECTIONS) { err = "sections_limit must be 1-255"; return false; }
    }
  } else if (r.kind == "twinkle") {
    if (!parseTwinkleCfg(obj, r.twinkle, err)) return false;
  } else {
    err = "unknown routine kind";
    return false;
  }
  out = r;
  return true;
}

inline void writeRoutine(JsonObject obj, const Routine& r) {
  obj["id"] = r.id;
  obj["name"] = r.name;
  obj["kind"] = r.kind;
  if (r.brightness >= 0) obj["brightness"] = r.brightness;
  if (r.kind == "color") {
    obj["color"] = r.color;
  } else if (r.kind == "effect") {
    obj["effect"] = r.effect;
    obj["speed"] = r.speed;
  } else if (r.kind == "pattern") {
    JsonArray cols = obj["colors"].to<JsonArray>();
    for (const auto& c : r.colors) cols.add(c);
    obj["mode"] = r.mode;
    obj["gradient"] = r.gradient;
    obj["speed"] = r.speed;
    if (r.sections_limit > 0) obj["sections_limit"] = r.sections_limit;
  } else if (r.kind == "twinkle") {
    writeTwinkleCfg(obj, r.twinkle);
  }
}

inline void loadRoutines(std::vector<Routine>& out) {
  out.clear();
  if (!LittleFS.exists(ROUTINES_PATH)) return;
  File f = LittleFS.open(ROUTINES_PATH, "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f) == DeserializationError::Ok && doc["routines"].is<JsonArray>()) {
    for (JsonVariant v : doc["routines"].as<JsonArray>()) {
      if (!v.is<JsonObject>()) continue;
      Routine r; std::string err;
      if (parseRoutine(v.as<JsonObject>(), r, err, true)) out.push_back(r);
    }
  }
  f.close();
}

inline bool saveRoutines(const std::vector<Routine>& list) {
  JsonDocument doc;
  JsonArray arr = doc["routines"].to<JsonArray>();
  for (const auto& r : list) writeRoutine(arr.add<JsonObject>(), r);
  return atomicWrite(ROUTINES_PATH, doc);
}

inline bool parseStep(JsonObjectConst obj, ScheduleStep& out, std::string& err, bool requireId = false) {
  ScheduleStep s;
  if (requireId) {
    if (!obj["id"].is<const char*>() || !isAlnumId(obj["id"].as<const char*>())) { err = "bad id"; return false; }
    s.id = obj["id"].as<const char*>();
  }
  if (obj["name"].is<const char*>()) {
    s.name = cleanName(obj["name"].as<const char*>(), true, &err);
    if (!err.empty()) return false;
  }
  s.enabled = obj["enabled"].is<bool>() ? obj["enabled"].as<bool>() : true;

  if (obj["days"].is<JsonArrayConst>()) {
    s.days.clear();
    bool seen[7] = {false};
    for (JsonVariantConst v : obj["days"].as<JsonArrayConst>()) {
      if (!v.is<int>()) { err = "days must be integers 0-6"; return false; }
      int d = v.as<int>();
      if (d < 0 || d > 6) { err = "days must be 0-6"; return false; }
      if (seen[d]) { err = "days must not repeat"; return false; }
      seen[d] = true;
      s.days.push_back(d);
    }
    if (s.days.empty()) { err = "pick at least one day"; return false; }
    std::sort(s.days.begin(), s.days.end());
  }

  if (!obj["trigger"].is<JsonObjectConst>()) { err = "trigger is required"; return false; }
  JsonObjectConst trig = obj["trigger"].as<JsonObjectConst>();
  if (!trig["type"].is<const char*>()) { err = "trigger.type required"; return false; }
  s.trigger_type = trig["type"].as<const char*>();
  if (s.trigger_type == "time") {
    if (!trig["time"].is<const char*>()) { err = "trigger.time required"; return false; }
    std::string t = trig["time"].as<const char*>();
    if (t.size() != 5 || t[2] != ':' || !std::isdigit((unsigned char)t[0]) || !std::isdigit((unsigned char)t[1]) ||
        !std::isdigit((unsigned char)t[3]) || !std::isdigit((unsigned char)t[4])) {
      err = "time must be HH:MM (24-hour)"; return false;
    }
    int hh = (t[0] - '0') * 10 + (t[1] - '0');
    int mm = (t[3] - '0') * 10 + (t[4] - '0');
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) { err = "time must be HH:MM (24-hour)"; return false; }
    s.trigger_time = t;
    s.offset_min = 0;
  } else if (s.trigger_type == "sunrise" || s.trigger_type == "sunset") {
    s.offset_min = trig["offset_min"].is<int>() ? trig["offset_min"].as<int>() : 0;
    if (s.offset_min < -720 || s.offset_min > 720) { err = "offset_min must be -720..720"; return false; }
  } else {
    err = "unknown trigger type"; return false;
  }

  if (!obj["action"].is<JsonObjectConst>()) { err = "action is required"; return false; }
  JsonObjectConst act = obj["action"].as<JsonObjectConst>();
  if (!act["type"].is<const char*>()) { err = "action.type required"; return false; }
  s.action_type = act["type"].as<const char*>();
  if (s.action_type == "routine") {
    if (!act["routine_id"].is<const char*>() || !isAlnumId(act["routine_id"].as<const char*>())) {
      err = "a routine action needs a routine_id"; return false;
    }
    s.routine_id = act["routine_id"].as<const char*>();
  } else if (s.action_type != "on" && s.action_type != "off") {
    err = "unknown action type"; return false;
  }

  if (!obj["brightness"].isNull()) {
    if (!obj["brightness"].is<int>()) { err = "brightness must be 0-100"; return false; }
    s.brightness = obj["brightness"].as<int>();
    if (s.brightness < 0 || s.brightness > 100) { err = "brightness must be 0-100"; return false; }
    if (s.action_type == "off") { err = "brightness can't be set with an Off action"; return false; }
  }

  out = s;
  return true;
}

inline void writeStepBase(JsonObject obj, const ScheduleStep& s) {
  obj["id"] = s.id;
  obj["name"] = s.name;
  obj["enabled"] = s.enabled;
  JsonArray days = obj["days"].to<JsonArray>();
  for (int d : s.days) days.add(d);
  JsonObject trig = obj["trigger"].to<JsonObject>();
  trig["type"] = s.trigger_type;
  if (s.trigger_type == "time") trig["time"] = s.trigger_time;
  else trig["offset_min"] = s.offset_min;
  JsonObject act = obj["action"].to<JsonObject>();
  act["type"] = s.action_type;
  if (s.action_type == "routine") act["routine_id"] = s.routine_id;
  if (s.brightness >= 0) obj["brightness"] = s.brightness;
}

inline void loadSchedule(std::vector<ScheduleStep>& out) {
  out.clear();
  if (!LittleFS.exists(SCHEDULE_PATH)) return;
  File f = LittleFS.open(SCHEDULE_PATH, "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f) == DeserializationError::Ok && doc["steps"].is<JsonArray>()) {
    for (JsonVariant v : doc["steps"].as<JsonArray>()) {
      if (!v.is<JsonObject>()) continue;
      ScheduleStep s; std::string err;
      if (parseStep(v.as<JsonObject>(), s, err, true)) out.push_back(s);
    }
  }
  f.close();
}

inline bool saveSchedule(const std::vector<ScheduleStep>& list) {
  JsonDocument doc;
  JsonArray arr = doc["steps"].to<JsonArray>();
  for (const auto& s : list) writeStepBase(arr.add<JsonObject>(), s);
  return atomicWrite(SCHEDULE_PATH, doc);
}

} // namespace storage
