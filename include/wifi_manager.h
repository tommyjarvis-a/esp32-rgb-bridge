#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <cstring>
#include "bridge_types.h"

class WifiManager {
public:
  static constexpr const char* AP_SSID = BRIDGE_AP_SSID;
  static constexpr uint32_t CONNECT_TIMEOUT_MS = 25000;
  static constexpr const char* MDNS_HOST = "rgb-lights";
  // If the home Wi-Fi stays lost this long, the setup network comes back.
  static constexpr uint32_t AP_FALLBACK_DELAY_MS = 60000;
  // After joining home Wi-Fi, keep the setup network up this long so the setup
  // page can show the new address before the phone loses the setup network.
  static constexpr uint32_t AP_GRACE_MS = 60000;

  void begin() {
    WiFi.setAutoReconnect(true);
    startAp("at startup");

    // Start an initial async scan in the background for /wifi
    WiFi.scanNetworks(true);
    startMdns("AP started");

    prefs_.begin("wifi", true);
    String savedSsid = prefs_.getString("ssid", "");
    String savedPass = prefs_.getString("pass", "");
    prefs_.end();
    if (savedSsid.length()) startConnect(savedSsid, savedPass, false);
    else if (strlen(HOME_WIFI_SSID)) startConnect(HOME_WIFI_SSID, HOME_WIFI_PASSWORD, false);
    else Serial.println("[WiFi] no home network configured; using the setup network");
  }

  void startConnect(const String& ssid, const String& pass, bool saveOnSuccess) {
    pendingSsid_ = ssid;
    pendingPass_ = pass;
    pendingSave_ = saveOnSuccess;
    staSsid_ = ssid;
    wifiState_ = "connecting";
    connectStart_ = millis();
    if (!staLostSince_) staLostSince_ = millis();
    ntpStarted_ = false;
    WiFi.disconnect(false, false);
    WiFi.begin(ssid.c_str(), pass.c_str());
  }

  void tick() {
    if (wifiState_ == "connecting") {
      if (WiFi.status() == WL_CONNECTED) {
        wifiState_ = "connected";
        Serial.printf("[WiFi] connected to \"%s\" IP=%s\n", staSsid_.c_str(), WiFi.localIP().toString().c_str());
        if (pendingSave_) {
          prefs_.begin("wifi", false);
          prefs_.putString("ssid", pendingSsid_);
          prefs_.putString("pass", pendingPass_);
          prefs_.end();
          pendingSave_ = false;
        }
        pendingPass_ = "";
        staLostSince_ = 0;
        // Keep the setup network up for a grace period, then turn it off.
        if (apActive_) { apStopPending_ = true; apStopAt_ = millis() + AP_GRACE_MS; }
        startNtp();
        startMdns("STA connected");
      } else if (millis() - connectStart_ > CONNECT_TIMEOUT_MS) {
        wifiState_ = "failed";
        pendingSave_ = false;
        pendingPass_ = "";
        Serial.printf("[WiFi] connect timed out (status=%d)\n", (int)WiFi.status());
      }
    } else if (wifiState_ == "connected") {
      if (WiFi.status() != WL_CONNECTED) {
        wifiState_ = "connecting";
        connectStart_ = millis();
        if (!staLostSince_) staLostSince_ = millis();
        startMdns("STA dropped");
      } else if (!ntpStarted_) {
        startNtp();
      }
    }
    if (apStopPending_) {
      if (WiFi.status() != WL_CONNECTED) apStopPending_ = false;   // lost again: keep the setup network
      else if ((int32_t)(millis() - apStopAt_) >= 0) {
        apStopPending_ = false;
        stopAp();   // grace period over: the setup network is no longer needed
      }
    }
    // Fallback: bring the setup network back if the home Wi-Fi has been lost for a while.
    if (!apActive_ && WiFi.status() != WL_CONNECTED && staLostSince_ &&
        millis() - staLostSince_ > AP_FALLBACK_DELAY_MS) {
      startAp("home Wi-Fi lost");
    }
    if (wifiState_ == "failed" && staSsid_.length() && millis() - lastRetry_ > 30000u) {
      lastRetry_ = millis();
      prefs_.begin("wifi", true);
      String s = prefs_.getString("ssid", "");
      String p = prefs_.getString("pass", "");
      prefs_.end();
      if (s.length()) startConnect(s, p, false);
      else if (strlen(HOME_WIFI_SSID)) startConnect(HOME_WIFI_SSID, HOME_WIFI_PASSWORD, false);
    }
  }

  void writeStatusJson(JsonObject obj) const {
    bool conn = (WiFi.status() == WL_CONNECTED);
    obj["state"] = conn ? "connected" : wifiState_.c_str();
    obj["connected"] = conn;
    obj["ssid"] = staSsid_.c_str();
    obj["ip"] = conn ? WiFi.localIP().toString().c_str() : "";
    obj["ap_active"] = apActive_;
    obj["ap_stops_in"] = (apActive_ && apStopPending_) ? (int)(((int32_t)(apStopAt_ - millis()) > 0 ? (apStopAt_ - millis()) : 0) / 1000) : -1;
    obj["hostname"] = String(MDNS_HOST) + ".local";
    obj["ap_ip"] = apActive_ ? WiFi.softAPIP().toString().c_str() : "";
    obj["ntp_synced"] = timeSynced();
  }

