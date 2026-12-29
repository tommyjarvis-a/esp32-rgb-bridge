#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <BLE.h>
#include <ArduinoJson.h>
#include <functional>
#include <Preferences.h>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "bridge_types.h"
#include "melk_packets.h"
#include "melk_color.h"
#include "conn_log.h"

class BleController {
public:
  

  struct Group {
    std::string key;
    std::string label;
    std::vector<melk::Frame9> frames;
    size_t nextIdx = 0;
  };

  struct ReleaseHold {
    std::string mode; // "" | "timed" | "until_reconnect"
    uint32_t untilMs = 0;
    time_t untilEpoch = 0;
  };

  std::function<void(const char* eventType, const std::string& json)> onEvent;
  std::function<void()> onConnected;
  std::function<bool()> isVividEnabled;

  void begin() {
    mtx_ = xSemaphoreCreateRecursiveMutex();
    gScanOwner = mtx_;
    bootId_ = genHexId();
    loadPaired();
    BTStatus st = BLE.begin("rgb-esp32-bridge");
    if (!st) Serial.printf("[BLE] Bluetooth initialization failed: %s\n", st.toString());
    // Auto-connect after boot / power cut. A manual Release or
    // Disconnect is not persisted, so after a reboot the board connects again. It keeps retrying
    // with backoff while the lights can't be reached.
    state_ = "connecting";
    message_ = "Connecting to MELK-OF21...";
    desiredConnected_ = true;
    releaseHold_ = ReleaseHold{};
  }

  std::string state() const {
    lock();
    std::string s = state_;
    unlock();
    return s;
  }

  bool isConnected() const {
    lock();
    bool ok = (state_ == "connected" && client_ && client_.isConnected() && fff3_);
    unlock();
    return ok;
  }

  uint32_t packetsSent() const {
    lock();
    uint32_t n = packetsSent_;
    unlock();
    return n;
  }

  bool hasQueuedKey(const std::string& key) const {
    lock();
    bool found = false;
    for (const auto& g : queue_) {
      if (g.key == key) { found = true; break; }
    }
    unlock();
    return found;
  }

  void discardKey(const std::string& key) {
    lock();
    for (auto it = queue_.begin(); it != queue_.end(); ) {
      if (it->key == key && it->nextIdx == 0) it = queue_.erase(it);
      else ++it;
    }
    unlock();
  }

  void requestConnect() {
    lock();
    releaseHold_ = ReleaseHold{};
    desiredConnected_ = true;
    forceReconnect_ = false;
    attempts_ = 0;
    nextRetryMs_ = 0;
    if (state_ != "connected") {
      setStateLocked("connecting", "Connecting to MELK-OF21...");
    }
    unlock();
    publishStatus();
  }

  void requestReconnect() {
    lock();
    releaseHold_ = ReleaseHold{};
    desiredConnected_ = true;
    forceReconnect_ = true;
    forcedReconnects_++;
    lastForcedReason_ = "Reconnect requested";
    connlog::add("note", "Reconnect requested");
    attempts_ = 0;
    nextRetryMs_ = 0;
    setStateLocked("connecting", "Reconnecting to MELK-OF21...");
    unlock();
    publishStatus();
  }

  void requestRelease(int forSeconds = 0) {
    lock();
    desiredConnected_ = false;
    forceReconnect_ = false;
    disconnectRequested_ = true;
    connlog::add("note", "Release requested; disconnecting from the lights");
    if (!queue_.empty()) {
      dropped_ += queue_.size();
      connlog::add("dropped", "Dropped " + std::to_string(queue_.size()) + " queued command(s) because the controller was released");
      queue_.clear();
    }
    if (forSeconds > 0) {
      releaseHold_.mode = "timed";
      releaseHold_.untilMs = millis() + (uint32_t)forSeconds * 1000u;
      releaseHold_.untilEpoch = timeSynced() ? (time(nullptr) + forSeconds) : 0;
      char buf[96];
      snprintf(buf, sizeof(buf), "Released for %d s — lights free for other apps", forSeconds);
      setStateLocked("released", buf);
    } else {
      releaseHold_.mode = "until_reconnect";
      releaseHold_.untilMs = 0;
      releaseHold_.untilEpoch = 0;
      setStateLocked("released", "Released — lights free for other apps");
    }
    unlock();
    publishStatus();
  }

