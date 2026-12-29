#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <ArduinoJson.h>
#include <map>
#include <vector>
#include <string>
#include <ctime>
#include "bridge_types.h"
#include "sun_calc.h"

class BoardScheduler {
public:
  std::function<std::string()> linkState;
  std::function<const Routine*(const std::string&)> findRoutine;
  std::function<bool(const ScheduleStep&, const std::string& reason, std::string& resultOut)> executeStep;
  std::function<void()> requestPrestepReconnect;
  std::function<void(const char*, const std::string&)> onEvent;

  std::vector<ScheduleStep>* steps = nullptr;
  AppSettings* settings = nullptr;

  static std::string describeTrigger(const ScheduleStep& s) {
    if (s.trigger_type == "time") return s.trigger_time;
    std::string base = (s.trigger_type == "sunrise") ? "Sunrise" : "Sunset";
    if (s.offset_min == 0) return base;
    char buf[32];
    snprintf(buf, sizeof(buf), "%s %+d min", base.c_str(), s.offset_min);
    return std::string(buf);
  }

  static bool dayInList(int pyWday, const std::vector<int>& days) {
    for (int d : days) if (d == pyWday) return true;
    return false;
  }

  bool occurrenceOnDay(const ScheduleStep& s, int year, int month, int day, time_t& outUtc) const {
    struct tm tmDay{};
    tmDay.tm_year = year - 1900;
    tmDay.tm_mon = month - 1;
    tmDay.tm_mday = day;
    tmDay.tm_hour = 12;
    tmDay.tm_isdst = -1;
    time_t noon = mktime(&tmDay);
    struct tm lt;
    localtime_r(&noon, &lt);
    if (!dayInList(pyWeekday(lt), s.days)) return false;

    if (s.trigger_type == "time") {
      int hh = (s.trigger_time[0] - '0') * 10 + (s.trigger_time[1] - '0');
      int mm = (s.trigger_time[3] - '0') * 10 + (s.trigger_time[4] - '0');
      struct tm w{};
      w.tm_year = year - 1900;
      w.tm_mon = month - 1;
      w.tm_mday = day;
      w.tm_hour = hh;
      w.tm_min = mm;
      w.tm_sec = 0;
      w.tm_isdst = -1;
      outUtc = mktime(&w);
      return true;
    }

    bool isSunrise = (s.trigger_type == "sunrise");
    time_t baseUtc = 0;
    if (!suncalc::calcSunUtc(year, month, day, settings->location.lat, settings->location.lon, isSunrise, baseUtc)) {
      return false;
    }
    time_t at = baseUtc + (time_t)s.offset_min * 60;
    // Round to nearest minute like schedule.py
    time_t rem = at % 60;
    if (rem < 0) rem += 60;
    outUtc = (rem < 30) ? (at - rem) : (at + (60 - rem));
    return true;
  }

  bool nextRun(const ScheduleStep& s, time_t now, time_t& outUtc) const {
    if (!s.enabled || !timeSynced()) return false;
    struct tm lt;
    localtime_r(&now, &lt);
    bool found = false;
    time_t best = 0;
    for (int d = -1; d <= 8; d++) {
      struct tm probe = lt;
      probe.tm_mday += d;
      probe.tm_hour = 12;
      probe.tm_min = 0;
      probe.tm_sec = 0;
      probe.tm_isdst = -1;
      time_t pEpoch = mktime(&probe);
      struct tm pLt;
      localtime_r(&pEpoch, &pLt);
      time_t occ = 0;
      if (occurrenceOnDay(s, pLt.tm_year + 1900, pLt.tm_mon + 1, pLt.tm_mday, occ)) {
        if (occ > now && (!found || occ < best)) {
          best = occ;
          found = true;
        }
      }
    }
    if (found) outUtc = best;
    return found;
  }

  bool isUsable(const ScheduleStep& s) const {
    if (s.action_type != "routine") return true;
    return findRoutine && findRoutine(s.routine_id) != nullptr;
  }

  bool desiredStep(time_t now, ScheduleStep& outStep, time_t& outAt) const {
    if (!steps || !timeSynced()) return false;
    struct tm lt;
    localtime_r(&now, &lt);
    bool found = false;
    time_t bestAt = 0;
    const ScheduleStep* best = nullptr;
    for (const auto& s : *steps) {
      if (!s.enabled || !isUsable(s)) continue;
      for (int d = -1; d <= 1; d++) {
        struct tm probe = lt;
        probe.tm_mday += d;
        probe.tm_hour = 12;
        probe.tm_isdst = -1;
        time_t pEpoch = mktime(&probe);
        struct tm pLt;
        localtime_r(&pEpoch, &pLt);
        time_t occ = 0;
        if (occurrenceOnDay(s, pLt.tm_year + 1900, pLt.tm_mon + 1, pLt.tm_mday, occ)) {
          if (occ <= now && (!found || occ > bestAt)) {
            bestAt = occ;
            best = &s;
            found = true;
          }
        }
      }
    }
    if (found && best) {
      outStep = *best;
      outAt = bestAt;
      return true;
    }
    return false;
  }