  String renderWifiPage() {
    String h = "<!doctype html><html><head><meta charset=\"utf-8\">"
               "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
               "<title>" + htmlEscape(AP_SSID) + " Wi-Fi Setup</title>"
               "<link rel=\"stylesheet\" href=\"/static/wifi.css\"></head><body>"
               "<h1>" + htmlEscape(AP_SSID) + " Wi-Fi Setup</h1><div class=\"box\">";
    if (WiFi.status() == WL_CONNECTED) {
      h += "Connected to <b>" + htmlEscape(staSsid_) + "</b><br>Address: <a href=\"http://" +
           WiFi.localIP().toString() + "/\">http://" + WiFi.localIP().toString() + "/</a>";
    } else if (wifiState_ == "connecting") {
      h += "Connecting to <b>" + htmlEscape(staSsid_) + "</b>...";
    } else if (wifiState_ == "failed") {
      h += "Could not connect to <b>" + htmlEscape(staSsid_) + "</b>. Try again below.";
    } else {
      h += "Not connected to home Wi-Fi yet.";
    }
    if (apActive_) {
      h += "<br><small>Setup network: " + htmlEscape(AP_SSID) + " (http://" + WiFi.softAPIP().toString() + "/wifi)</small></div>";
    } else {
      h += "<br><small>The setup network " + htmlEscape(AP_SSID) + " is off while the board is on home Wi-Fi. It comes back by itself if the home Wi-Fi stays lost.</small></div>";
    }

    h += "<form method=\"POST\" action=\"/wifi\"><input type=\"hidden\" name=\"csrf\" value=\"" + String(csrf_) + "\"><label>Nearby networks</label>"
         "<select id=\"nets\">"
         "<option value=\"\">Pick a network (or type below)</option>";
    int n = WiFi.scanComplete();
    if (n > 0) {
      for (int i = 0; i < n; i++) {
        String s = WiFi.SSID(i);
        if (!s.length() || s == AP_SSID) continue;
        h += "<option value=\"" + htmlEscape(s) + "\">" + htmlEscape(s) + " (" + String(WiFi.RSSI(i)) + " dBm)</option>";
      }
    }
    if (n != WIFI_SCAN_RUNNING) WiFi.scanNetworks(true); // refresh asynchronously for next load

    h += "</select><label>Network name</label><input id=\"ssid\" name=\"ssid\" maxlength=\"32\" autocapitalize=\"off\" required>"
         "<label>Password</label><input name=\"pass\" type=\"password\" maxlength=\"64\" autocomplete=\"off\">"
         "<button type=\"submit\">Save and connect</button></form>"
         "<div id=\"st\" class=\"status\"></div>"
         "<p><a href=\"/\">Back to RGB Lights</a></p>"
         "<script src=\"/static/auth.js\" defer></script><script src=\"/static/wifi.js\" defer></script></body></html>";
    return h;
  }

  // Called once before begin(); value embedded in the Wi-Fi form.
  void setCsrfToken(const char* t) { csrf_ = t ? t : ""; }

  bool apActive() const { return apActive_; }

  static String htmlEscape(const String& s) {
    String o;
    for (char c : s) {
      switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&#39;"; break;
        default: o += c;
      }
    }
    return o;
  }

private:
  Preferences prefs_;
  String staSsid_;
  String wifiState_ = "not configured";
  String pendingSsid_, pendingPass_;
  bool pendingSave_ = false;
  uint32_t connectStart_ = 0;
  uint32_t lastRetry_ = 0;
  bool ntpStarted_ = false;
  bool mdnsUp_ = false;
  bool apActive_ = false;
  uint32_t staLostSince_ = 0;
  bool apStopPending_ = false;
  uint32_t apStopAt_ = 0;
  const char* csrf_ = "";

  void startAp(const char* why) {
    if (!apPasswordOk(AP_PASSWORD)) {
      apActive_ = false;
      Serial.println("[WiFi] setup network not started: AP_PASSWORD must be 8 to 63 printable ASCII characters");
      return;
    }
    WiFi.mode(WIFI_AP_STA);
    bool ap = WiFi.softAP(AP_SSID, AP_PASSWORD);
    apActive_ = ap;
    Serial.printf("[WiFi] setup network \"%s\" (WPA2) %s: %s (%s)\n", AP_SSID, why,
                  ap ? "started" : "FAILED", WiFi.softAPIP().toString().c_str());
    startMdns(why);
  }

  void stopAp() {
    if (!apActive_) return;
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apActive_ = false;
    Serial.println("[WiFi] setup network stopped (connected to home Wi-Fi)");
    startMdns("AP stopped");
  }

  // (Re)start mDNS so rgb-lights.local answers on whatever interfaces are up
  void startMdns(const char* why) {
    if (mdnsUp_) {
      MDNS.end();
      mdnsUp_ = false;
    }
    if (MDNS.begin(MDNS_HOST)) {
      MDNS.addService("http", "tcp", 80);
      mdnsUp_ = true;
    } else {
    }
  }

  void startNtp() {
    if (ntpStarted_) return;
    configTzTime(TZ_POSIX, "pool.ntp.org", "time.nist.gov");
    ntpStarted_ = true;
  }
};