  // Enqueue frames safely. Returns false on 409 (released) or 422 (unsafe packet).
  bool enqueue(std::vector<melk::Frame9> frames, const std::string& key, const std::string& label,
               int& httpErr, std::string& errMsg) {
    lock();
    if (state_ == "released") {
      httpErr = 409;
      errMsg = "controller released; press Connect first";
      connlog::add("dropped", "Command dropped (" + (label.empty() ? std::string("command") : label) + "): controller released");
      unlock();
      return false;
    }
    if (isVividEnabled && isVividEnabled()) {
      melk::vividFrames(frames);
    }
    for (const auto& f : frames) {
      std::string pe;
      if (!melk::checkPacket(f, &pe)) {
        httpErr = 422;
        errMsg = "refused unsafe packet: " + pe;
        unlock();
        return false;
      }
    }
    if (!key.empty()) {
      for (auto it = queue_.begin(); it != queue_.end(); ) {
        if (it->key == key && it->nextIdx == 0) it = queue_.erase(it);
        else ++it;
      }
    }
    if (queue_.size() >= 32) {
      dropped_++;
      connlog::add("dropped", "Command dropped (" + (queue_.front().label.empty() ? std::string("command") : queue_.front().label) + "): send queue full");
      queue_.pop_front();
    }
    Group g;
    g.key = key;
    g.label = label;
    g.frames = std::move(frames);
    queue_.push_back(std::move(g));
    unlock();
    return true;
  }

  void writeReleaseTimerJson(JsonObject obj) const {
    lock();
    bool active = !releaseHold_.mode.empty();
    obj["active"] = active;
    if (active) obj["mode"] = releaseHold_.mode;
    else obj["mode"] = nullptr;
    if (releaseHold_.mode == "timed") {
      int32_t rem = (int32_t)(releaseHold_.untilMs - millis()) / 1000;
      if (rem < 0) rem = 0;
      obj["remaining_s"] = rem;
      if (releaseHold_.untilEpoch > 0) obj["until"] = fmtIsoLocal(releaseHold_.untilEpoch);
      else obj["until"] = nullptr;
    } else {
      obj["remaining_s"] = nullptr;
      obj["until"] = nullptr;
    }
    unlock();
  }

  void writeStatusJson(JsonObject obj) const {
    lock();
    bool conn = (state_ == "connected" && client_ && client_.isConnected() && fff3_);
    obj["state"] = state_;
    obj["message"] = message_;
    obj["seq"] = seq_;
    obj["boot"] = bootId_;
    obj["attempts"] = attempts_;
    if (state_ == "unavailable" && nextRetryMs_ > millis()) {
      obj["retry_in"] = (int)((nextRetryMs_ - millis() + 999) / 1000);
    } else {
      obj["retry_in"] = 0;
    }
    obj["queued"] = (int)queue_.size();
    obj["packets_sent"] = packetsSent_;
    obj["commands_sent"] = packetsSent_; // backward-compatible field
    obj["ble_connected"] = conn;        // backward-compatible field
    obj["dropped"] = dropped_;
    obj["write_failures"] = writeFailures_;
    obj["down_for"] = (downSinceMs_ > 0 && state_ != "released" && state_ != "connected")
                      ? (double)(millis() - downSinceMs_) / 1000.0 : 0.0;
    obj["keepalive_mode"] = "off";
    obj["keepalives"] = 0;
    obj["wakes"] = 0;
    obj["dark_wakes"] = 0;
    obj["forced_reconnects"] = forcedReconnects_;
    if (lastForcedReason_.empty()) obj["last_forced_reason"] = nullptr;
    else obj["last_forced_reason"] = lastForcedReason_;
    obj["ble_state"] = "powered_on";
    obj["ble_reason"] = "";
    obj["address"] = strlen(CONTROLLER_BLE_ADDRESS) ? String(CONTROLLER_BLE_ADDRESS) : lowerStr(String(discoveredAddr_.c_str()));
    obj["device_warning"] = nullptr;
    if (hasLastLook_) {
      JsonObject ll = obj["last_look"].to<JsonObject>();
      ll["kind"] = lastLookKind_;
      JsonArray cols = ll["colors"].to<JsonArray>();
      for (const auto& c : lastLookColors_) cols.add(c);
    } else {
      obj["last_look"] = nullptr;
    }
    unlock();
  }

