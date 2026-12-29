// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
// rgb-esp32-bridge: Wi-Fi to Bluetooth LE bridge for Lonely Binary ESP32-S3 N16R8.
// Serves the web UI from LittleFS (gzipped); verified MELK packet builders + safety gate,
// Vivid saturation boost, routines, NTP/solar scheduler, Twinkle, and Wi-Fi setup with RGB-ESP32 fallback AP.
#include <Arduino.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>       // remembered power command (NVS)
#include <Update.h>            // wireless firmware update (writes the spare OTA slot)
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_app_format.h>
#include <esp_image_format.h>
#include <esp_idf_version.h>
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include <mbedtls/private/sha256.h>
#include <string>
#include <vector>

#include "bridge_types.h"
#include "melk_packets.h"
#include "melk_color.h"
#include "effects_valid.h"
#include "storage.h"
#include "ble_controller.h"
#include "twinkle_engine.h"
#include "scheduler.h"
#include "wifi_manager.h"
#include "conn_log.h"        // connection log (RAM ring buffer, shown on Experimental)
#include "web_security.h"    // Host allowlist, Origin checks, access token, CSRF, security headers


static bool requestOnHomeNetwork(AsyncWebServerRequest* req);
static void scheduleRestart(uint32_t delayMs);
static const esp_partition_t* otaSpareSlot();
static void handleOtaDone(AsyncWebServerRequest* req);
static void otaFail(int code, const std::string& msg);
static void otaCleanupSha();
static void pageFail(int code, const std::string& msg);
static void releaseUploadIfRefused(AsyncWebServerRequest* req);
static void handleOtaUploadChunk(AsyncWebServerRequest* req, const String& filename, size_t index, uint8_t* data, size_t len, bool final);

// Follows ESP image segment headers across upload chunks without storing the image.
struct OtaImageLength {
  uint8_t header[24] = {};
  size_t headerLen = 0;
  uint8_t segmentsLeft = 0;
  bool hashAppended = false;
  uint8_t segment[8] = {};
  size_t segmentLen = 0;
  size_t remaining = 0;
  size_t position = 0;
  size_t length = 0;   // known after the last segment ends
};
static constexpr size_t OTA_PREFIX_SIZE = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
struct OtaUpload {
  bool active = false;
  bool rejected = false;
  bool began = false;
  bool finished = false;
  int code = 400;
  std::string error;
  size_t received = 0;
  size_t expected = 0;
  const esp_partition_t* target = nullptr;
  mbedtls_sha256_context sha;
  uint8_t shaRecv[32];
  bool shaInit = false;
  bool installed = false;      // the new firmware was selected as the boot image
  bool verified = false;       // the whole file passed the streamed checks; boot image not selected yet
  size_t declared = 0;         // X-Firmware-Size, or 0 when the client didn't send it
  bool hasExpectedSha = false;
  uint8_t expectedSha[32] = {};
  uint8_t prefix[OTA_PREFIX_SIZE] = {};   // image header and app description, collected from the stream
  size_t prefixLen = 0;
  OtaImageLength image;
};
static OtaUpload gOta;
// One upload slot shared by firmware and web page uploads.
static AsyncWebServerRequest* gUploadOwner = nullptr;
static bool gUploadIsPage = false;
static int gUploadFiles = 0;
static int64_t gUploadLastChunkUs = 0;
static int64_t gUploadStartedUs = 0;
static bool gUploadCommitting = false;   // set while the finished upload is being installed
static constexpr int64_t UPLOAD_IDLE_TIMEOUT_US = 45LL * 1000000LL;
static constexpr int64_t UPLOAD_TOTAL_TIMEOUT_US = 5LL * 60LL * 1000000LL;

// One mutex protects all upload state: the slot owner, the committing flag, the
// timestamps, and the refusal records. It is taken by the async web task (upload
// chunks, completion handlers, disconnect callbacks, middleware) and by loop()
// (timeouts). Never hold it while sending a response.
static SemaphoreHandle_t gUploadMtx = nullptr;
static int gUploadLockDepth = 0;   // changed only by the task that holds gUploadMtx
struct UploadLock {
  bool held = false;
  UploadLock() { lock(); }
  ~UploadLock() { unlock(); }
  UploadLock(const UploadLock&) = delete;
  UploadLock& operator=(const UploadLock&) = delete;
  void lock() {
    if (!held && gUploadMtx && xSemaphoreTakeRecursive(gUploadMtx, portMAX_DELAY) == pdTRUE) {
      held = true;
      gUploadLockDepth++;
    }
  }
  void unlock() {
    if (held) {
      held = false;
      gUploadLockDepth--;
      xSemaphoreGiveRecursive(gUploadMtx);
    }
  }
};

// While a handler works on the owner's upload without the mutex, the owner slot stays
// reserved. Other tasks don't touch the upload data; they only note a disconnect or
// refusal, which the handler applies when it takes the mutex again.
static bool gUploadWorking = false;
static bool gUploadInstalling = false;   // firmware verification/selection or web page install is running
static bool gUploadAborted = false;      // owner disconnected or was refused while working
static const char* UPLOADS_DISABLED_MSG = "Uploads are disabled because the upload lock could not be created. Nothing was changed.";
static void releaseUploadSlot();

// Requests refused before they owned the slot (busy, or failed the security checks).
// Each record belongs to one request object and one connection, and expires if the
// request never finishes. A new record never overwrites another request's record.
struct UploadRefusal {
  AsyncWebServerRequest* req = nullptr;
  AsyncClient* client = nullptr;
  int code = 0;
  std::string msg;
  int64_t atUs = 0;
};
static constexpr size_t REFUSAL_SLOTS = 8;
static constexpr int64_t REFUSAL_LIFETIME_US = 120LL * 1000000LL;
static UploadRefusal gRefusals[REFUSAL_SLOTS];

static void expireRefusalsLocked() {
  int64_t now = esp_timer_get_time();
  for (auto& r : gRefusals) {
    if (r.req && now - r.atUs > REFUSAL_LIFETIME_US) { r = UploadRefusal(); }
  }
}
static bool sameRequestLocked(const UploadRefusal& r, AsyncWebServerRequest* req) {
  return r.req == req && r.client == req->client();
}
static void rememberRefusal(AsyncWebServerRequest* req, int code, const std::string& msg) {
  UploadLock lk;
  expireRefusalsLocked();
  for (auto& r : gRefusals) {
    if (sameRequestLocked(r, req)) { r.code = code; r.msg = msg; r.atUs = esp_timer_get_time(); return; }
  }
  UploadRefusal* slot = nullptr;
  for (auto& r : gRefusals) if (!r.req) { slot = &r; break; }
  if (!slot) return;   // table full of live records: do not overwrite another request's refusal
  *slot = UploadRefusal();
  slot->req = req;
  slot->client = req->client();
  slot->code = code;
  slot->msg = msg;
  slot->atUs = esp_timer_get_time();
}
static bool takeRefusal(AsyncWebServerRequest* req, int& code, std::string& msg) {
  UploadLock lk;
  expireRefusalsLocked();
  for (auto& r : gRefusals) {
    if (sameRequestLocked(r, req)) { code = r.code; msg = r.msg; r = UploadRefusal(); return true; }
  }
  return false;
}
static void forgetRefusal(AsyncWebServerRequest* req) {
  UploadLock lk;
  for (auto& r : gRefusals) if (sameRequestLocked(r, req)) r = UploadRefusal();
}

static void watchUploadDisconnect(AsyncWebServerRequest* req);
static void uploadTimeoutTick();

// Record fixed routes as they are registered, so route errors always use the same list.
class BridgeWebServer : public AsyncWebServer {
public:
  explicit BridgeWebServer(uint16_t port) : AsyncWebServer(port) {}
  AsyncCallbackWebHandler& on(AsyncURIMatcher uri, WebRequestMethodComposite method,
                              ArRequestHandlerFunction onRequest, ArUploadHandlerFunction onUpload = nullptr,
                              ArBodyHandlerFunction onBody = nullptr) {
    websec::fixedRoutes.push_back(websec::FixedRoute{uri, method});
    return AsyncWebServer::on(std::move(uri), method, std::move(onRequest), std::move(onUpload), std::move(onBody));
  }
};
static BridgeWebServer server(80);

