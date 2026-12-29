#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <ArduinoJson.h>
#include <cmath>
#include <vector>
#include <string>
#include "bridge_types.h"
#include "melk_packets.h"
#include "ble_controller.h"

class TwinkleEngine {
public:
  static constexpr const char* KEY = "twinkle";

  std::function<int()> getTotalPixels;
  std::function<std::string(const std::string&)> colorOut;
  std::function<void(const char*, const std::string&)> onEvent;

  static int framesPerUpload(int n) { return (n + 1) / 2 + 3; }

  static double minIntervalSec(int n) {
    double raw = framesPerUpload(n) * (SPACING_MS / 1000.0) * 1.2 + 0.10;
    return std::ceil(raw * 20.0) / 20.0;
  }

  void bind(BleController* ble) { ble_ = ble; }

  bool isRunning() const { return running_; }

  void start(const TwinkleCfg& cfg) {
    if (ble_) ble_->discardKey(KEY);
    cfg_ = cfg;
    cfg_.valid = true;
    double floorS = minIntervalSec(cfg_.n);
    double wantS = cfg_.interval_ms / 1000.0;
    intervalS_ = wantS > floorS ? wantS : floorS;
    intervalMs_ = (uint32_t)std::lround(intervalS_ * 1000.0);
    ticks_ = skippedBusy_ = pausedTicks_ = 0;
    stoppedReason_.clear();
    running_ = true;
    lastTickMs_ = 0; // trigger immediately
    publish();
  }

  bool stop(const std::string& reason = "stopped") {
    if (ble_) ble_->discardKey(KEY);
    bool was = running_;
    running_ = false;
    if (was) {
      stoppedReason_ = reason;
      publish();
    }
    return was;
  }

  void tick() {
    if (!running_ || !ble_) return;
    if (lastTickMs_ != 0 && (millis() - lastTickMs_) < intervalMs_) return;
    lastTickMs_ = millis();

    std::string st = ble_->state();
    if (st == "released") {
      stop("stopped: controller released");
      return;
    }
    if (st != "connected") {
      pausedTicks_++;
      return;
    }
    if (ble_->hasQueuedKey(KEY)) {
      skippedBusy_++;
      return;
    }

    // Build base colors
    int n = cfg_.n;
    std::vector<std::string> base(n);
    if ((int)cfg_.grid.size() == n) {
      base = cfg_.grid;
    } else {
      for (int i = 0; i < n; i++) base[i] = cfg_.base_colors[i % cfg_.base_colors.size()];
    }

    // Pick k random distinct indices
    int k = (int)std::lround((double)n * cfg_.fraction / 100.0);
    if (k < 1) k = 1;
    if (k > n) k = n;
    std::vector<int> idx(n);
    for (int i = 0; i < n; i++) idx[i] = i;
    for (int i = 0; i < k; i++) {
      int j = i + (int)(esp_random() % (uint32_t)(n - i));
      std::swap(idx[i], idx[j]);
    }

    std::vector<melk::RGB> cols(n);
    for (int i = 0; i < n; i++) melk::parseHexColor(base[i], cols[i]);

    melk::RGB flashRgb{255, 255, 255};
    melk::parseHexColor(cfg_.flash_color, flashRgb);
    for (int i = 0; i < k; i++) {
      int p = idx[i];
      if (cfg_.effect == "flash") {
        cols[p] = flashRgb;
      } else {
        cols[p].r = (uint8_t)std::lround(cols[p].r * cfg_.dim_level / 100.0);
        cols[p].g = (uint8_t)std::lround(cols[p].g * cfg_.dim_level / 100.0);
        cols[p].b = (uint8_t)std::lround(cols[p].b * cfg_.dim_level / 100.0);
      }
    }

    std::vector<melk::Frame9> frames;
    int totalPx = getTotalPixels ? getTotalPixels() : melk::DEFAULT_TOTAL_PIXELS;
    if (melk::buildDiyFrames(totalPx, 0, 0, 100, cols, 0, frames)) {
      int httpErr = 0; std::string errMsg;
      if (ble_->enqueue(std::move(frames), KEY, "twinkle", httpErr, errMsg)) {
        ticks_++;
      } else if (httpErr == 409) {
        stop("stopped: " + errMsg);
      }
    }
  }

  void writeStatusJson(JsonObject obj) const {
    obj["running"] = running_;
    if (cfg_.valid) {
      storage::writeTwinkleCfg(obj["settings"].to<JsonObject>(), cfg_);
      obj["n"] = cfg_.n;
      JsonArray sbc = obj["sent_base_colors"].to<JsonArray>();
      for (const auto& c : cfg_.base_colors) sbc.add(colorOut ? colorOut(c) : c);
      obj["sent_flash_color"] = colorOut ? colorOut(cfg_.flash_color) : cfg_.flash_color;
    } else {
      obj["settings"] = nullptr;
      obj["n"] = nullptr;
      obj["sent_base_colors"] = nullptr;
      obj["sent_flash_color"] = nullptr;
    }
    if (running_) obj["interval_s"] = std::round(intervalS_ * 1000.0) / 1000.0;
    else obj["interval_s"] = nullptr;
    JsonObject mi = obj["min_interval_s"].to<JsonObject>();
    for (int i = 10; i <= 30; i++) {
      mi[String(i)] = std::round(minIntervalSec(i) * 1000.0) / 1000.0;
    }
    obj["ticks"] = ticks_;
    obj["skipped_busy"] = skippedBusy_;
    obj["paused_ticks"] = pausedTicks_;
    obj["stopped_reason"] = running_ ? "" : stoppedReason_;
  }

  void publish() {
    if (!onEvent) return;
    JsonDocument doc;
    doc["type"] = "twinkle";
    writeStatusJson(doc.as<JsonObject>());
    std::string out;
    serializeJson(doc, out);
    onEvent("twinkle", out);
  }

private:
  BleController* ble_ = nullptr;
  TwinkleCfg cfg_;
  bool running_ = false;
  double intervalS_ = 0.0;
  uint32_t intervalMs_ = 1500;
  uint32_t lastTickMs_ = 0;
  uint32_t ticks_ = 0;
  uint32_t skippedBusy_ = 0;
  uint32_t pausedTicks_ = 0;
  std::string stoppedReason_;
};