  void publishStatus() {
    if (!onEvent) return;
    JsonDocument doc;
    doc["type"] = "status";
    writeStatusJson(doc.as<JsonObject>());
    std::string out;
    serializeJson(doc, out);
    onEvent("status", out);
  }

  // ---- Pairing (saved controller in NVS) ----------------------------------
  // Scanning only listens to advertisements. It never connects and never writes,
  // so no command, blocked or otherwise, is sent to any controller.

  struct ScanHit {
    std::string address;
    std::string name;
    int rssi = 0;
    bool service = false;    // advertises 0000fff0-0000-1000-8000-00805f9b34fb
    bool nameMatch = false;  // name starts with MELK, ELK-BLEDOM or CONTROLLER_NAME_PREFIX
  };

  void requestScan() {
    lock();
    if (pairScanState_ != "running" && pairScanState_ != "requested") pairScanState_ = "requested";
    unlock();
  }

  // Writes {"state": idle|running|done, "devices":[...]}.
  void writeScanJson(JsonObject obj) const {
    lock();
    obj["state"] = (pairScanState_ == "requested") ? "running" : pairScanState_.c_str();
    JsonArray arr = obj["devices"].to<JsonArray>();
    for (const auto& h : scanHits_) {
      JsonObject o = arr.add<JsonObject>();
      o["address"] = h.address;
      o["name"] = h.name;
      o["rssi"] = h.rssi;
      o["service_fff0"] = h.service;
      o["name_match"] = h.nameMatch;
    }
    unlock();
  }

  void writePairedJson(JsonObject obj) const {
    lock();
    obj["saved"] = !savedAddr_.empty();
    if (!savedAddr_.empty()) { obj["address"] = savedAddr_; obj["name"] = savedName_; }
    else { obj["address"] = nullptr; obj["name"] = nullptr; }
    obj["configured_address"] = strlen(CONTROLLER_BLE_ADDRESS) ? CONTROLLER_BLE_ADDRESS : nullptr;
    obj["auto_name_prefix"] = CONTROLLER_NAME_PREFIX;
    unlock();
  }

  // Saves a controller from the last scan. Returns false with err if it was not in that scan.
  bool pairFromScan(const std::string& addressIn, std::string& err) {
    std::string addr = lowerStd(addressIn);
    std::string name;
    lock();
    bool found = false;
    for (const auto& h : scanHits_) if (h.address == addr) { found = true; name = h.name; break; }
    unlock();
    if (!found) { err = "that controller was not in the last scan; scan again and pick from the list"; return false; }
    Preferences p;
    if (!p.begin("rgbpair", false)) { err = "could not open saved settings"; return false; }
    p.putString("addr", addr.c_str());
    p.putString("name", name.c_str());
    p.end();
    lock();
    savedAddr_ = addr;
    savedName_ = name;
    discoveredAddr_.clear();
    unlock();
    connlog::add("note", "Controller selected on the pairing page: " + (name.empty() ? addr : name + " (" + addr + ")"));
    requestReconnect();
    return true;
  }

  void forgetPaired() {
    Preferences p;
    if (p.begin("rgbpair", false)) { p.remove("addr"); p.remove("name"); p.end(); }
    lock();
    bool had = !savedAddr_.empty();
    savedAddr_.clear();
    savedName_.clear();
    discoveredAddr_.clear();
    unlock();
    if (had) connlog::add("note", "Saved controller forgotten; using automatic discovery");
    requestReconnect();
  }