  void touched(const std::string& sid) {
    if (timeSynced()) lastFired_[sid] = time(nullptr);
  }

  void onReleased() {
    hasPending_ = false;
    pendingStartup_ = false;
  }

  // Like schedule.py Scheduler.start_up: at the first time sync after boot, never replay missed
  // runs, but hold the current desired state (latest enabled, usable step at or before now) and
  // apply it once when the link is connected.
  void startUp(time_t now) {
    lastCheck_ = now;
    for (const auto& s : *steps) lastFired_[s.id] = now;
    ScheduleStep dStep;
    time_t dAt = 0;
    if (desiredStep(now, dStep, dAt)) {
      hasPending_ = true;
      pendingAt_ = dAt;
      pendingStartup_ = true;
      if (linkState && linkState() == "connected") onConnected();
    } else {
    }
  }

  void onConnected() {
    if (!hasPending_ || !timeSynced()) return;
    hasPending_ = false;
    bool wasStartup = pendingStartup_;
    pendingStartup_ = false;
    ScheduleStep dStep;
    time_t dAt = 0;
    if (!desiredStep(time(nullptr), dStep, dAt) || dAt < pendingAt_) return;
    fireStep(dStep, dAt, wasStartup ? "start-up: current desired state"
                                         : "current desired state, applied on reconnect");
  }

  std::string runNow(const ScheduleStep& s) {
    return fireStep(s, timeSynced() ? time(nullptr) : 0, "manual run");
  }

