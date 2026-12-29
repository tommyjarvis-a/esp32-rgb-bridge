#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
// Connection log: a small ring buffer kept in RAM only.
// It records Bluetooth connect / drop / scan failures, failed writes, dropped commands and each boot.
// Nothing is written to flash, so saved settings, routines and the schedule are never touched.
// The log is lost on restart; the first line after a restart is the boot line, with the reset reason.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_system.h>
#include <string>
#include "bridge_types.h"

namespace connlog {

static constexpr size_t CAPACITY = 80;     // entries kept; oldest is overwritten after this
static constexpr size_t MSG_LEN = 112;     // max message length including terminator

struct Entry {
  uint32_t seq;
  uint32_t ms;          // millis() at the (latest) occurrence
  int64_t epoch;        // wall-clock time if NTP had synced, else 0
  uint16_t count;       // repeats of the same event, collapsed into one line
  char kind[12];
  char msg[MSG_LEN];
};

inline Entry gEntries[CAPACITY];
inline size_t gHead = 0;        // next write index
inline size_t gCount = 0;
inline uint32_t gSeq = 0;
inline uint32_t gOverwritten = 0;
inline SemaphoreHandle_t gMtx = nullptr;

inline void begin() { if (!gMtx) gMtx = xSemaphoreCreateMutex(); }
inline void lock() { if (gMtx) xSemaphoreTake(gMtx, portMAX_DELAY); }
inline void unlock() { if (gMtx) xSemaphoreGive(gMtx); }

// kind: boot | connect | drop | scan | write | dropped | note
inline void add(const char* kind, const std::string& msg) {
  lock();
  if (gCount > 0) {
    Entry& last = gEntries[(gHead + CAPACITY - 1) % CAPACITY];
    if (strncmp(last.kind, kind, sizeof(last.kind) - 1) == 0 && strncmp(last.msg, msg.c_str(), MSG_LEN - 1) == 0) {
      if (last.count < 65535) last.count++;
      last.ms = millis();
      last.epoch = timeSynced() ? (int64_t)time(nullptr) : 0;
      unlock();
      return;
    }
  }
  Entry& e = gEntries[gHead];
  e.seq = ++gSeq;
  e.ms = millis();
  e.epoch = timeSynced() ? (int64_t)time(nullptr) : 0;
  e.count = 1;
  strncpy(e.kind, kind, sizeof(e.kind) - 1); e.kind[sizeof(e.kind) - 1] = 0;
  strncpy(e.msg, msg.c_str(), MSG_LEN - 1); e.msg[MSG_LEN - 1] = 0;
  gHead = (gHead + 1) % CAPACITY;
  if (gCount < CAPACITY) gCount++; else gOverwritten++;
  unlock();
}

inline const char* resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "software restart (reboot or update)";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_BROWNOUT: return "brownout (power dip)";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_USB: return "USB reset";
    case ESP_RST_JTAG: return "JTAG reset";
    case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
    default: return "unknown";
  }
}

inline void boot() {
  begin();
  add("boot", std::string("ESP32 started: ") + resetReasonText(esp_reset_reason()) + ". Log cleared by the restart.");
}

inline void writeJson(JsonObject obj) {
  lock();
  obj["storage"] = "ram";
  obj["clears_on_restart"] = true;
  obj["capacity"] = (int)CAPACITY;
  obj["count"] = (int)gCount;
  obj["overwritten"] = gOverwritten;
  obj["uptime_ms"] = millis();
  bool synced = timeSynced();
  obj["time_synced"] = synced;
  if (synced) obj["now"] = fmtIsoLocal(time(nullptr)); else obj["now"] = nullptr;
  JsonArray arr = obj["entries"].to<JsonArray>();
  size_t start = (gHead + CAPACITY - gCount) % CAPACITY;   // oldest first
  for (size_t i = 0; i < gCount; i++) {
    const Entry& e = gEntries[(start + i) % CAPACITY];
    JsonObject o = arr.add<JsonObject>();
    o["seq"] = e.seq;
    o["uptime_ms"] = e.ms;
    if (e.epoch > 0) o["at"] = fmtIsoLocal((time_t)e.epoch); else o["at"] = nullptr;
    o["kind"] = e.kind;
    o["message"] = e.msg;
    o["count"] = e.count;
  }
  unlock();
}

}  // namespace connlog