  // Called regularly from loop() (main Arduino task)
  void tick() {
    runPairScanIfRequested();
    // 1. Check timed release expiry
    bool expired = false;
    lock();
    if (releaseHold_.mode == "timed" && (int32_t)(millis() - releaseHold_.untilMs) >= 0) {
      expired = true;
    }
    unlock();
    if (expired) {
      requestConnect();
    }

    // 2. Handle disconnect / force reconnect
    bool doDisc = false;
    bool doForce = false;
    lock();
    if (disconnectRequested_) { doDisc = true; disconnectRequested_ = false; }
    if (forceReconnect_) { doForce = true; forceReconnect_ = false; }
    unlock();
    if (doDisc || doForce) {
      disconnectBle();
    }

    // 3. Detect unexpected BLE link drop when desiredConnected_
    bool wantConn = false;
    lock();
    wantConn = desiredConnected_;
    unlock();

    if (!wantConn) return;

    if (client_ && client_.isConnected() && fff3_) {
      // Link is up! Send at most one frame per SPACING_MS
      if (millis() - lastSendMs_ >= (uint32_t)SPACING_MS) {
        melk::Frame9 frame{};
        bool hasFrame = false;
        std::string label;
        bool finishedGroup = false;
        std::vector<melk::Frame9> completedFrames;

        lock();
        if (!queue_.empty()) {
          auto& g = queue_.front();
          if (g.nextIdx < g.frames.size()) {
            frame = g.frames[g.nextIdx++];
            hasFrame = true;
            label = g.label;
            if (g.nextIdx >= g.frames.size()) {
              finishedGroup = true;
              completedFrames = std::move(g.frames);
              queue_.pop_front();
            }
          } else {
            queue_.pop_front();
          }
        }
        unlock();

        if (hasFrame) {
          // Final safety gate right before BLE write
          if (!melk::checkPacket(frame)) {
            connlog::add("dropped", "Command dropped: refused by the packet safety check");
            return;
          }
          BTStatus st = fff3_.writeValue(frame.data(), melk::PACKET_LEN, false);
          lastSendMs_ = millis();
          if (st) {
            lock();
            packetsSent_++;
            if (finishedGroup) updateLastLookLocked(completedFrames);
            unlock();
            if (finishedGroup) publishStatus();
          } else {
            lock();
            writeFailures_++;
            unlock();
            connlog::add("write", std::string("BLE write failed (") + st.toString() + ") while sending " + (label.empty() ? std::string("a command") : label) + "; dropping the link to reconnect");
            disconnectBle();
            lock();
            downSinceMs_ = millis();
            nextRetryMs_ = millis() + 2000;
            setStateLocked("unavailable", "BLE write failed; retrying...");
            unlock();
            publishStatus();
          }
        }
      }
      return;
    }

    // Link is NOT up, but desiredConnected_ is true
    if (state() == "connected") {
      // Controller dropped idle connection
      {
        char b[112];
        snprintf(b, sizeof(b), "Connection dropped by the lights or the Bluetooth link (was connected %lu s)",
                 (unsigned long)((millis() - connectedAtMs_) / 1000));
        connlog::add("drop", b);
      }
      disconnectBle();
      lock();
      downSinceMs_ = millis();
      nextRetryMs_ = millis() + 2000;
      setStateLocked("unavailable", "Connection dropped; reconnecting...");
      unlock();
      publishStatus();
      return;
    }

    // Attempt connect if retry timer reached
    bool dueConnect = false;
    lock();
    if (desiredConnected_ && (int32_t)(millis() - nextRetryMs_) >= 0) {
      dueConnect = true;
      attempts_++;
      if (downSinceMs_ == 0) downSinceMs_ = millis();
      setStateLocked("connecting", "Scanning for MELK-OF21...");
      scanAttempt_ = attempts_;
    }
    unlock();

    if (dueConnect && pairScanBusy()) {
      // A pairing scan is using the scanner; try to connect on the next tick after it ends.
      lock();
      if (attempts_ > 0) attempts_--;
      nextRetryMs_ = millis() + 500;
      unlock();
    } else if (dueConnect) {
      publishStatus();
      bool ok = connectBle();
      if (ok) {
        lock();
        attempts_ = 0;
        downSinceMs_ = 0;
        releaseHold_ = ReleaseHold{};
        setStateLocked("connected", "Connected to MELK-OF21");
        connectedAtMs_ = millis();
        connlog::add("connect", scanAttempt_ > 1 ? "Connected to MELK-OF21 (after " + std::to_string(scanAttempt_) + " attempts)" : std::string("Connected to MELK-OF21"));
        unlock();
        publishStatus();
        if (onConnected) onConnected();
      } else {
        lock();
        uint32_t backoff = 2000u * (1u << std::min<uint32_t>(attempts_, 4));
        if (backoff > 30000u) backoff = 30000u;
        nextRetryMs_ = millis() + backoff;
        if (desiredConnected_) {
          setStateLocked("unavailable", lastConnectErr_.empty() ? "MELK-OF21 not found" : lastConnectErr_);
          // Same text every time, so repeated identical failures collapse into one line with a repeat count.
          connlog::add("scan", "Connect attempt failed: " + (lastConnectErr_.empty() ? std::string("MELK-OF21 not found") : lastConnectErr_));
        }
        unlock();
        publishStatus();
      }
    }
  }

private:
  mutable SemaphoreHandle_t mtx_ = nullptr;
  BLEClient client_;
  BLERemoteCharacteristic fff3_;
  BLERemoteCharacteristic fff4_;
  static inline BLEAdvertisedDevice targetDev_;
  static inline volatile bool targetFound_ = false;
  static inline std::string discoveredAddr_;
  static inline bool multipleTargets_ = false;
  static inline std::string savedAddr_;        // controller chosen on the pairing page (NVS)
  static inline std::string savedName_;
  static inline std::vector<ScanHit> scanHits_;
  static inline bool scanHitOverflow_ = false;