  void tick() {
    if (!steps || !settings || !timeSynced()) return;
    if (millis() - lastTickMs_ < 5000u) return;
    lastTickMs_ = millis();

    time_t now = time(nullptr);
    if (lastCheck_ == 0) {
      startUp(now);
      return;
    }
    time_t last = lastCheck_;
    lastCheck_ = now;
    if (now <= last) return;

    struct Due { time_t at; const ScheduleStep* step; };
    std::vector<Due> due;
    struct tm lt;
    localtime_r(&now, &lt);

    for (const auto& s : *steps) {
      if (!s.enabled) continue;
      time_t floorT = last;
      auto it = lastFired_.find(s.id);
      if (it != lastFired_.end() && it->second > floorT) floorT = it->second;
      for (int d = -1; d <= 1; d++) {
        struct tm probe = lt;
        probe.tm_mday += d;
        probe.tm_hour = 12;
        probe.tm_isdst = -1;
        time_t pEpoch = mktime(&probe);
        struct tm pLt;
        localtime_r(&pEpoch, &pLt);
        time_t occ = 0;
        if (occurrenceOnDay(s, pLt.tm_year + 1900, pLt.tm_mon + 1, pLt.tm_mday, occ)) {
          if (occ > floorT && occ <= now) due.push_back({occ, &s});
        }
      }
    }

    if (!due.empty()) {
      std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) { return a.at < b.at; });
      if ((now - last) > 90) {
        // Clock jump / gap > 90s: only run the latest due step
        for (const auto& d : due) lastFired_[d.step->id] = d.at;
        fireStep(*due.back().step, due.back().at, "catch-up after gap");
      } else {
        for (const auto& d : due) fireStep(*d.step, d.at, "on time");
      }
    }

    // Pre-step reconnect if link is unavailable (never overrides Released)
    if (linkState && linkState() == "unavailable" && requestPrestepReconnect) {
      for (const auto& s : *steps) {
        time_t nr = 0;
        if (nextRun(s, now, nr) && (nr - now) <= settings->prestep_lead_s) {
          requestPrestepReconnect();
          break;
        }
      }
    }
  }

  void writeStepViewJson(JsonObject obj, const ScheduleStep& s) const {
    storage::writeStepBase(obj, s);
    time_t nr = 0;
    if (timeSynced() && nextRun(s, time(nullptr), nr)) {
      obj["next_run"] = fmtIsoLocal(nr);
      obj["next_run_label"] = fmtNextRunLabel(nr);
    } else {
      obj["next_run"] = nullptr;
      obj["next_run_label"] = nullptr;
    }
    obj["trigger_label"] = describeTrigger(s);
    if (s.action_type == "routine" && !isUsable(s)) {
      obj["warning"] = "Saved routine was deleted; pick another routine";
    } else {
      obj["warning"] = nullptr;
    }
  }

  void writePrestepJson(JsonObject obj) const {
    obj["lead_s"] = settings ? settings->prestep_lead_s : 60;
    obj["active"] = false;
    obj["next_step"] = nullptr;
  }

  void writeViewJson(JsonObject obj, const char* releasedNote) const {
    JsonObject loc = obj["location"].to<JsonObject>();
    loc["name"] = settings->location.name;
    loc["lat"] = settings->location.lat;
    loc["lon"] = settings->location.lon;
    obj["timezone"] = TZ_NAME;

    bool synced = timeSynced();
    time_t now = synced ? time(nullptr) : 0;
    if (synced) obj["now"] = fmtIsoLocal(now);
    else obj["now"] = nullptr;

    JsonObject today = obj["today"].to<JsonObject>();
    if (synced) {
      struct tm lt;
      localtime_r(&now, &lt);
      time_t sr = 0, ss = 0;
      if (suncalc::calcSunUtc(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                              settings->location.lat, settings->location.lon, true, sr)) {
        today["sunrise"] = fmtHHMM(sr);
      } else today["sunrise"] = nullptr;
      if (suncalc::calcSunUtc(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                              settings->location.lat, settings->location.lon, false, ss)) {
        today["sunset"] = fmtHHMM(ss);
      } else today["sunset"] = nullptr;
    } else {
      today["sunrise"] = nullptr;
      today["sunset"] = nullptr;
    }

    JsonArray arr = obj["steps"].to<JsonArray>();
    if (steps) {
      for (const auto& s : *steps) writeStepViewJson(arr.add<JsonObject>(), s);
    }

    JsonArray hist = obj["history"].to<JsonArray>();
    for (const auto& h : history_) {
      JsonObject ho = hist.add<JsonObject>();
      ho["at"] = h.at;
      ho["step_id"] = h.step_id;
      ho["name"] = h.name;
      ho["result"] = h.result;
      ho["reason"] = h.reason;
    }

    obj["pending"] = hasPending_;
    ScheduleStep dStep;
    time_t dAt = 0;
    if (synced && desiredStep(now, dStep, dAt)) {
      JsonObject d = obj["desired"].to<JsonObject>();
      d["id"] = dStep.id;
      d["name"] = dStep.name.empty() ? describeTrigger(dStep) : dStep.name;
      d["at"] = fmtHHMM(dAt);
    } else {
      obj["desired"] = nullptr;
    }

    if (!synced) obj["warning"] = "Waiting for NTP time sync...";
    else obj["warning"] = nullptr;

    writePrestepJson(obj["prestep"].to<JsonObject>());
    if (releasedNote) obj["released_note"] = releasedNote;
    else obj["released_note"] = nullptr;
  }

  const HistoryEntry* latestHistory() const {
    return history_.empty() ? nullptr : &history_.front();
  }

private:
  std::map<std::string, time_t> lastFired_;
  std::vector<HistoryEntry> history_;
  time_t lastCheck_ = 0;
  uint32_t lastTickMs_ = 0;
  bool hasPending_ = false;
  bool pendingStartup_ = false;
  time_t pendingAt_ = 0;

  std::string fireStep(const ScheduleStep& s, time_t at, const std::string& reason) {
    if (at > 0) lastFired_[s.id] = at;
    std::string st = linkState ? linkState() : "released";
    std::string label = s.name.empty() ? describeTrigger(s) : s.name;
    std::string res;

    if (st == "released") {
      hasPending_ = true;
      pendingAt_ = at;
      res = "held (released)";
    } else if (st != "connected") {
      hasPending_ = true;
      pendingAt_ = at;
      res = "held (disconnected)";
    } else if (executeStep) {
      executeStep(s, reason, res);
    } else {
      res = "error";
    }

    HistoryEntry he;
    he.at = timeSynced() ? fmtIsoLocal(time(nullptr)) : "";
    he.step_id = s.id;
    he.name = label;
    he.result = res;
    he.reason = reason;
    history_.insert(history_.begin(), he);
    if (history_.size() > 20) history_.resize(20);

    if (onEvent) {
      JsonDocument doc;
      doc["type"] = "schedule";
      doc["step_id"] = s.id;
      doc["name"] = label;
      doc["result"] = res;
      std::string out;
      serializeJson(doc, out);
      onEvent("schedule", out);
    }
    return res;
  }
};