// Runs before every handler. Rejected requests get their response here.
static void installSecurityChecks() {
  DefaultHeaders::Instance().addHeader("X-Content-Type-Options", "nosniff");
  DefaultHeaders::Instance().addHeader("X-Frame-Options", "DENY");
  DefaultHeaders::Instance().addHeader("Referrer-Policy", "no-referrer");
  DefaultHeaders::Instance().addHeader("Content-Security-Policy",
      "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; "
      "connect-src 'self'; font-src 'self'; manifest-src 'self'; object-src 'none'; "
      "base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
  server.addMiddleware([](AsyncWebServerRequest* req, ArMiddlewareNext next) {
    if (websec::check(req)) { next(); return; }
    releaseUploadIfRefused(req);

  });
}
static AsyncEventSource sse("/api/events");

static SemaphoreHandle_t gStateMtx = nullptr;
static AppSettings gSettings;
static std::vector<Routine> gRoutines;
static std::vector<ScheduleStep> gSteps;

static BleController gBle;
static TwinkleEngine gTwinkle;
static BoardScheduler gSched;
static WifiManager gWifi;

// Defined near the end of this file.
static void rememberPower(bool on);
static void rememberPowerFromFrames(const std::vector<melk::Frame9>& frames);
static void writePowerStateJson(JsonObject o);

static const char* RELEASED_NOTE =
    "Released — lights free for other apps. The current schedule step will apply on Connect if it is still current.";

struct StateLock {
  StateLock()  { if (gStateMtx) xSemaphoreTakeRecursive(gStateMtx, portMAX_DELAY); }
  ~StateLock() { if (gStateMtx) xSemaphoreGiveRecursive(gStateMtx); }
};

static std::string colorOut(const std::string& hex) {
  std::string norm;
  if (!melk::normalizeHex(hex, norm)) return hex;
  return gSettings.vivid ? melk::vividHex(norm) : norm;
}

static const Routine* findRoutineByIdLocked(const std::string& id) {
  for (const auto& r : gRoutines) if (r.id == id) return &r;
  return nullptr;
}

static bool buildRoutineFrames(const Routine& r, int totalPx, int overrideBright,
                               std::vector<melk::Frame9>& out, std::string& err) {
  out.clear();
  out.push_back(melk::pktPower(true));
  if (r.kind == "color") {
    melk::RGB c;
    if (!melk::parseHexColor(r.color, c)) { err = "bad color"; return false; }
    out.push_back(melk::pktColor(c.r, c.g, c.b));
  } else if (r.kind == "effect") {
    melk::Frame9 ef, sp;
    if (!melk::pktEffect(r.effect, ef, &err) || !melk::pktSpeed(r.speed, sp, &err)) return false;
    out.push_back(ef);
    out.push_back(sp);
  } else if (r.kind == "pattern") {
    std::vector<melk::RGB> cols;
    cols.reserve(r.colors.size());
    for (const auto& h : r.colors) {
      melk::RGB c;
      if (!melk::parseHexColor(h, c)) { err = "bad pattern color"; return false; }
      cols.push_back(c);
    }
    std::vector<melk::Frame9> diy;
    int lim = r.sections_limit > 0 ? r.sections_limit : 0;
    if (!melk::buildDiyFrames(totalPx, r.mode, r.gradient, r.speed, cols, lim, diy, &err)) return false;
    for (const auto& f : diy) out.push_back(f);
  }
  int lvl = (overrideBright >= 0) ? overrideBright : r.brightness;
  if (lvl >= 0) {
    melk::Frame9 br;
    if (!melk::pktBrightness(lvl, br, &err)) return false;
    out.push_back(br);
  }
  return true;
}

static void writeCoverageJson(JsonObject cov, int totalPx, int nColors, int sectionsLimit) {
  bool clamped = false;
  int normal = melk::diySections(totalPx, nColors, &clamped);
  int sections = (sectionsLimit > 0 && sectionsLimit < normal) ? sectionsLimit : normal;
  int covered = sections * nColors;
  if (covered > totalPx) covered = totalPx;
  cov["sections"] = sections;
  cov["clamped"] = clamped;
  cov["covered_pixels"] = covered;
  cov["normal_sections"] = normal;
  cov["limited"] = (sections < normal);
}

static void sendJson(AsyncWebServerRequest* req, int code, const JsonDocument& doc) {
  String out;
  serializeJson(doc, out);
  AsyncWebServerResponse* res = req->beginResponse(code, "application/json", out);
  res->addHeader("Cache-Control", "no-store");
  req->send(res);
}

static void sendErr(AsyncWebServerRequest* req, int code, const std::string& detail) {
  JsonDocument doc;
  doc["detail"] = detail;
  sendJson(req, code, doc);
}

static void writeSettingsJson(JsonObject obj) {
  obj["total_pixels"] = gSettings.total_pixels;
  obj["total_pixels_source"] = "config";
  obj["max_total_pixels"] = melk::MAX_TOTAL_PIXELS;
  obj["default_total_pixels"] = melk::DEFAULT_TOTAL_PIXELS;
  obj["persisted"] = true;
  obj["min_colors_full_coverage"] = melk::minColorsFor(gSettings.total_pixels);
  obj["vivid"] = gSettings.vivid;
  obj["strip_rows"] = gSettings.strip_rows;
  obj["strip_rows_max"] = STRIP_ROWS_MAX;
}

static void writeKeepAwakeJson(JsonObject obj) {
  obj["enabled"] = false;
  obj["active"] = false;
  obj["method"] = nullptr;
  obj["note"] = "Runs on ESP32-S3 — Mac can sleep";
}

static const char* contentTypeFor(const String& path) {
  if (path.endsWith(".html")) return "text/html; charset=utf-8";
  if (path.endsWith(".js"))   return "application/javascript; charset=utf-8";
  if (path.endsWith(".css"))  return "text/css; charset=utf-8";
  if (path.endsWith(".svg"))  return "image/svg+xml";
  if (path.endsWith(".json")) return "application/json";
  if (path.endsWith(".md"))   return "text/markdown; charset=utf-8";
  if (path.endsWith(".png"))  return "image/png";
  if (path.endsWith(".ico"))  return "image/x-icon";
  return "application/octet-stream";
}

static bool serveGzipFile(AsyncWebServerRequest* req, const String& fsBasePath, const char* cacheControl) {
  String gzPath = fsBasePath + ".gz";
  if (LittleFS.exists(gzPath)) {
    AsyncWebServerResponse* res = req->beginResponse(LittleFS, gzPath, contentTypeFor(fsBasePath));
    res->addHeader("Content-Encoding", "gzip");
    if (cacheControl) res->addHeader("Cache-Control", cacheControl);
    req->send(res);
    return true;
  }
  if (LittleFS.exists(fsBasePath)) {
    AsyncWebServerResponse* res = req->beginResponse(LittleFS, fsBasePath, contentTypeFor(fsBasePath));
    if (cacheControl) res->addHeader("Cache-Control", cacheControl);
    req->send(res);
    return true;
  }
  return false;
}

// Accumulates JSON request body safely (max 16 KB) into req->_tempObject
static void collectBody(AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
  if (index == 0) {
    if (req->_tempObject) { delete static_cast<std::string*>(req->_tempObject); req->_tempObject = nullptr; }
    auto* buf = new std::string();
    if (total > 0 && total <= 16384) buf->reserve(total);
    req->_tempObject = buf;
  }
  auto* buf = static_cast<std::string*>(req->_tempObject);
  if (buf && buf->size() + len <= 16384) {
    buf->append(reinterpret_cast<const char*>(data), len);
  }
}

static bool takeJsonBody(AsyncWebServerRequest* req, JsonDocument& doc, bool allowEmpty = false) {
  std::string raw;
  if (req->_tempObject) {
    auto* buf = static_cast<std::string*>(req->_tempObject);
    raw = std::move(*buf);
    delete buf;
    req->_tempObject = nullptr;
  }
  if (raw.empty()) {
    if (allowEmpty) { doc.to<JsonObject>(); return true; }
    return false;
  }
  return deserializeJson(doc, raw) == DeserializationError::Ok && doc.is<JsonObject>();
}

static void handleReleaseReq(AsyncWebServerRequest* req) {
  JsonDocument body;
  takeJsonBody(req, body, true);
  int forS = 0;
  if (body["for_s"].is<int>()) {
    forS = body["for_s"].as<int>();
    if (forS < 1 || forS > 86400) { sendErr(req, 422, "for_s must be 1-86400"); return; }
  }
  gTwinkle.stop("Release");
  {
    StateLock lk;
    gSched.onReleased();
  }
  gBle.requestRelease(forS);
  JsonDocument res;
  res["ok"] = true;
  gBle.writeStatusJson(res["status"].to<JsonObject>());
  gBle.writeReleaseTimerJson(res["release_timer"].to<JsonObject>());
  sendJson(req, 200, res);
}

// Custom handler for parameterized routes (/api/routines/*, /api/schedule/steps/*) and /static/*
class DynamicApiHandler : public AsyncWebHandler {
public:
  bool canHandle(AsyncWebServerRequest* req) const override {
    const String& u = req->url();
    if (req->method() == HTTP_GET && u.startsWith("/static/")) return true;
    if (u.startsWith("/api/routines/") && u.length() > 14) return true;
    if (u.startsWith("/api/schedule/steps/") && u.length() > 20) return true;
    return false;
  }

  void handleBody(AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) override {
    collectBody(req, data, len, index, total);
  }

  void handleRequest(AsyncWebServerRequest* req) override {
    const String& u = req->url();
    if (req->method() == HTTP_GET && u.startsWith("/static/")) {
      if (u.indexOf("..") >= 0) { req->send(400, "text/plain", "bad path"); return; }
      const char* cc = u.startsWith("/static/effects/") ? "public, max-age=86400" : "no-cache";
      if (!serveGzipFile(req, u, cc)) req->send(404, "text/plain", "not found");
      return;
    }

    // /api/routines/{id} or /api/routines/{id}/apply
    if (u.startsWith("/api/routines/")) {
      String rest = u.substring(14);
      int slash = rest.indexOf('/');
      std::string rid = (slash >= 0 ? rest.substring(0, slash) : rest).c_str();
      String sub = (slash >= 0 ? rest.substring(slash + 1) : "");

      if (sub == "apply" && req->method() == HTTP_POST) {
        Routine r;
        int totalPx = melk::DEFAULT_TOTAL_PIXELS;
        {
          StateLock lk;
          const Routine* rp = findRoutineByIdLocked(rid);
          if (!rp) { sendErr(req, 404, "no such routine"); return; }
          r = *rp;
          totalPx = gSettings.total_pixels;
        }
        std::vector<melk::Frame9> frames;
        std::string err;
        if (!buildRoutineFrames(r, totalPx, -1, frames, err)) { sendErr(req, 422, err); return; }
        gTwinkle.stop("routine applied");
        int httpErr = 0; std::string errMsg;
        std::vector<melk::Frame9> framesCopy = frames;
        if (!gBle.enqueue(std::move(frames), "look", "routine " + r.name, httpErr, errMsg)) {
          sendErr(req, httpErr, errMsg); return;
        }
        rememberPowerFromFrames(framesCopy);   // every routine starts with a power-on frame
        JsonDocument res;
        res["ok"] = true;
        gBle.writeStatusJson(res["status"].to<JsonObject>());
        if (r.kind == "pattern") {
          writeCoverageJson(res["coverage"].to<JsonObject>(), totalPx, (int)r.colors.size(), r.sections_limit);
        }
        if (r.kind == "twinkle") {
          gTwinkle.start(r.twinkle);
          gTwinkle.writeStatusJson(res["twinkle"].to<JsonObject>());
        }
        sendJson(req, 200, res);
        return;
      }

      if (sub.isEmpty() && req->method() == HTTP_PATCH) {
        JsonDocument body;
        if (!takeJsonBody(req, body) || !body["name"].is<const char*>()) { sendErr(req, 422, "name is required"); return; }
        std::string err;
        std::string newName = cleanName(body["name"].as<const char*>(), false, &err);
        if (newName.empty()) { sendErr(req, 422, err); return; }
        StateLock lk;
        Routine* target = nullptr;
        for (auto& r : gRoutines) {
          if (r.id == rid) target = &r;
          else if (iequals(r.name, newName)) { sendErr(req, 422, "a routine with that name already exists"); return; }
        }
        if (!target) { sendErr(req, 404, "no such routine"); return; }
        target->name = newName;
        if (!storage::saveRoutines(gRoutines)) { sendErr(req, 503, "failed to save routines"); return; }
        JsonDocument res;
        storage::writeRoutine(res.to<JsonObject>(), *target);
        sendJson(req, 200, res);
        return;
      }

      if (sub.isEmpty() && req->method() == HTTP_DELETE) {
        StateLock lk;
        bool found = false;
        for (auto it = gRoutines.begin(); it != gRoutines.end(); ++it) {
          if (it->id == rid) { gRoutines.erase(it); found = true; break; }
        }
        if (!found) { sendErr(req, 404, "no such routine"); return; }
        if (!storage::saveRoutines(gRoutines)) { sendErr(req, 503, "failed to save routines"); return; }
        JsonDocument res; res["ok"] = true;
        sendJson(req, 200, res);
        return;
      }
    }

    // /api/schedule/steps/{sid} or /api/schedule/steps/{sid}/run
    if (u.startsWith("/api/schedule/steps/")) {
      String rest = u.substring(20);
      int slash = rest.indexOf('/');
      std::string sid = (slash >= 0 ? rest.substring(0, slash) : rest).c_str();
      String sub = (slash >= 0 ? rest.substring(slash + 1) : "");

      if (sub == "run" && req->method() == HTTP_POST) {
        ScheduleStep st;
        bool found = false;
        {
          StateLock lk;
          for (const auto& s : gSteps) if (s.id == sid) { st = s; found = true; break; }
        }
        if (!found) { sendErr(req, 404, "no such step"); return; }
        std::string result;
        JsonDocument res;
        {
          StateLock lk;
          result = gSched.runNow(st);
          res["result"] = result;
          const HistoryEntry* h = gSched.latestHistory();
          if (h) {
            JsonObject eo = res["entry"].to<JsonObject>();
            eo["at"] = h->at; eo["step_id"] = h->step_id; eo["name"] = h->name;
            eo["result"] = h->result; eo["reason"] = h->reason;
          } else res["entry"] = nullptr;
        }
        sendJson(req, 200, res);
        return;
      }

      if (sub.isEmpty() && req->method() == HTTP_PUT) {
        JsonDocument body;
        if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
        ScheduleStep updated; std::string err;
        if (!storage::parseStep(body.as<JsonObjectConst>(), updated, err, false)) { sendErr(req, 422, err); return; }
        StateLock lk;
        if (updated.action_type == "routine" && !findRoutineByIdLocked(updated.routine_id)) {
          sendErr(req, 422, "that routine doesn't exist (pick a saved routine)"); return;
        }
        bool found = false;
        for (auto& s : gSteps) {
          if (s.id == sid) { updated.id = sid; s = updated; found = true; break; }
        }
        if (!found) { sendErr(req, 404, "no such step"); return; }
        if (!storage::saveSchedule(gSteps)) { sendErr(req, 503, "failed to save schedule"); return; }
        gSched.touched(sid);
        JsonDocument res;
        gSched.writeStepViewJson(res.to<JsonObject>(), updated);
        sendJson(req, 200, res);
        return;
      }

      if (sub.isEmpty() && req->method() == HTTP_DELETE) {
        StateLock lk;
        bool found = false;
        for (auto it = gSteps.begin(); it != gSteps.end(); ++it) {
          if (it->id == sid) { gSteps.erase(it); found = true; break; }
        }
        if (!found) { sendErr(req, 404, "no such step"); return; }
        if (!storage::saveSchedule(gSteps)) { sendErr(req, 503, "failed to save schedule"); return; }
        JsonDocument res; res["ok"] = true;
        sendJson(req, 200, res);
        return;
      }
    }

    sendErr(req, 404, "not found");
  }
};

static void setupPageUpdateRoutes();   // wireless web page update (defined below)

static void setupRoutes() {
  // Login: exchange the access token for a same-site cookie (used by page loads and the event stream).
  server.on(AsyncURIMatcher::exact("/login"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/login.html", "no-store")) req->send(500, "text/plain", "login page missing");
  });
  server.on(AsyncURIMatcher::exact("/api/login"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["token"].is<const char*>()) { sendErr(req, 400, "token required"); return; }
    String t = body["token"].as<const char*>();
    if (!websec::tokenMatches(t)) {
      websec::noteAuthFailure(req, websec::FailKind::Token);
      connlog::add("note", "Sign-in failed: wrong access token");
      uint32_t wait = websec::lockedFor(req, websec::FailKind::Token);
      if (wait) { sendErr(req, 429, "Too many wrong attempts. Try again in " + std::to_string(wait) + " seconds."); return; }
      sendErr(req, 401, "Wrong access token.");
      return;
    }
    websec::noteAuthSuccess(req, websec::FailKind::Token);
    char sid[33];
    websec::sessionCreate(sid);
    AsyncWebServerResponse* res = req->beginResponse(200, "application/json", "{\"ok\":true}");
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("Set-Cookie", String(websec::COOKIE_NAME) + "=" + sid +
                   "; Path=/; Max-Age=43200; HttpOnly; SameSite=Strict");
    req->send(res);
  }, nullptr, collectBody);
  server.on(AsyncURIMatcher::exact("/api/logout"), HTTP_POST, [](AsyncWebServerRequest* req) {
    websec::sessionDestroy(websec::cookieValue(req));
    AsyncWebServerResponse* res = req->beginResponse(200, "application/json", "{\"ok\":true}");
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("Set-Cookie", String(websec::COOKIE_NAME) + "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    req->send(res);
  });

  // Bluetooth controller pairing page
  server.on(AsyncURIMatcher::exact("/pair"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/pair.html", "no-store")) req->send(500, "text/plain", "pairing page missing");
  });
  server.on(AsyncURIMatcher::exact("/api/bluetooth/paired"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    gBle.writePairedJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/bluetooth/scan"), HTTP_POST, [](AsyncWebServerRequest* req) {
    gBle.requestScan();
    JsonDocument doc;
    gBle.writeScanJson(doc.to<JsonObject>());
    sendJson(req, 202, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/bluetooth/scan"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    gBle.writeScanJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/bluetooth/pair"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["address"].is<const char*>()) { sendErr(req, 422, "address required"); return; }
    std::string err;
    if (!gBle.pairFromScan(body["address"].as<const char*>(), err)) { sendErr(req, 422, err); return; }
    JsonDocument doc;
    doc["ok"] = true;
    gBle.writePairedJson(doc["paired"].to<JsonObject>());
    sendJson(req, 200, doc);
  }, nullptr, collectBody);
  server.on(AsyncURIMatcher::exact("/api/bluetooth/forget"), HTTP_POST, [](AsyncWebServerRequest* req) {
    gBle.forgetPaired();
    JsonDocument doc;
    doc["ok"] = true;
    gBle.writePairedJson(doc["paired"].to<JsonObject>());
    sendJson(req, 200, doc);
  });

  // SSE
  sse.onConnect([](AsyncEventSourceClient* client) {
    JsonDocument doc;
    doc["type"] = "status";
    gBle.writeStatusJson(doc.as<JsonObject>());
    String out;
    serializeJson(doc, out);
    client->send(out.c_str(), "status", millis(), 2000);
  });
  server.addHandler(&sse);
  server.addHandler(new DynamicApiHandler());

  // Root UI
  server.on(AsyncURIMatcher::exact("/"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/index.html", "no-store")) {
      req->send(500, "text/plain", "UI assets missing from LittleFS");
    }
  });

  // Browser tab icon and home screen icon (also requested at the site root by browsers)
  server.on(AsyncURIMatcher::exact("/favicon.ico"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/favicon.ico", "public, max-age=86400")) req->send(404, "text/plain", "not found");
  });
  server.on(AsyncURIMatcher::exact("/apple-touch-icon.png"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/apple-touch-icon.png", "public, max-age=86400")) req->send(404, "text/plain", "not found");
  });
  server.on(AsyncURIMatcher::exact("/apple-touch-icon-precomposed.png"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/static/apple-touch-icon.png", "public, max-age=86400")) req->send(404, "text/plain", "not found");
  });

  // Web app manifest (uncompressed) for Safari Add to Dock / home screen
  server.on(AsyncURIMatcher::exact("/manifest.webmanifest"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (LittleFS.exists("/manifest.webmanifest")) {
      AsyncWebServerResponse* res = req->beginResponse(LittleFS, "/manifest.webmanifest", "application/manifest+json");
      res->addHeader("Cache-Control", "no-cache");
      req->send(res);
    } else {
      req->send(404, "text/plain", "not found");
    }
  });
  server.on(AsyncURIMatcher::exact("/manifest.json"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (LittleFS.exists("/manifest.webmanifest")) {
      AsyncWebServerResponse* res = req->beginResponse(LittleFS, "/manifest.webmanifest", "application/manifest+json");
      res->addHeader("Cache-Control", "no-cache");
      req->send(res);
    } else {
      req->send(404, "text/plain", "not found");
    }
  });

  // Wi-Fi setup page & API
  server.on(AsyncURIMatcher::exact("/wifi"), HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "text/html; charset=utf-8", gWifi.renderWifiPage());
  });
  server.on(AsyncURIMatcher::exact("/wifi"), HTTP_POST, [](AsyncWebServerRequest* req) {
    if (!req->hasParam("ssid", true)) { req->send(400, "text/plain", "ssid required"); return; }
    String ssid = req->getParam("ssid", true)->value();
    String pass = req->hasParam("pass", true) ? req->getParam("pass", true)->value() : "";
    if (!ssid.length() || ssid.length() > 32 || pass.length() > 64) {
      req->send(400, "text/plain", "Network name must be 1-32 characters."); return;
    }
    gWifi.startConnect(ssid, pass, true);
    String h = "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
               "<title>Connecting...</title><link rel=\"stylesheet\" href=\"/static/wifi.css\"></head><body>"
               "<h1>Connecting to " + WifiManager::htmlEscape(ssid) + "</h1><div id=\"st\">Status: connecting</div>"
               "<p><a href=\"/wifi\">Back to Wi-Fi setup</a> | <a href=\"/\">RGB Lights</a></p>"
               "<script src=\"/static/auth.js\" defer></script><script src=\"/static/wifi.js\" defer></script></body></html>";
    req->send(200, "text/html; charset=utf-8", h);
  });
  server.on(AsyncURIMatcher::exact("/api/wifi/status"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    gWifi.writeStatusJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });

  // Info endpoints
  server.on(AsyncURIMatcher::exact("/api/state"), HTTP_GET, [](AsyncWebServerRequest* req) {
    StateLock lk;
    JsonDocument doc;
    doc["version"] = APP_VERSION;
    doc["mock"] = false;
    doc["total_pixels"] = gSettings.total_pixels;
    doc["max_sections"] = melk::DIY_MAX_SECTIONS;
    doc["min_colors_full_coverage"] = melk::minColorsFor(gSettings.total_pixels);
    doc["spacing_ms"] = SPACING_MS;
    doc["banner_delay_s"] = 10.0;
    doc["routines_warning"] = nullptr;
    gBle.writeStatusJson(doc["status"].to<JsonObject>());
    doc["vivid"] = gSettings.vivid;
    JsonArray sw = doc["swatches"].to<JsonArray>();
    for (const auto& s : melk::SWATCHES) {
      JsonObject so = sw.add<JsonObject>();
      so["name"] = s.name; so["hex"] = s.hex;
    }
    writeKeepAwakeJson(doc["keep_awake"].to<JsonObject>());
    doc["warnings"].to<JsonArray>();
    JsonObject mb = doc["menubar"].to<JsonObject>();
    mb["active"] = false;
    JsonObject ls = doc["last_state"].to<JsonObject>();
    ls["enabled"] = gSettings.restore_last_state;
    ls["current"] = nullptr;
    doc["restore_last_state"] = gSettings.restore_last_state;
    gSched.writePrestepJson(doc["prestep"].to<JsonObject>());
    gBle.writeReleaseTimerJson(doc["release_timer"].to<JsonObject>());
    writePowerStateJson(doc["power_state"].to<JsonObject>());
    sendJson(req, 200, doc);
  });

  server.on(AsyncURIMatcher::exact("/api/status"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    gBle.writeStatusJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });

  server.on(AsyncURIMatcher::exact("/api/effects"), HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!serveGzipFile(req, "/api_effects.json", "public, max-age=86400")) {
      sendErr(req, 500, "effects catalog missing");
    }
  });

  server.on(AsyncURIMatcher::exact("/api/diy"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    JsonObject m = doc["modes"].to<JsonObject>();
    m["0"] = "Static"; m["1"] = "Breathe"; m["2"] = "Strobe"; m["3"] = "Positive flow";
    m["4"] = "Reverse flow"; m["5"] = "Closing flow"; m["6"] = "Opening flow";
    m["7"] = "Chase"; m["8"] = "Reverse chase (untested)"; m["10"] = "Build-up";
    JsonObject mn = doc["mode_notes"].to<JsonObject>();
    mn["2"] = "Strobe flashes groups of colors together, not single pixels (controller firmware).";
    mn["7"] = "A dark block travels forward along the pattern (verified on the real lights).";
    mn["8"] = "Untested: assumed to be the mirror of Chase (dark block travelling backwards).";
    mn["10"] = "The strip starts dark, then the animation builds up while the pattern repeats (verified).";
    JsonObject g = doc["gradients"].to<JsonObject>();
    g["0"] = "None"; g["1"] = "Dark-light-dark"; g["2"] = "Dark-light";
    doc["min_colors"] = melk::DIY_MIN_COLORS;
    doc["max_colors"] = melk::DIY_MAX_COLORS;
    sendJson(req, 200, doc);
  });

  server.on(AsyncURIMatcher::exact("/api/bluetooth/open-settings"), HTTP_POST, [](AsyncWebServerRequest* req) {
    sendErr(req, 409, "Running on ESP32-S3 — macOS Bluetooth settings are not applicable");
  });

  // Settings
  server.on(AsyncURIMatcher::exact("/api/settings"), HTTP_GET, [](AsyncWebServerRequest* req) {
    StateLock lk;
    JsonDocument doc;
    writeSettingsJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/settings"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    bool any = false;
    StateLock lk;
    if (!body["total_pixels"].isNull()) {
      if (!body["total_pixels"].is<int>()) { sendErr(req, 422, "bad total_pixels"); return; }
      int tp = body["total_pixels"].as<int>();
      if (tp < 1 || tp > melk::MAX_TOTAL_PIXELS) { sendErr(req, 422, "total_pixels out of range"); return; }
      gSettings.total_pixels = tp; any = true;
    }
    if (!body["vivid"].isNull()) {
      if (!body["vivid"].is<bool>()) { sendErr(req, 422, "bad vivid"); return; }
      gSettings.vivid = body["vivid"].as<bool>(); any = true;
      gTwinkle.publish();
    }
    if (!body["strip_rows"].isNull()) {
      if (!body["strip_rows"].is<int>()) { sendErr(req, 422, "bad strip_rows"); return; }
      int sr = body["strip_rows"].as<int>();
      if (sr < 1 || sr > STRIP_ROWS_MAX) { sendErr(req, 422, "strip_rows must be 1-4"); return; }
      gSettings.strip_rows = sr; any = true;
    }
    if (!any) { sendErr(req, 422, "nothing to change"); return; }
    bool saved = storage::saveSettings(gSettings);
    JsonDocument res;
    writeSettingsJson(res.to<JsonObject>());
    if (!saved) res["warning"] = "Applied for this session, but could not save to LittleFS";
    else res["warning"] = nullptr;
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/app-settings"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    bool any = false;
    StateLock lk;
    if (body["keep_awake"].is<bool>()) any = true; // no-op on ESP32
    if (body["restore_last_state"].is<bool>()) {
      gSettings.restore_last_state = body["restore_last_state"].as<bool>(); any = true;
    }
    if (body["prestep_lead_s"].is<int>()) {
      int pl = body["prestep_lead_s"].as<int>();
      if (pl < 5 || pl > 3600) { sendErr(req, 422, "prestep_lead_s must be 5-3600"); return; }
      gSettings.prestep_lead_s = pl; any = true;
    }
    if (!any) { sendErr(req, 422, "nothing to change"); return; }
    bool saved = storage::saveSettings(gSettings);
    JsonDocument res;
    writeKeepAwakeJson(res["keep_awake"].to<JsonObject>());
    res["restore_last_state"] = gSettings.restore_last_state;
    res["prestep_lead_s"] = gSettings.prestep_lead_s;
    if (!saved) res["warning"] = "Could not save to LittleFS";
    else res["warning"] = nullptr;
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/vivid"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["colors"].is<JsonArray>()) { sendErr(req, 422, "colors array required"); return; }
    JsonArray arr = body["colors"].as<JsonArray>();
    if (arr.size() < 1 || arr.size() > 64) { sendErr(req, 422, "1-64 colors required"); return; }
    StateLock lk;
    JsonDocument res;
    res["vivid"] = gSettings.vivid;
    res["threshold"] = 0.25;
    res["gentle_upper"] = 0.50;
    JsonArray cols = res["colors"].to<JsonArray>();
    JsonArray sent = res["sent"].to<JsonArray>();
    for (JsonVariant v : arr) {
      if (!v.is<const char*>()) { sendErr(req, 422, "colors must be hex strings"); return; }
      std::string norm;
      if (!melk::normalizeHex(v.as<const char*>(), norm)) { sendErr(req, 422, "invalid hex color"); return; }
      cols.add(norm);
      sent.add(colorOut(norm));
    }
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  // Connection controls
  server.on(AsyncURIMatcher::exact("/api/connect"), HTTP_POST, [](AsyncWebServerRequest* req) {
    gBle.requestConnect();
    JsonDocument res;
    res["ok"] = true;
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    gBle.writeReleaseTimerJson(res["release_timer"].to<JsonObject>());
    sendJson(req, 200, res);
  });
  server.on(AsyncURIMatcher::exact("/api/release"), HTTP_POST, handleReleaseReq, nullptr, collectBody);
  server.on(AsyncURIMatcher::exact("/api/disconnect"), HTTP_POST, handleReleaseReq, nullptr, collectBody);
  server.on(AsyncURIMatcher::exact("/api/reconnect"), HTTP_POST, [](AsyncWebServerRequest* req) {
    gBle.requestReconnect();
    JsonDocument res;
    res["ok"] = true;
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  });

  // Remembered power (last power command the ESP32 queued)
  server.on(AsyncURIMatcher::exact("/api/power-state"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    writePowerStateJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });

  // Reboot the ESP32 (home network only). The page asks for confirmation first.
  server.on(AsyncURIMatcher::exact("/api/device/reboot"), HTTP_POST, [](AsyncWebServerRequest* req) {
    if (!requestOnHomeNetwork(req)) { sendErr(req, 403, "Reboot is only allowed from the home Wi-Fi network."); return; }
    bool busy = false;
    {
      UploadLock lk;
      // Without the mutex, uploads are permanently disabled, so none can be active.
      // Both firmware and web page uploads set gUploadOwner for their whole lifetime.
      busy = gUploadMtx && (gUploadOwner != nullptr || gUploadInstalling);
      if (!busy) scheduleRestart(700);   // restart from loop() after the response has gone out
    }
    if (busy) { sendErr(req, 409, "An upload is in progress. Try again when it finishes."); return; }
    JsonDocument res;
    res["ok"] = true;
    res["message"] = "Rebooting";
    sendJson(req, 200, res);
    connlog::add("note", "Reboot requested from the web page");
  }, nullptr, collectBody);

  // Wireless firmware update (multipart upload, field "firmware"), home network only.
  // Connection log: read-only. Entries live in RAM and clear on restart.
  server.on(AsyncURIMatcher::exact("/api/connection-log"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    connlog::writeJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/device/update"), HTTP_POST, handleOtaDone, handleOtaUploadChunk);
  server.on(AsyncURIMatcher::exact("/api/device/update"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    const esp_partition_t* running = esp_ota_get_running_partition();
    const esp_partition_t* spare = otaSpareSlot();
    doc["ota_supported"] = spare != nullptr;
    doc["running_slot"] = running ? running->label : nullptr;
    doc["spare_slot"] = spare ? spare->label : nullptr;
    doc["spare_slot_size"] = spare ? spare->size : 0;
    doc["home_network"] = requestOnHomeNetwork(req);
    const esp_app_desc_t* d = esp_app_get_description();
    doc["project"] = d ? d->project_name : nullptr;
    doc["app_version"] = d ? d->version : nullptr;
    esp_ota_img_states_t st;
    doc["pending_verify"] = running && esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    sendJson(req, 200, doc);
  });

  // Light commands
  server.on(AsyncURIMatcher::exact("/api/power"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["on"].is<bool>()) { sendErr(req, 422, "on boolean required"); return; }
    gTwinkle.stop("power sent");
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({melk::pktPower(body["on"].as<bool>())}, "power", "power", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    rememberPower(body["on"].as<bool>());
    JsonDocument res; res["ok"] = true;
    writePowerStateJson(res["power_state"].to<JsonObject>());
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/brightness"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["value"].is<int>()) { sendErr(req, 422, "value 0-100 required"); return; }
    melk::Frame9 f; std::string err;
    if (!melk::pktBrightness(body["value"].as<int>(), f, &err)) { sendErr(req, 422, err); return; }
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({f}, "brightness", "brightness", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    JsonDocument res; res["ok"] = true;
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/speed"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["value"].is<int>()) { sendErr(req, 422, "value 0-100 required"); return; }
    melk::Frame9 f; std::string err;
    if (!melk::pktSpeed(body["value"].as<int>(), f, &err)) { sendErr(req, 422, err); return; }
    gTwinkle.stop("speed sent");
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({f}, "speed", "speed", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    JsonDocument res; res["ok"] = true;
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/color"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["color"].is<const char*>()) { sendErr(req, 422, "color required"); return; }
    melk::RGB c; std::string norm;
    if (!melk::normalizeHex(body["color"].as<const char*>(), norm) || !melk::parseHexColor(norm, c)) {
      sendErr(req, 422, "invalid hex color"); return;
    }
    gTwinkle.stop("color sent");
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({melk::pktColor(c.r, c.g, c.b)}, "look", "color", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    StateLock lk;
    JsonDocument res; res["ok"] = true;
    res["sent"] = colorOut(norm);
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/effect"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["code"].is<int>()) { sendErr(req, 422, "code required"); return; }
    int code = body["code"].as<int>();
    if (!isValidEffectCode(code)) { sendErr(req, 422, "unknown effect code"); return; }
    melk::Frame9 f; std::string err;
    if (!melk::pktEffect(code, f, &err)) { sendErr(req, 422, err); return; }
    gTwinkle.stop("effect sent");
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({f}, "look", "effect", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    JsonDocument res; res["ok"] = true;
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/pattern"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body) || !body["colors"].is<JsonArray>()) { sendErr(req, 422, "colors required"); return; }
    std::vector<melk::RGB> cols;
    std::vector<std::string> hexes;
    for (JsonVariant v : body["colors"].as<JsonArray>()) {
      if (!v.is<const char*>()) { sendErr(req, 422, "bad color"); return; }
      std::string norm; melk::RGB c;
      if (!melk::normalizeHex(v.as<const char*>(), norm) || !melk::parseHexColor(norm, c)) {
        sendErr(req, 422, "invalid hex color"); return;
      }
      hexes.push_back(norm); cols.push_back(c);
    }
    int mode = body["mode"].is<int>() ? body["mode"].as<int>() : 3;
    int grad = body["gradient"].is<int>() ? body["gradient"].as<int>() : 0;
    int spd  = body["speed"].is<int>() ? body["speed"].as<int>() : 50;
    int lim  = body["sections_limit"].is<int>() ? body["sections_limit"].as<int>() : 0;
    int totalPx = melk::DEFAULT_TOTAL_PIXELS;
    { StateLock lk; totalPx = gSettings.total_pixels; }
    std::vector<melk::Frame9> frames; std::string err;
    if (!melk::buildDiyFrames(totalPx, mode, grad, spd, cols, lim, frames, &err)) { sendErr(req, 422, err); return; }
    gTwinkle.stop("pattern sent");
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue(std::move(frames), "look", "pattern", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    StateLock lk;
    JsonDocument res; res["ok"] = true;
    writeCoverageJson(res["coverage"].to<JsonObject>(), totalPx, (int)cols.size(), lim);
    JsonArray sent = res["sent"].to<JsonArray>();
    for (const auto& h : hexes) sent.add(colorOut(h));
    gBle.writeStatusJson(res["status"].to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  // Routines
  server.on(AsyncURIMatcher::exact("/api/routines"), HTTP_GET, [](AsyncWebServerRequest* req) {
    StateLock lk;
    JsonDocument doc;
    JsonArray arr = doc["routines"].to<JsonArray>();
    for (const auto& r : gRoutines) storage::writeRoutine(arr.add<JsonObject>(), r);
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/routines"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    Routine r; std::string err;
    if (!storage::parseRoutine(body.as<JsonObjectConst>(), r, err, false)) { sendErr(req, 422, err); return; }
    StateLock lk;
    if ((int)gRoutines.size() >= MAX_ROUTINES) { sendErr(req, 422, "at most 200 routines"); return; }
    for (const auto& existing : gRoutines) {
      if (iequals(existing.name, r.name)) { sendErr(req, 422, "a routine with that name already exists"); return; }
    }
    r.id = genHexId();
    gRoutines.push_back(r);
    if (!storage::saveRoutines(gRoutines)) { gRoutines.pop_back(); sendErr(req, 503, "failed to save routines"); return; }
    JsonDocument res;
    storage::writeRoutine(res.to<JsonObject>(), r);
    sendJson(req, 201, res);
  }, nullptr, collectBody);

  // Schedule
  server.on(AsyncURIMatcher::exact("/api/schedule"), HTTP_GET, [](AsyncWebServerRequest* req) {
    StateLock lk;
    JsonDocument doc;
    const char* note = (gBle.state() == "released") ? RELEASED_NOTE : nullptr;
    gSched.writeViewJson(doc.to<JsonObject>(), note);
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/schedule/steps"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    ScheduleStep s; std::string err;
    if (!storage::parseStep(body.as<JsonObjectConst>(), s, err, false)) { sendErr(req, 422, err); return; }
    StateLock lk;
    if ((int)gSteps.size() >= MAX_STEPS) { sendErr(req, 422, "at most 50 schedule steps"); return; }
    if (s.action_type == "routine" && !findRoutineByIdLocked(s.routine_id)) {
      sendErr(req, 422, "that routine doesn't exist (pick a saved routine)"); return;
    }
    s.id = genHexId();
    gSteps.push_back(s);
    if (!storage::saveSchedule(gSteps)) { gSteps.pop_back(); sendErr(req, 503, "failed to save schedule"); return; }
    gSched.touched(s.id);
    JsonDocument res;
    gSched.writeStepViewJson(res.to<JsonObject>(), s);
    sendJson(req, 201, res);
  }, nullptr, collectBody);

  server.on(AsyncURIMatcher::exact("/api/schedule/location"), HTTP_POST, [](AsyncWebServerRequest* req) {
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    if (!body["lat"].is<double>() || !body["lon"].is<double>()) { sendErr(req, 422, "lat and lon required"); return; }
    double lat = body["lat"].as<double>();
    double lon = body["lon"].as<double>();
    if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90 || lat > 90 || lon < -180 || lon > 180) {
      sendErr(req, 422, "lat/lon out of range"); return;
    }
    StateLock lk;
    gSettings.location.lat = lat;
    gSettings.location.lon = lon;
    gSettings.location.name = body["name"].is<const char*>() ? body["name"].as<const char*>() : "";
    if (gSettings.location.name.size() > 60) gSettings.location.name.resize(60);
    bool saved = storage::saveSettings(gSettings);
    JsonDocument res;
    const char* note = (gBle.state() == "released") ? RELEASED_NOTE : nullptr;
    gSched.writeViewJson(res.to<JsonObject>(), note);
    if (!saved) res["location_warning"] = "Applied for this session, but could not save to LittleFS";
    else res["location_warning"] = nullptr;
    sendJson(req, 200, res);
  }, nullptr, collectBody);

  // Twinkle
  server.on(AsyncURIMatcher::exact("/api/twinkle"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    gTwinkle.writeStatusJson(doc.to<JsonObject>());
    sendJson(req, 200, doc);
  });
  server.on(AsyncURIMatcher::exact("/api/twinkle/start"), HTTP_POST, [](AsyncWebServerRequest* req) {
    if (gBle.state() == "released") { sendErr(req, 409, "controller released; press Connect first"); return; }
    JsonDocument body;
    if (!takeJsonBody(req, body)) { sendErr(req, 400, "invalid JSON"); return; }
    TwinkleCfg cfg; std::string err;
    if (!storage::parseTwinkleCfg(body.as<JsonObjectConst>(), cfg, err)) { sendErr(req, 422, err); return; }
    int httpErr = 0; std::string errMsg;
    if (!gBle.enqueue({melk::pktPower(true)}, "", "twinkle start", httpErr, errMsg)) {
      sendErr(req, httpErr, errMsg); return;
    }
    rememberPower(true);
    gTwinkle.start(cfg);
    JsonDocument res;
    gTwinkle.writeStatusJson(res.to<JsonObject>());
    sendJson(req, 200, res);
  }, nullptr, collectBody);
  server.on(AsyncURIMatcher::exact("/api/twinkle/stop"), HTTP_POST, [](AsyncWebServerRequest* req) {
    gTwinkle.stop("Stop pressed");
    JsonDocument res;
    gTwinkle.writeStatusJson(res.to<JsonObject>());
    sendJson(req, 200, res);
  });

  setupPageUpdateRoutes();

  server.onNotFound([](AsyncWebServerRequest* req) {
    if (req->_tempObject) { delete static_cast<std::string*>(req->_tempObject); req->_tempObject = nullptr; }
    req->send(404, "text/plain", "not found");
  });
}


// ============================================================================
// Remembered power, ESP32 reboot, wireless firmware update.
// ============================================================================

// ---- Remembered power -------------------------------------------------------
// The MELK lights never report whether they are on or off. The ESP32 stores the
// last power command it queued for the lights in NVS (flash), so the page can
// show it after a reload, from another phone, and after a reboot.
// -1 = unknown (nothing stored yet), 0 = off, 1 = on.
static Preferences gPowerPrefs;
static volatile int gPowerState = -1;

static void powerStateLoad() {
  if (!gPowerPrefs.begin("rgbpwr", false)) { gPowerState = -1; return; }
  int v = gPowerPrefs.isKey("last") ? gPowerPrefs.getChar("last", -1) : -1;
  gPowerState = (v == 0 || v == 1) ? v : -1;
}

static void writePowerStateJson(JsonObject o) {
  int v = gPowerState;
  if (v == 1) o["power"] = "on";
  else if (v == 0) o["power"] = "off";
  else o["power"] = nullptr;
  o["source"] = "last command sent by the ESP32";
}

// Call after a power command was accepted into the BLE queue.
static void rememberPower(bool on) {
  int v = on ? 1 : 0;
  if (gPowerState == v) return;             // unchanged: no flash write, no event
  gPowerState = v;
  gPowerPrefs.putChar("last", (int8_t)v);   // NVS only writes flash when the value changes
  JsonDocument d;
  writePowerStateJson(d.to<JsonObject>());
  std::string out;
  serializeJson(d, out);
  if (sse.count() > 0) sse.send(out.c_str(), "power", millis());
}

// Scans frames that are about to be queued and remembers the last power frame in them.
// MELK power frame: on  7E 07 04 FF 00 01 02 01 EF
//                                          off 7E 07 04 00 00 00 02 01 EF
static void rememberPowerFromFrames(const std::vector<melk::Frame9>& frames) {
  for (const auto& f : frames) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&f);
    if (b[0] == 0x7E && b[1] == 0x07 && b[2] == 0x04 && b[6] == 0x02 && b[7] == 0x01 && b[8] == 0xEF) {
      if (b[3] == 0xFF) rememberPower(true);
      else if (b[3] == 0x00) rememberPower(false);
    }
  }
}

// ---- Home-network check -----------------------------------------------------
// Update and reboot are only accepted when the request arrived on the ESP32's
// station interface (connected to the home Wi-Fi). A request that arrived on the
// ESP32's own fallback access point (the bridge setup network) is refused.
static bool requestOnHomeNetwork(AsyncWebServerRequest* req) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!req->client()) return false;
  IPAddress local = req->client()->localIP();
  if (local == IPAddress((uint32_t)0)) return false;
  if (local == WiFi.softAPIP()) return false;
  return local == WiFi.localIP();
}

// ---- Reboot -----------------------------------------------------------------
static volatile bool gRestartPending = false;
static uint32_t gRestartAtMs = 0;

static void scheduleRestart(uint32_t delayMs) {
  gRestartAtMs = millis() + delayMs;
  gRestartPending = true;
}

// ---- Wireless firmware update (OTA) ----------------------------------------
// Safety design:
//  * The upload is written to the spare OTA app slot (esp_ota_get_next_update_partition).
//    The running firmware is not touched. If there is no second app slot, the upload is refused.
//  * Nothing is switched until the whole request arrived and passed every check:
//      - request came in on the home network, not the fallback AP
//      - multipart upload completed without a disconnect, byte count equals the declared size
//      - size is sane (>= 64 KB) and fits the spare slot
//      - first byte is the ESP image magic 0xE9 (rejects merged/full-flash images, web pages, etc.)
//      - header chip id is ESP32-S3
//      - app descriptor magic, and project name equals warpworks-rgb-bridge,
//        both read from the streamed bytes
//      - SHA-256 computed over the streamed bytes matches X-Firmware-SHA256, if the client sent it
//  * Update.end() flushes the remaining bytes, writes the held-back image header, and
//    calls esp_ota_set_boot_partition(), which verifies the image layout, checksum and embedded hash.
//  * Switching uses esp_ota_set_boot_partition(). With a bootloader built with
//    CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE, the new image boots as "pending verify".
//    setup() marks it valid only after health checks pass (filesystem mounted with the UI,
//    web server started, and the main loop ran for a few seconds). If it crashes, hangs or
//    never confirms, the bootloader boots the previous firmware on the next reset.
//  * USB flashing stays available as the recovery path.
static constexpr const char* OTA_PROJECT_NAME = BRIDGE_PROJECT_NAME;


static void otaFail(int code, const std::string& msg) {
  gUploadCommitting = false;   // a failed upload is no longer being installed
  if (!gOta.rejected) { gOta.rejected = true; gOta.code = code; gOta.error = msg; }
  if (gOta.began) { Update.abort(); gOta.began = false; }
}

static const esp_partition_t* otaSpareSlot() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  if (!next || next == running) return nullptr;
  if (next->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 && next->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1) return nullptr;
  return next;
}

static void otaCleanupSha() {
  if (gOta.shaInit) { mbedtls_sha256_free(&gOta.sha); gOta.shaInit = false; }
}

// Gives exclusive use of the owner's upload data to this handler while the mutex is
// free, so flash reads and writes don't block other upload-state checks.
struct UploadWork {
  int suspended = 0;
  UploadWork(UploadLock& l, bool installing) {
    (void)l;
    gUploadWorking = true;
    gUploadInstalling = installing;
    // Release every recursive level held by this task, including outer callers.
    suspended = gUploadLockDepth;
    gUploadLockDepth = 0;
    for (int i = 0; i < suspended; i++) xSemaphoreGiveRecursive(gUploadMtx);
  }
  void finish() {
    if (!suspended) return;
    for (int i = 0; i < suspended; i++) xSemaphoreTakeRecursive(gUploadMtx, portMAX_DELAY);
    gUploadLockDepth = suspended;
    suspended = 0;
    gUploadWorking = false;
    gUploadInstalling = false;
  }
  ~UploadWork() { finish(); }
};

static void abandonUpload() {
  // Never read or change upload data while another task is working on it.
  if (gUploadWorking) { gUploadAborted = true; return; }
  // Firmware may already have been selected during the final chunk. Free the slot,
  // and restart so the board boots the firmware that was selected.
  bool installed = gUploadOwner && !gUploadIsPage && gOta.installed;
  releaseUploadSlot();
  if (installed && !gRestartPending) scheduleRestart(1500);
}

// Called under gUploadMtx before either chunk handler reads or changes upload data.
// While another task works without the mutex, the owner's chunk is ignored and the
// upload is marked for discard when that work ends. Other requests are refused.
static bool uploadChunkBlocked(AsyncWebServerRequest* req, size_t index) {
  if (!gUploadWorking) return false;
  if (gUploadOwner == req) {
    gUploadAborted = true;
  } else if (index == 0) {
    int code = 403; std::string why;
    if (!websec::checkUploadStart(req, code, why)) rememberRefusal(req, code, why);
    else rememberRefusal(req, 409, "Another upload is in progress. Nothing was changed.");
  }
  return true;
}

static int otaHexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static std::string otaHex(const uint8_t* bytes, size_t n) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(n * 2);
  for (size_t i = 0; i < n; i++) { out += digits[bytes[i] >> 4]; out += digits[bytes[i] & 15]; }
  return out;
}

// Reads optional metadata sent in headers, which is available before the first file byte.
static bool otaReadMetadata(AsyncWebServerRequest* req) {
  if (req->hasHeader("X-Firmware-Size")) {
    String v = req->getHeader("X-Firmware-Size")->value();
    v.trim();
    if (!v.length()) { otaFail(400, "X-Firmware-Size is empty. Nothing was changed."); return false; }
    size_t n = 0;
    for (size_t i = 0; i < v.length(); i++) {
      char c = v[i];
      if (c < '0' || c > '9') { otaFail(400, "X-Firmware-Size must be a decimal number of bytes. Nothing was changed."); return false; }
      n = n * 10 + (size_t)(c - '0');
      if (n > gOta.target->size) { otaFail(413, "The file is larger than the firmware slot. Nothing was changed."); return false; }
    }
    if (n < 65536) { otaFail(422, "The file is too small to be this firmware. Nothing was changed."); return false; }
    gOta.declared = n;
  }
  if (req->hasHeader("X-Firmware-SHA256")) {
    String v = req->getHeader("X-Firmware-SHA256")->value();
    v.trim();
    bool ok = v.length() == 64;
    for (size_t i = 0; ok && i < 32; i++) {
      int hi = otaHexNibble(v[i * 2]), lo = otaHexNibble(v[i * 2 + 1]);
      if (hi < 0 || lo < 0) ok = false;
      else gOta.expectedSha[i] = (uint8_t)((hi << 4) | lo);
    }
    if (!ok) { otaFail(400, "X-Firmware-SHA256 must be 64 hexadecimal characters. Nothing was changed."); return false; }
    gOta.hasExpectedSha = true;
  }
  return true;
}

static bool otaCheckHash() {
  if (gOta.hasExpectedSha && !websec::constantTimeEquals(reinterpret_cast<const char*>(gOta.shaRecv), sizeof(gOta.shaRecv),
                                reinterpret_cast<const char*>(gOta.expectedSha), sizeof(gOta.expectedSha))) {
    otaFail(422, "The firmware SHA-256 does not match X-Firmware-SHA256. Nothing was changed.");
    return false;
  }
  return true;
}

// Checks the header and app description collected from the uploaded stream.
static bool otaCheckPrefix(bool complete) {
  if (gOta.prefixLen > 0 && gOta.prefix[0] != ESP_IMAGE_HEADER_MAGIC) {
    otaFail(422, "That file is not ESP32 firmware (bad image header). Nothing was changed."); return false;
  }
  if (gOta.prefixLen >= sizeof(esp_image_header_t)) {
    esp_image_header_t hdr;
    memcpy(&hdr, gOta.prefix, sizeof(hdr));
    if (hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
      otaFail(422, "That firmware is not built for the ESP32-S3. Nothing was changed."); return false;
    }
  }
  if (gOta.prefixLen < OTA_PREFIX_SIZE) {
    if (complete) { otaFail(422, "The file has no ESP-IDF app description; not firmware for this ESP32. Nothing was changed."); return false; }
    return true;
  }
  esp_app_desc_t desc;
  memcpy(&desc, gOta.prefix + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), sizeof(desc));
  if (desc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
    otaFail(422, "The file has no ESP-IDF app description; not firmware for this ESP32. Nothing was changed."); return false;
  }
  if (strncmp(desc.project_name, OTA_PROJECT_NAME, sizeof(desc.project_name)) != 0) {
    otaFail(422, std::string("That firmware is for a different project (\"") + std::string(desc.project_name, strnlen(desc.project_name, sizeof(desc.project_name))) + "\"). Nothing was changed."); return false;
  }
  return true;
}

// Computes the image length: header, segments, padding, checksum byte, and optional SHA-256.
static bool otaParseImageLength(const uint8_t* data, size_t len) {
  OtaImageLength& p = gOta.image;
  const size_t limit = gOta.target->size;
  auto bad = []() {
    otaFail(422, "The firmware image layout is invalid. Nothing was changed.");
    return false;
  };
  auto finishSegment = [&]() -> bool {
    if (p.segmentsLeft != 0) return true;
    // The checksum is the last byte of a 16-byte block; there is always a checksum byte.
    size_t end = (p.position / 16 + 1) * 16;
    if (p.hashAppended) end += 32;
    if (end > limit) return bad();
    p.length = end;
    if (gOta.declared && gOta.declared != end) {
      otaFail(422, "X-Firmware-Size does not match the length of the firmware image. Nothing was changed.");
      return false;
    }
    return true;
  };
  size_t i = 0;
  while (i < len) {
    if (p.length) {
      // Accept the padding, checksum and optional digest, but nothing after them.
      size_t allowed = p.length - p.position;
      if (len - i > allowed) {
        otaFail(422, "The firmware file contains extra data after the end of the image. Nothing was changed.");
        return false;
      }
      p.position += len - i;
      return true;
    }
    if (p.headerLen < sizeof(p.header)) {
      size_t n = std::min(len - i, sizeof(p.header) - p.headerLen);
      memcpy(p.header + p.headerLen, data + i, n);
      p.headerLen += n; p.position += n; i += n;
      if (p.headerLen == sizeof(p.header)) {
        esp_image_header_t hdr;
        memcpy(&hdr, p.header, sizeof(hdr));
        if (hdr.segment_count == 0 || hdr.segment_count > ESP_IMAGE_MAX_SEGMENTS || hdr.hash_appended > 1) return bad();
        p.segmentsLeft = hdr.segment_count;
        p.hashAppended = hdr.hash_appended != 0;
      }
      continue;
    }
    if (p.remaining) {
      size_t n = std::min(len - i, p.remaining);
      p.remaining -= n; p.position += n; i += n;
      if (p.remaining == 0 && !finishSegment()) return false;
      continue;
    }
    size_t n = std::min(len - i, sizeof(p.segment) - p.segmentLen);
    memcpy(p.segment + p.segmentLen, data + i, n);
    p.segmentLen += n; p.position += n; i += n;
    if (p.segmentLen == sizeof(p.segment)) {
      p.segmentLen = 0;
      esp_image_segment_header_t seg;
      memcpy(&seg, p.segment, sizeof(seg));
      if (p.position > limit || seg.data_len > limit - p.position) return bad();
      p.remaining = seg.data_len;
      --p.segmentsLeft;
      if (p.remaining == 0 && !finishSegment()) return false;
    }
  }
  return true;
}

static bool otaCheckImageLength() {
  if (!gOta.image.length || gOta.received != gOta.image.length ||
      (gOta.declared && gOta.declared != gOta.image.length)) {
    otaFail(422, "The firmware file does not match the length of the firmware image. Nothing was changed.");
    return false;
  }
  return true;
}

static void handleOtaUploadChunk(AsyncWebServerRequest* req, const String& filename, size_t index,
                                 uint8_t* data, size_t len, bool final) {
  if (!gUploadMtx) return;   // middleware answers 503; never run an upload unlocked
  UploadLock lk;
  if (uploadChunkBlocked(req, index)) return;
  if (index == 0) {
    // Full Host, Origin, CSRF, token and update-password check before the slot is claimed.
    int code = 403; std::string why;
    if (!websec::checkUploadStart(req, code, why)) { rememberRefusal(req, code, why); return; }
    // One upload at a time, shared with web page uploads.
    if (gUploadOwner && gUploadOwner != req) {
      rememberRefusal(req, 409, "Another upload is in progress. Nothing was changed.");
      return;
    }
    if (gUploadOwner == req && gUploadFiles >= 1) {   // second file in the same request
      otaFail(400, "Send only one firmware file per request. Nothing was changed.");
      return;
    }
    otaCleanupSha();
    gOta = OtaUpload();
    gOta.active = true;
    gUploadOwner = req;
    gUploadIsPage = false;
    gUploadFiles = 1;
    gUploadLastChunkUs = gUploadStartedUs = esp_timer_get_time();
    gUploadCommitting = false;
    gUploadAborted = false;
    watchUploadDisconnect(req);
    gOta.expected = req->contentLength();
    if (!requestOnHomeNetwork(req)) { otaFail(403, "Firmware updates are only allowed from the home Wi-Fi network."); return; }
    if (gRestartPending) { otaFail(409, "The ESP32 is restarting. Try again in a moment."); return; }
    String fn = filename; fn.toLowerCase();
    if (!fn.endsWith(".bin")) { otaFail(415, "Choose a firmware .bin file."); return; }
    gOta.target = otaSpareSlot();
    if (!gOta.target) { otaFail(501, "This ESP32 has no spare firmware slot (partition table without OTA). Update over USB."); return; }
    if (!otaReadMetadata(req)) return;
    mbedtls_sha256_init(&gOta.sha);
    mbedtls_sha256_starts(&gOta.sha, 0);
    gOta.shaInit = true;
  }
  if (gUploadOwner != req || gUploadIsPage) return;   // chunks of a refused request
  if (!gOta.active || gOta.rejected) return;
  gUploadLastChunkUs = esp_timer_get_time();

  // Flash writing, verification and selecting the firmware run without the mutex.
  // The slot stays reserved for this request until this scope ends.
  struct ChunkWork : UploadWork {
    ChunkWork(UploadLock& l, bool installing) : UploadWork(l, installing) {}
    ~ChunkWork() {
      finish();
      if (gUploadAborted) { gUploadAborted = false; abandonUpload(); }
    }
  } work(lk, final);

  if (gOta.finished) return;   // the file already ended

  if (len > gOta.target->size - gOta.received) { otaFail(413, "The file is larger than the firmware slot. Nothing was changed."); return; }
  if (gOta.declared && len > gOta.declared - gOta.received) { otaFail(422, "The upload is larger than X-Firmware-Size. Nothing was changed."); return; }

  // The existing prefix buffer holds the image until its chip ID and project name are checked.
  // Nothing is started or written in the spare slot before the whole prefix passes.
  size_t offset = 0;
  bool flushPrefix = false;
  if (gOta.prefixLen < OTA_PREFIX_SIZE && len) {
    offset = std::min(len, OTA_PREFIX_SIZE - gOta.prefixLen);
    memcpy(gOta.prefix + gOta.prefixLen, data, offset);
    gOta.prefixLen += offset;
    if (!otaCheckPrefix(false)) return;
    flushPrefix = gOta.prefixLen == OTA_PREFIX_SIZE;
  }
  // Check the image layout before writing this chunk to flash.
  if (!otaParseImageLength(data, len)) return;

  if (flushPrefix) {
    // Content-Length is the whole multipart body, so it is not the image size.
    // Update writes to the spare slot selected from the running partition.
    size_t imageSize = gOta.declared ? gOta.declared : UPDATE_SIZE_UNKNOWN;
    if (!Update.begin(imageSize, U_FLASH)) {
      otaFail(500, std::string("Could not start the update: ") + Update.errorString()); return;
    }
    gOta.began = true;
    if (Update.write(gOta.prefix, gOta.prefixLen) != gOta.prefixLen) {
      otaFail(500, std::string("Flash write failed: ") + Update.errorString()); return;
    }
  }
  if (gOta.began && len > offset && Update.write(data + offset, len - offset) != len - offset) {
    otaFail(500, std::string("Flash write failed: ") + Update.errorString()); return;
  }
  if (len) mbedtls_sha256_update(&gOta.sha, data, len);
  gOta.received += len;

  if (final) {
    gOta.finished = true;
    gUploadCommitting = true;   // waiting for the whole request to complete
    if (gOta.shaInit) { mbedtls_sha256_finish(&gOta.sha, gOta.shaRecv); otaCleanupSha(); }
    if (gOta.received < 65536) { otaFail(422, "The file is too small to be this firmware. Nothing was changed."); return; }
    if (gOta.declared && gOta.received != gOta.declared) { otaFail(422, "Upload size does not match X-Firmware-Size. Nothing was changed."); return; }
    if (gOta.expected && gOta.received > gOta.expected) { otaFail(422, "Upload size mismatch. Nothing was changed."); return; }
    if (!otaCheckPrefix(true) || !otaCheckImageLength() || !otaCheckHash()) return;

    // Stream checks passed. Update.end() validates and selects the image only after the whole request succeeds.
    gOta.verified = true;
  }
}

// After a failed finalization, keep the running firmware as the boot image.
static void otaFinishFail(const std::string& reason) {
  gOta.began = false;
  gOta.installed = false;
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* boot = esp_ota_get_boot_partition();
  bool restored = running && boot && running->address == boot->address;
  if (!restored && running) restored = (esp_ota_set_boot_partition(running) == ESP_OK);
  otaFail(500, reason + (restored ? " The current firmware remains selected."
                                  : " Could not restore the current boot firmware. Reinstall over USB."));
}

static void handleOtaDone(AsyncWebServerRequest* req) {
  if (!gUploadMtx) { sendErr(req, 503, UPLOADS_DISABLED_MSG); return; }
  JsonDocument res;
  int code = 400;
  int errCode = 0;
  std::string errMsg;
  {
    UploadLock lk;
    if (takeRefusal(req, errCode, errMsg)) {
      // The stored refusal is sent below, after unlocking.
    } else if (gUploadWorking) {
      if (gUploadOwner == req) gUploadAborted = true;
      errCode = 409; errMsg = "Another upload operation is in progress. Nothing was changed.";
    } else if (gUploadOwner && (gUploadOwner != req || gUploadIsPage)) {
      errCode = 409; errMsg = "Another upload is in progress. Nothing was changed.";
    } else if (!gOta.active || gUploadOwner != req) {
      errCode = 400; errMsg = "No firmware file received (send multipart field 'firmware').";
    } else {
      bool interrupted = !gOta.rejected && !gOta.finished;
      bool wrongNetwork = !gOta.rejected && !requestOnHomeNetwork(req);
      bool aborted = gUploadAborted;
      bool restarting = gRestartPending;
      {
        UploadWork work(lk, true);
        if (interrupted) otaFail(422, "The upload was interrupted before the whole file arrived. Nothing was changed.");
        if (wrongNetwork) otaFail(403, "Firmware updates are only allowed from the home Wi-Fi network.");
        if (!gOta.rejected && aborted) otaFail(400, "The upload ended before the request completed. Nothing was changed.");
        if (!gOta.rejected && restarting) otaFail(409, "The ESP32 is restarting. Nothing was changed.");
        if (!gOta.rejected && (!gOta.verified || !gOta.began)) otaFail(500, "The firmware upload is not ready to install. Nothing was changed.");
        if (!gOta.rejected && gOta.declared && gOta.received != gOta.declared) otaFail(422, "Upload size does not match X-Firmware-Size. Nothing was changed.");
        if (!gOta.rejected) otaCheckImageLength();
        if (!gOta.rejected) otaCheckHash();
        if (!gOta.rejected) {
          // The whole request succeeded: select the new slot. With rollback enabled it boots as pending-verify.
          // With a declared size the last write already flushed the buffer. Without one,
          // Update was started with UPDATE_SIZE_UNKNOWN, so end(true) must flush the partial block.
          if (!Update.end(gOta.declared == 0)) {
            otaFinishFail(std::string("Could not finish the update: ") + Update.errorString() + ".");
          } else {
            gOta.began = false;
            if (Update.hasError() || !Update.isFinished()) otaFinishFail("The update did not finish.");
            else gOta.installed = true;
          }
        }
        if (gOta.rejected && gOta.began) { Update.abort(); gOta.began = false; }
        otaCleanupSha();
      }
      bool ok = !gOta.rejected && gOta.installed;
      code = ok ? 200 : gOta.code;
      if (ok) {
        res["ok"] = true;
        res["message"] = "Firmware accepted. Restarting into it now.";
        res["sha256"] = otaHex(gOta.shaRecv, sizeof(gOta.shaRecv));
        scheduleRestart(1500);
      } else {
        res["ok"] = false;
        res["detail"] = std::string(gOta.error);
      }
      gOta.active = false;
      if (gUploadOwner == req) { gUploadOwner = nullptr; gUploadFiles = 0; gUploadCommitting = false; }
      gUploadAborted = false;
    }
  }
  if (errCode) { sendErr(req, errCode, errMsg); return; }
  sendJson(req, code, res);
}

// ---- Rollback health check --------------------------------------------------
static bool gFsHealthy = false;
static bool gServerStarted = false;
static bool gOtaConfirmDone = false;
static uint32_t gLoopCount = 0;
static uint32_t gBootMs = 0;

static void otaRollbackTick() {
  gLoopCount++;
  if (gOtaConfirmDone) return;
  if (millis() - gBootMs < 8000 || gLoopCount < 200) return;   // let things run for a few seconds first
  gOtaConfirmDone = true;
  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (!running || esp_ota_get_state_partition(running, &st) != ESP_OK) return;
  if (st != ESP_OTA_IMG_PENDING_VERIFY) return;
  if (gFsHealthy && gServerStarted) {
    esp_ota_mark_app_valid_cancel_rollback();
  } else {
    Serial.println("[OTA] New firmware unhealthy; rolling back");
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}


// ============================================================================
// Wireless web page update.
// Accepts a LittleFS image for the page partition (label "spiffs", 0xC90000, 0x360000 bytes).
// - Home Wi-Fi only, like the firmware update.
// - The upload is staged in PSRAM and checked before anything on flash changes:
//   exact partition size, not ESP32 firmware, LittleFS superblock magic and geometry.
// - /settings.json, /routines.json and /schedule.json are read from the current
//   filesystem first and written back after the new image is installed.
// - The current filesystem is copied to PSRAM before writing, and written back if
//   the new image fails to write, read back, mount, or take the saved files.
// - Does not touch NVS (Wi-Fi credentials, remembered power), the partition table,
//   or either app slot.
// ============================================================================
static const char* const PAGE_KEEP_FILES[] = {"/settings.json", "/routines.json", "/schedule.json"};
static const size_t PAGE_KEEP_COUNT = 3;
static const size_t PAGE_KEEP_MAX = 256 * 1024;   // sanity limit per saved file

struct PageUpload {
  bool active = false;
  bool rejected = false;
  bool finished = false;
  int code = 400;
  std::string error;
  uint8_t* buf = nullptr;      // staged image in PSRAM
  size_t cap = 0;
  size_t received = 0;
};
static PageUpload gPage;
static volatile bool gPageUpdating = false;   // true while the filesystem is being replaced

struct KeptFile {
  bool present = false;
  std::string data;
};

static const esp_partition_t* pagePartition() {
  const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!p) p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, nullptr);
  return p;
}

static void pageFree() {
  if (gPage.buf) { free(gPage.buf); gPage.buf = nullptr; }
  gPage.cap = 0;
}

static void pageFail(int code, const std::string& msg) {
  gUploadCommitting = false;   // a failed upload is no longer being installed
  if (!gPage.rejected) { gPage.rejected = true; gPage.code = code; gPage.error = msg; }
  pageFree();
}

static void handlePageUploadChunk(AsyncWebServerRequest* req, const String& filename, size_t index,
                                  uint8_t* data, size_t len, bool final) {
  if (!gUploadMtx) return;   // middleware answers 503; never run an upload unlocked
  UploadLock lk;
  if (uploadChunkBlocked(req, index)) return;
  if (index == 0) {
    int code = 403; std::string why;
    if (!websec::checkUploadStart(req, code, why)) { rememberRefusal(req, code, why); return; }
    if (gUploadOwner && gUploadOwner != req) {
      rememberRefusal(req, 409, "Another upload is in progress. Nothing was changed.");
      return;
    }
    if (gUploadOwner == req && gUploadFiles >= 1) {
      pageFail(400, "Send only one web page file per request. Nothing was changed.");
      return;
    }
    pageFree();
    gPage = PageUpload();
    gPage.active = true;
    gUploadOwner = req;
    gUploadIsPage = true;
    gUploadFiles = 1;
    gUploadLastChunkUs = gUploadStartedUs = esp_timer_get_time();
    gUploadCommitting = false;
    gUploadAborted = false;
    watchUploadDisconnect(req);
    if (!requestOnHomeNetwork(req)) { pageFail(403, "Web page updates are only allowed from the home Wi-Fi network."); return; }
    if (gRestartPending || gPageUpdating) { pageFail(409, "The ESP32 is busy restarting or updating. Try again in a moment."); return; }
    String fn = filename; fn.toLowerCase();
    if (!fn.endsWith(".bin")) { pageFail(415, "Choose a web page image (.bin). Nothing was changed."); return; }
    const esp_partition_t* part = pagePartition();
    if (!part) { pageFail(501, "Could not find the web page storage on this ESP32. Nothing was changed."); return; }
    gPage.cap = part->size;
    gPage.buf = (uint8_t*)ps_malloc(gPage.cap);
    if (!gPage.buf) { pageFail(503, "Not enough memory to stage the web page image. Nothing was changed."); return; }
  }
  if (gUploadOwner != req || !gUploadIsPage) return;   // chunks of a refused request
  if (!gPage.active || gPage.rejected) return;
  gUploadLastChunkUs = esp_timer_get_time();
  if (index == 0 && len > 0 && data[0] == ESP_IMAGE_HEADER_MAGIC) {
    pageFail(422, "That file is ESP32 firmware, not a web page image. Use the firmware upload for it. Nothing was changed."); return;
  }
  if (gPage.received + len > gPage.cap) {
    pageFail(413, "The file is larger than the web page storage (" + std::to_string(gPage.cap / 1024) + " KB). Nothing was changed."); return;
  }
  if (len) { memcpy(gPage.buf + gPage.received, data, len); gPage.received += len; }
  if (final) { gPage.finished = true; gUploadCommitting = true; }
}

static bool pageImageLooksValid(const uint8_t* img, size_t len, size_t partSize, std::string& why) {
  if (len != partSize) {
    why = "The file is " + std::to_string(len) + " bytes, but a web page image for this ESP32 is exactly " + std::to_string(partSize) + " bytes.";
    return false;
  }
  if (img[0] == ESP_IMAGE_HEADER_MAGIC) { why = "That file is ESP32 firmware, not a web page image."; return false; }
  if (memcmp(img + 8, "littlefs", 8) != 0) { why = "That file is not a LittleFS web page image."; return false; }
  uint32_t version = 0, blockSize = 0, blockCount = 0;
  memcpy(&version, img + 20, 4);
  memcpy(&blockSize, img + 24, 4);
  memcpy(&blockCount, img + 28, 4);
  if ((version >> 16) != 2) { why = "That LittleFS image uses an unsupported version."; return false; }
  if (blockSize != 4096 || (size_t)blockCount * blockSize != partSize) {
    why = "That LittleFS image was built for a different storage size.";
    return false;
  }
  return true;
}

static bool pageReadKept(KeptFile kept[PAGE_KEEP_COUNT], std::string& why) {
  for (size_t i = 0; i < PAGE_KEEP_COUNT; i++) {
    kept[i] = KeptFile();
    if (!LittleFS.exists(PAGE_KEEP_FILES[i])) continue;
    File f = LittleFS.open(PAGE_KEEP_FILES[i], "r");
    if (!f) { why = std::string("Could not read ") + PAGE_KEEP_FILES[i] + " from the current web page storage."; return false; }
    size_t sz = f.size();
    if (sz > PAGE_KEEP_MAX) { f.close(); why = std::string(PAGE_KEEP_FILES[i]) + " is unexpectedly large."; return false; }
    kept[i].data.resize(sz);
    size_t got = sz ? f.read((uint8_t*)&kept[i].data[0], sz) : 0;
    f.close();
    if (got != sz) { why = std::string("Could not read all of ") + PAGE_KEEP_FILES[i] + "."; return false; }
    kept[i].present = true;
  }
  return true;
}

// Makes the saved files on the mounted filesystem match what was saved before the update.
static bool pageWriteKept(const KeptFile kept[PAGE_KEEP_COUNT], std::string& why) {
  for (size_t i = 0; i < PAGE_KEEP_COUNT; i++) {
    if (!kept[i].present) {
      if (LittleFS.exists(PAGE_KEEP_FILES[i])) LittleFS.remove(PAGE_KEEP_FILES[i]);
      continue;
    }
    File f = LittleFS.open(PAGE_KEEP_FILES[i], "w");
    if (!f) { why = std::string("Could not write ") + PAGE_KEEP_FILES[i] + "."; return false; }
    size_t n = kept[i].data.size() ? f.write((const uint8_t*)kept[i].data.data(), kept[i].data.size()) : 0;
    f.close();
    if (n != kept[i].data.size()) { why = std::string("Could not write all of ") + PAGE_KEEP_FILES[i] + "."; return false; }
    File chk = LittleFS.open(PAGE_KEEP_FILES[i], "r");
    if (!chk || chk.size() != kept[i].data.size()) { if (chk) chk.close(); why = std::string("Could not verify ") + PAGE_KEEP_FILES[i] + "."; return false; }
    std::string back; back.resize(chk.size());
    size_t got = back.size() ? chk.read((uint8_t*)&back[0], back.size()) : 0;
    chk.close();
    if (got != back.size() || back != kept[i].data) { why = std::string("Verify failed for ") + PAGE_KEEP_FILES[i] + "."; return false; }
  }
  return true;
}

static bool pageWritePartition(const esp_partition_t* part, const uint8_t* img) {
  if (esp_partition_erase_range(part, 0, part->size) != ESP_OK) return false;
  if (esp_partition_write(part, 0, img, part->size) != ESP_OK) return false;
  // Read back and compare.
  const size_t CH = 4096;
  uint8_t* tmp = (uint8_t*)malloc(CH);
  if (!tmp) return false;
  bool same = true;
  for (size_t off = 0; off < part->size && same; off += CH) {
    size_t n = std::min(CH, (size_t)part->size - off);
    if (esp_partition_read(part, off, tmp, n) != ESP_OK || memcmp(tmp, img + off, n) != 0) same = false;
  }
  free(tmp);
  return same;
}

static bool pageMountHealthy() {
  if (!LittleFS.begin(false)) return false;
  return LittleFS.exists("/static/index.html.gz") || LittleFS.exists("/static/index.html");
}

static void handlePageUploadDone(AsyncWebServerRequest* req) {
  if (!gUploadMtx) { sendErr(req, 503, UPLOADS_DISABLED_MSG); return; }
  JsonDocument res;
  int rcode = 0; std::string rmsg;
  {
    UploadLock lk;
    if (!takeRefusal(req, rcode, rmsg)) {
      if (gUploadWorking) {
        if (gUploadOwner == req) gUploadAborted = true;
        rcode = 409; rmsg = "Another upload operation is in progress. Nothing was changed.";
      } else if (gUploadOwner && (gUploadOwner != req || !gUploadIsPage)) {
        rcode = 409; rmsg = "Another upload is in progress. Nothing was changed.";
      } else if (!gPage.active || gUploadOwner != req) {
        rcode = 400; rmsg = "No web page file received (send multipart field 'page').";
      }
    }
  }
  if (rcode) { sendErr(req, rcode, rmsg); return; }

  UploadLock lk;
  // The slot could have timed out or been taken by another upload between the two locks.
  if (gUploadWorking || gUploadOwner != req || !gUploadIsPage || !gPage.active) {
    lk.unlock();
    sendErr(req, 400, "No web page file received (send multipart field 'page').");
    return;
  }
  const bool aborted = gUploadAborted;
  // Validation, backups and the filesystem rewrite run without the mutex.
  // The owner keeps the slot, and disconnects are deferred until this install ends.
  UploadWork work(lk, true);
  if (aborted) pageFail(400, "The upload ended before the request completed. Nothing was changed.");
  if (!gPage.rejected && !gPage.finished) pageFail(422, "The upload was interrupted before the whole file arrived. Nothing was changed.");
  if (!gPage.rejected && !requestOnHomeNetwork(req)) pageFail(403, "Web page updates are only allowed from the home Wi-Fi network.");
  const esp_partition_t* part = pagePartition();
  std::string why;
  if (!gPage.rejected && (!part || !pageImageLooksValid(gPage.buf, gPage.received, part->size, why))) {
    pageFail(422, (why.empty() ? std::string("Could not find the web page storage.") : why) + " Nothing was changed.");
  }

  KeptFile kept[PAGE_KEEP_COUNT];
  uint8_t* backup = nullptr;
  if (!gPage.rejected) {
    if (!gFsHealthy) pageFail(500, "The current web page storage is not mounted, so the saved settings could not be kept. Nothing was changed.");
  }
  if (!gPage.rejected && !pageReadKept(kept, why)) pageFail(500, why + " Nothing was changed.");
  if (!gPage.rejected) {
    backup = (uint8_t*)ps_malloc(part->size);
    if (!backup) pageFail(503, "Not enough memory to back up the current web page. Nothing was changed.");
    else if (esp_partition_read(part, 0, backup, part->size) != ESP_OK) pageFail(500, "Could not back up the current web page. Nothing was changed.");
  }

  bool ok = !gPage.rejected;
  int code = ok ? 200 : gPage.code;
  std::string msg = ok ? "" : gPage.error;

  if (ok) {
    gPageUpdating = true;
    gUploadCommitting = true;   // installing: a disconnect must not free the slot mid-write
    connlog::add("note", "Web page update started from the web page");
    LittleFS.end();
    bool wrote = pageWritePartition(part, gPage.buf);
    std::string failWhy;
    if (!wrote) failWhy = "Writing the new web page failed.";
    if (wrote) {
      if (!pageMountHealthy()) { failWhy = "The new web page image did not mount or has no start page."; wrote = false; }
      else if (!pageWriteKept(kept, failWhy)) { wrote = false; LittleFS.end(); }
    }
    if (wrote) {
      msg = "Web page updated. Your settings, routines and schedule were kept. Restarting...";
      connlog::add("note", "Web page update installed; settings, routines and schedule kept");
      scheduleRestart(1500);
    } else {
      // Restore the previous filesystem exactly as it was.
      LittleFS.end();   // safe even if the mount above failed
      bool restored = pageWritePartition(part, backup);
      bool remounted = pageMountHealthy();
      gFsHealthy = remounted;
      ok = false;
      code = 500;
      msg = failWhy + (restored && remounted ? " The previous web page was restored, with your settings, routines and schedule."
                                             : " Restoring the previous web page did not fully succeed. Reinstall the page over USB if the page does not load.");
      connlog::add("note", "Web page update failed; previous page " + std::string(restored && remounted ? "restored" : "restore incomplete"));
    }
    gPageUpdating = false;
  }
  if (backup) free(backup);
  pageFree();
  work.finish();
  gPage.active = false;
  if (gUploadOwner == req) { gUploadOwner = nullptr; gUploadFiles = 0; }
  gUploadCommitting = false;   // cleared on success and on every failure path
  gUploadAborted = false;
  res["ok"] = ok;
  if (ok) res["message"] = msg; else res["detail"] = msg;
  lk.unlock();
  sendJson(req, code, res);
}

// Frees the shared upload slot and drops any partial upload it holds.
static void releaseUploadSlot() {
  UploadLock lk;
  if (gUploadWorking) { gUploadAborted = true; return; }   // the active worker releases it later
  if (gUploadOwner && !gUploadIsPage) {
    {
      // Keep the slot reserved while the partial firmware write is aborted.
      UploadWork work(lk, false);
      otaFail(400, "Upload ended.");
      otaCleanupSha();
      gOta.active = false;
    }
  } else if (gUploadOwner) {
    pageFail(400, "Upload ended.");
    gPage.active = false;
  }
  gUploadOwner = nullptr;
  gUploadFiles = 0;
  gUploadCommitting = false;
  gUploadAborted = false;
}

// Called when the security checks refuse a request, because its completion handler
// will not run. Frees the upload slot if that request holds it.
static void releaseUploadIfRefused(AsyncWebServerRequest* req) {
  if (!gUploadMtx) return;
  UploadLock lk;
  forgetRefusal(req);
  if (gUploadOwner != req) return;
  if (gUploadWorking) { gUploadAborted = true; return; }
  abandonUpload();
}

// If the client goes away before its upload completes, free the slot immediately.
// Only an install or filesystem rewrite that is actually running keeps the slot;
// in that case the handler frees it when that work ends.
static void watchUploadDisconnect(AsyncWebServerRequest* req) {
  req->onDisconnect([req]() {
    if (!gUploadMtx) return;
    UploadLock lk;
    forgetRefusal(req);
    if (gUploadOwner != req) return;
    if (gUploadWorking || gUploadInstalling || gPageUpdating) { gUploadAborted = true; return; }
    abandonUpload();
  });
}

// Frees the slot after 45 seconds without data, or 5 minutes after the upload began.
static void uploadTimeoutTick() {
  if (!gUploadMtx) return;
  UploadLock lk;
  expireRefusalsLocked();
  if (!gUploadOwner || gRestartPending) return;
  if (gUploadWorking || gUploadInstalling || gPageUpdating) return;
  int64_t now = esp_timer_get_time();
  // Overall limit also covers an upload whose final chunk arrived but whose request never completed.
  if (now - gUploadStartedUs > UPLOAD_TOTAL_TIMEOUT_US) {
    connlog::add("note", "Upload exceeded 5 minutes; upload slot released");
    abandonUpload();
    return;
  }
  // Also applies after the final file chunk while the request is unfinished.
  if (now - gUploadLastChunkUs > UPLOAD_IDLE_TIMEOUT_US) {
    connlog::add("note", "Upload timed out; upload slot released");
    abandonUpload();
  }
}

static void setupPageUpdateRoutes() {
  server.on(AsyncURIMatcher::exact("/api/device/page-update"), HTTP_POST, handlePageUploadDone, handlePageUploadChunk);
  server.on(AsyncURIMatcher::exact("/api/device/page-update"), HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    const esp_partition_t* part = pagePartition();
    doc["supported"] = part != nullptr;
    doc["image_size"] = part ? (uint32_t)part->size : 0;
    doc["home_network"] = requestOnHomeNetwork(req);
    sendJson(req, 200, doc);
  });
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  gBootMs = millis();
  connlog::boot();
  powerStateLoad();

  gStateMtx = xSemaphoreCreateRecursiveMutex();
  gUploadMtx = xSemaphoreCreateRecursiveMutex();
  if (!gUploadMtx) {
    // Fail closed without a restart loop: the lights and web server still work,
    // and firmware can still be installed over USB.
    websec::uploadsDisabled = true;
    Serial.println("[error] Could not create the upload mutex; firmware and web page uploads are disabled until restart");
    connlog::add("error", "Could not create the upload mutex; uploads disabled until restart");
  }

  if (!LittleFS.begin(false)) {
    Serial.println("[FS] LittleFS mount failed!");
    gFsHealthy = false;
  } else {
    gFsHealthy = LittleFS.exists("/static/index.html.gz") || LittleFS.exists("/static/index.html");
    storage::loadSettings(gSettings);
    storage::loadRoutines(gRoutines);
    storage::loadSchedule(gSteps);
  }

  auto publishSse = [](const char* evType, const std::string& json) {
    if (sse.count() > 0) sse.send(json.c_str(), evType, millis());
  };

  gBle.onEvent = publishSse;
  gBle.isVividEnabled = []() { StateLock lk; return gSettings.vivid; };
  gBle.onConnected = []() { StateLock lk; gSched.onConnected(); };
  gBle.begin();

  gTwinkle.bind(&gBle);
  gTwinkle.getTotalPixels = []() { StateLock lk; return gSettings.total_pixels; };
  gTwinkle.colorOut = colorOut;
  gTwinkle.onEvent = publishSse;

  gSched.steps = &gSteps;
  gSched.settings = &gSettings;
  gSched.linkState = []() { return gBle.state(); };
  gSched.findRoutine = [](const std::string& id) -> const Routine* { return findRoutineByIdLocked(id); };
  gSched.requestPrestepReconnect = []() { gBle.requestConnect(); };
  gSched.onEvent = publishSse;
  gSched.executeStep = [](const ScheduleStep& step, const std::string& reason, std::string& resultOut) -> bool {
    gTwinkle.stop("a schedule step ran");
    std::vector<melk::Frame9> frames;
    std::string err;
    bool startTwinkle = false;
    TwinkleCfg twCfg;

    if (step.action_type == "off") {
      frames.push_back(melk::pktPower(false));
    } else if (step.action_type == "on") {
      frames.push_back(melk::pktPower(true));
      if (step.brightness >= 0) {
        melk::Frame9 br;
        if (melk::pktBrightness(step.brightness, br, &err)) frames.push_back(br);
      }
    } else if (step.action_type == "routine") {
      const Routine* rp = findRoutineByIdLocked(step.routine_id);
      if (!rp) { resultOut = "missing routine"; return false; }
      if (!buildRoutineFrames(*rp, gSettings.total_pixels, step.brightness, frames, err)) {
        resultOut = "error: " + err; return false;
      }
      if (rp->kind == "twinkle") { startTwinkle = true; twCfg = rp->twinkle; }
    }
    int httpErr = 0; std::string errMsg;
    std::vector<melk::Frame9> framesCopy = frames;   // inspect a copy; enqueue moves the vector
    if (!gBle.enqueue(std::move(frames), "", "schedule", httpErr, errMsg)) {
      resultOut = "error: " + errMsg;
      return false;
    }
    rememberPowerFromFrames(framesCopy);
    if (startTwinkle) gTwinkle.start(twCfg);
    resultOut = "ran";
    return true;
  };

  websec::begin();
  gWifi.setCsrfToken(websec::csrfToken());
  gWifi.begin();
  installSecurityChecks();
  setupRoutes();
  server.begin();
  gServerStarted = true;
}

void loop() {
  if (gRestartPending && (int32_t)(millis() - gRestartAtMs) >= 0) {
    Serial.flush();
    ESP.restart();
  }
  otaRollbackTick();
  gWifi.tick();
  uploadTimeoutTick();
  gBle.tick();
  gTwinkle.tick();
  {
    StateLock lk;
    gSched.tick();
  }
  delay(5);
}