  std::string pairScanState_ = "idle";   // idle | requested | running | done

  std::string state_ = "released";
  std::string message_;
  std::string bootId_;
  uint32_t seq_ = 0;
  uint32_t attempts_ = 0;
  uint32_t packetsSent_ = 0;
  uint32_t dropped_ = 0;
  uint32_t writeFailures_ = 0;
  uint32_t forcedReconnects_ = 0;
  std::string lastForcedReason_;
  uint32_t downSinceMs_ = 0;
  uint32_t nextRetryMs_ = 0;
  uint32_t lastSendMs_ = 0;
  uint32_t connectedAtMs_ = 0;
  uint32_t scanAttempt_ = 0;
  std::string lastConnectErr_;

  bool desiredConnected_ = false;
  bool disconnectRequested_ = false;
  bool forceReconnect_ = false;
  ReleaseHold releaseHold_;

  std::deque<Group> queue_;
  bool hasLastLook_ = false;
  std::string lastLookKind_;
  std::vector<std::string> lastLookColors_;

  void lock() const { if (mtx_) xSemaphoreTakeRecursive(mtx_, portMAX_DELAY); }
  void unlock() const { if (mtx_) xSemaphoreGiveRecursive(mtx_); }

  void setStateLocked(const std::string& st, const std::string& msg) {
    state_ = st;
    message_ = msg;
    seq_++;
  }

  static String lowerStr(const String& s) { String r = s; r.toLowerCase(); return r; }
  static std::string lowerStd(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

  void loadPaired() {
    Preferences p;
    if (!p.begin("rgbpair", true)) return;
    String a = p.isKey("addr") ? p.getString("addr", "") : String();
    String n = p.isKey("name") ? p.getString("name", "") : String();
    p.end();
    a = lowerStr(a);
    if (a.length() == 17) {
      savedAddr_ = a.c_str();
      savedName_ = n.c_str();
      Serial.printf("[BLE] using saved controller %s\n", savedAddr_.c_str());
    }
  }

  static bool compatibleName(const String& lowerName) {
    if (!lowerName.length()) return false;
    String prefix = lowerStr(String(CONTROLLER_NAME_PREFIX));
    if (prefix.length() && lowerName.startsWith(prefix)) return true;
    return lowerName.startsWith("melk") || lowerName.startsWith("elk-bledom") || lowerName.startsWith("elk-bledo");
  }

  static void onPairScanResult(BLEAdvertisedDevice dev) {
    if (gScanOwner) xSemaphoreTakeRecursive(gScanOwner, portMAX_DELAY);
    pairScanResultLocked(dev);
    if (gScanOwner) xSemaphoreGiveRecursive(gScanOwner);
  }

  static inline SemaphoreHandle_t gScanOwner = nullptr;

  static void pairScanResultLocked(BLEAdvertisedDevice dev) {
    String name = dev.getName();
    String lname = lowerStr(name);
    bool svc = dev.haveServiceUUID() && dev.isAdvertisingService(BLEUUID("0000fff0-0000-1000-8000-00805f9b34fb"));
    bool nm = compatibleName(lname);
    if (!svc && !nm) return;
    std::string addr = lowerStr(dev.getAddress().toString()).c_str();
    for (auto& h : scanHits_) {
      if (h.address == addr) {
        if (h.name.empty() && name.length()) h.name = name.c_str();
        h.service = h.service || svc;
        h.nameMatch = h.nameMatch || nm;
        h.rssi = dev.getRSSI();
        return;
      }
    }
    if (scanHits_.size() >= 24) { scanHitOverflow_ = true; return; }
    ScanHit h;
    h.address = addr;
    h.name = name.c_str();
    h.rssi = dev.getRSSI();
    h.service = svc;
    h.nameMatch = nm;
    scanHits_.push_back(h);
  }

  static constexpr uint32_t PAIR_SCAN_MS = 5000;
  static constexpr uint32_t PAIR_SCAN_LIMIT_MS = 12000;   // safety limit if the scan never reports completion
  static inline volatile bool pairScanComplete_ = false;
  uint32_t pairScanStartedMs_ = 0;

  static void onPairScanComplete(BLEScan::Results& results) {
    (void)results;
    pairScanComplete_ = true;
  }

  bool pairScanBusy() {
    lock();
    bool busy = (pairScanState_ == "requested" || pairScanState_ == "running");
    unlock();
    return busy;
  }

  // Non-blocking pairing scan: start it, return to loop(), and finish it on a later tick.
  // Results arrive through onPairScanResult into the locked list.
  void runPairScanIfRequested() {
    lock();
    std::string st = pairScanState_;
    if (st == "requested") pairScanState_ = "running";
    unlock();
    if (st != "requested" && st != "running") return;   // don't touch BLE when no pairing scan is active
    BLEScan scan = BLE.getScan();
    if (st == "requested") {
      lock();
      scanHits_.clear();
      scanHitOverflow_ = false;
      unlock();
      pairScanComplete_ = false;
      scan.setActiveScan(true);
      scan.setInterval(100);
      scan.setWindow(99);
      scan.onResult(onPairScanResult);
      scan.onComplete(onPairScanComplete);
      BTStatus started = scan.start(PAIR_SCAN_MS, false);
      pairScanStartedMs_ = millis();
      if (!started) pairScanComplete_ = true;
      return;
    }
    if (st == "running") {
      bool finished = pairScanComplete_ || !scan.isScanning() || (millis() - pairScanStartedMs_ > PAIR_SCAN_LIMIT_MS);
      if (!finished) return;
      if (scan.isScanning()) scan.stop();
      scan.onComplete(nullptr);
      scan.onResult(onScanResult);
      lock();
      pairScanState_ = "done";
      unlock();
    }
  }

  static void onScanResult(BLEAdvertisedDevice dev) {
    String addr = lowerStr(dev.getAddress().toString());
    // Priority: controller saved on the pairing page, then CONTROLLER_BLE_ADDRESS,
    // then the controller found earlier since boot, then the name prefix.
    String wanted = String(savedAddr_.c_str());
    if (!wanted.length()) wanted = lowerStr(String(CONTROLLER_BLE_ADDRESS));
    if (!wanted.length() && !discoveredAddr_.empty()) wanted = String(discoveredAddr_.c_str());
    if (wanted.length()) {
      if (!targetFound_ && addr == wanted) {
        targetDev_ = dev;
        targetFound_ = true;
        BLE.getScan().stop();
      }
      return;
    }
    String name = lowerStr(dev.getName());
    String prefix = lowerStr(String(CONTROLLER_NAME_PREFIX));
    if (!prefix.length() || !name.startsWith(prefix)) return;
    if (!targetFound_) {
      targetDev_ = dev;
      targetFound_ = true;
    } else if (addr != lowerStr(targetDev_.getAddress().toString())) {
      multipleTargets_ = true;
    }
  }

  void disconnectBle() {
    if (client_ && client_.isConnected()) {
      client_.disconnect();
    }
    fff3_ = BLERemoteCharacteristic();
    fff4_ = BLERemoteCharacteristic();
  }

  bool connectBle() {
    disconnectBle();
    targetFound_ = false;
    multipleTargets_ = false;
    BLEScan scan = BLE.getScan();
    scan.setActiveScan(true);
    scan.setInterval(100);
    scan.setWindow(99);
    scan.onResult(onScanResult);
    scan.startBlocking(6000);
    scan.stop();
    if (!targetFound_) {
      lastConnectErr_ = "MELK-OF21 not found (is another app connected?)";
      return false;
    }
    if (multipleTargets_) {
      lastConnectErr_ = "Several MELK controllers found; set CONTROLLER_BLE_ADDRESS in secrets.h";
      return false;
    }
    if (!client_) client_ = BLE.createClient();
    if (!client_) { lastConnectErr_ = "BLE client error"; return false; }

    BTStatus st = client_.connect(targetDev_, 10000);
    if (!st) { lastConnectErr_ = std::string("connect failed: ") + st.toString(); return false; }

    st = client_.discoverServices();
    if (!st) {
      lastConnectErr_ = std::string("service discovery failed: ") + st.toString();
      client_.disconnect();
      return false;
    }
    for (BLERemoteService svc : client_.getServices()) {
      for (BLERemoteCharacteristic c : svc.getCharacteristics()) {
        String u = lowerStr(c.getUUID().toString());
        if (u.indexOf("fff3") >= 0) fff3_ = c;
        else if (u.indexOf("fff4") >= 0) fff4_ = c;
      }
    }
    if (!fff3_) {
      lastConnectErr_ = "fff3 characteristic not found";
      client_.disconnect();
      return false;
    }
    if (fff4_ && fff4_.canNotify()) {
      fff4_.subscribe(BLESubscription::Notify);
    }
    lock();
    discoveredAddr_ = lowerStr(targetDev_.getAddress().toString()).c_str();
    unlock();
    return true;
  }

  void updateLastLookLocked(const std::vector<melk::Frame9>& frames) {
    int diyCount = -1;
    std::vector<std::string> diyCols;
    std::string solidCol;
    for (const auto& f : frames) {
      if (f[0] == 0x7E && f[1] == 0x07 && f[2] == melk::CMD_DIY_STRIP) {
        diyCount = f[3];
      } else if (f[0] == 0x7E && f[1] == melk::CMD_DIY_COLOR) {
        diyCols.push_back(melk::rgbToHex({f[2], f[3], f[4]}));
        diyCols.push_back(melk::rgbToHex({f[5], f[6], f[7]}));
      } else if (f[0] == 0x7E && f[1] == 0x07 && f[2] == melk::CMD_COLOR) {
        solidCol = melk::rgbToHex({f[4], f[5], f[6]});
      }
    }
    if (diyCount > 0 && !diyCols.empty()) {
      if ((int)diyCols.size() > diyCount) diyCols.resize(diyCount);
      hasLastLook_ = true;
      lastLookKind_ = "pattern";
      lastLookColors_ = std::move(diyCols);
    } else if (!solidCol.empty()) {
      hasLastLook_ = true;
      lastLookKind_ = "color";
      lastLookColors_ = {solidCol};
    }
  }
};
