#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
//
// Request checks for the web server. Every request passes through
// websec::check() (installed as server middleware) before its handler runs:
//   1. Host allowlist (DNS-rebinding protection): rgb-lights.local, the current
//      home-Wi-Fi (STA) IP, or the setup-network (AP) IP, with an optional port.
//   2. Origin / Referer: when present, they must name this board.
//   3. Access token (BRIDGE_API_TOKEN) on every /api/ route, on /wifi, /pair and
//      the event stream. Accepted as "Authorization: Bearer <token>", the
//      "X-RGB-Token" header, or the rgb_session cookie, which holds a random
//      session ID created by POST /api/login (valid 12 hours).
//   6. Lockout: wrong access tokens (login or API) and wrong update passwords
//      are counted separately per client address. Each counter has its own
//      lockout, and after repeated failures that address gets 429 for a growing time.
//   4. Cross-site request forgery: every state-changing request (anything other
//      than GET/HEAD) must carry the token in a request header, or, for the
//      plain HTML Wi-Fi form, the per-boot CSRF value in a hidden field.
//   5. JSON bodies must be sent as Content-Type: application/json.
// The token travels over plain HTTP, so the board belongs on a trusted network.
#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <cstring>
#include <string>
#include <vector>
#include <cstring>
#include "bridge_types.h"
#include "build_secrets.h"

namespace websec {

static constexpr const char* COOKIE_NAME = "rgb_session";
static constexpr const char* MDNS_NAME = "rgb-lights.local";

// Per-boot value for the HTML Wi-Fi form (forms cannot send custom headers).
static char gCsrf[33] = {0};

inline void begin() {
  static const char* hex = "0123456789abcdef";
  for (int i = 0; i < 16; i++) {
    uint8_t b = (uint8_t)esp_random();
    gCsrf[2 * i] = hex[b >> 4];
    gCsrf[2 * i + 1] = hex[b & 0x0F];
  }
  gCsrf[32] = 0;
}

inline const char* csrfToken() { return gCsrf; }

// Compares in time that does not depend on where the first difference is.
inline bool constantTimeEquals(const char* a, size_t alen, const char* b, size_t blen) {
  if (!a || !b || blen == 0) return false;
  uint8_t diff = (alen == blen) ? 0 : 1;
  for (size_t i = 0; i < alen; i++) diff |= (uint8_t)(a[i] ^ b[alen == blen ? i : i % blen]);
  return diff == 0;
}

inline bool tokenMatches(const String& v) {
  return constantTimeEquals(v.c_str(), v.length(), BRIDGE_API_TOKEN, strlen(BRIDGE_API_TOKEN));
}

inline bool otaPasswordMatches(const String& v) {
  return constantTimeEquals(v.c_str(), v.length(), BRIDGE_OTA_PASSWORD, strlen(BRIDGE_OTA_PASSWORD));
}

inline String headerValue(AsyncWebServerRequest* req, const char* name) {
  const AsyncWebHeader* h = req->getHeader(name);
  return h ? h->value() : String();
}

inline String lower(String s) { s.toLowerCase(); return s; }

// Splits "host[:port]" and checks it against the board's own names and addresses.
inline bool hostAllowed(String host) {
  host.trim();
  host.toLowerCase();
  if (!host.length() || host.length() > 64) return false;
  int colon = host.indexOf(':');
  if (colon >= 0) {
    String port = host.substring(colon + 1);
    if (port != "80") return false;
    host = host.substring(0, colon);
  }
  if (host.endsWith(".")) host.remove(host.length() - 1);   // fully qualified form
  if (host == MDNS_NAME) return true;
  if (WiFi.status() == WL_CONNECTED) {
    IPAddress sta = WiFi.localIP();
    if (sta != IPAddress((uint32_t)0) && host == sta.toString()) return true;
  }
  wifi_mode_t mode = WiFi.getMode();
  if (mode == WIFI_AP || mode == WIFI_AP_STA) {
    IPAddress ap = WiFi.softAPIP();
    if (ap != IPAddress((uint32_t)0) && host == ap.toString()) return true;
  }
  return false;
}

// Extracts the host[:port] part of an Origin or Referer value ("http://host[:port]/path").
inline bool urlHost(const String& url, String& out) {
  String u = url;
  u.trim();
  int scheme = u.indexOf("://");
  if (scheme < 0) return false;
  if (lower(u.substring(0, scheme)) != "http") return false;   // the board only serves http
  String rest = u.substring(scheme + 3);
  int slash = rest.indexOf('/');
  if (slash >= 0) rest = rest.substring(0, slash);
  if (!rest.length() || rest.indexOf('@') >= 0) return false;
  out = rest;
  return true;
}

inline String cookieValue(AsyncWebServerRequest* req) {
  String c = headerValue(req, "Cookie");
  int start = 0;
  while (start < (int)c.length()) {
    int end = c.indexOf(';', start);
    if (end < 0) end = c.length();
    String part = c.substring(start, end);
    part.trim();
    String prefix = String(COOKIE_NAME) + "=";
    if (part.startsWith(prefix)) return part.substring(prefix.length());
    start = end + 1;
  }
  return String();
}

inline String bearerToken(AsyncWebServerRequest* req) {
  String a = headerValue(req, "Authorization");
  if (a.length() > 7 && lower(a.substring(0, 7)) == "bearer ") {
    String t = a.substring(7);
    t.trim();
    return t;
  }
  return String();
}

// Token carried in a request header (cannot be set by a cross-site HTML form).
inline bool headerTokenOk(AsyncWebServerRequest* req) {
  if (req->hasHeader("X-RGB-Token") && tokenMatches(headerValue(req, "X-RGB-Token"))) return true;
  String b = bearerToken(req);
  return b.length() && tokenMatches(b);
}

// ---- Sessions ---------------------------------------------------------------
// A successful sign-in creates a random session ID (128 bits from esp_random).
// The browser keeps only that ID, in an HttpOnly cookie. Sessions live 12 hours
// or until sign-out or restart. API clients can keep using the token directly.
static constexpr size_t SESSION_SLOTS = 6;
static constexpr int64_t SESSION_LIFETIME_US = 12LL * 60LL * 60LL * 1000000LL;

// 64-bit microseconds since boot: does not roll over in practice.
inline int64_t nowUs() { return esp_timer_get_time(); }
struct SessionSlot { char id[33]; int64_t createdUs; bool used; };
static SessionSlot gSessions[SESSION_SLOTS];

inline void randomHex(char* out, size_t bytes) {
  static const char* hex = "0123456789abcdef";
  for (size_t i = 0; i < bytes; i++) {
    uint8_t b = (uint8_t)esp_random();
    out[2 * i] = hex[b >> 4];
    out[2 * i + 1] = hex[b & 0x0F];
  }
  out[2 * bytes] = 0;
}

inline bool sessionValid(const String& id) {
  if (id.length() != 32) return false;
  for (auto& s : gSessions) {
    if (!s.used) continue;
    if (nowUs() - s.createdUs > SESSION_LIFETIME_US) { s.used = false; s.id[0] = 0; continue; }
    if (constantTimeEquals(id.c_str(), id.length(), s.id, 32)) return true;
  }
  return false;
}

// Creates a session and writes its ID to out (33 bytes). Reuses expired slots, then the oldest.
inline void sessionCreate(char* out) {
  randomHex(out, 16);
  SessionSlot* pick = nullptr;
  for (auto& s : gSessions) {
    if (!s.used || nowUs() - s.createdUs > SESSION_LIFETIME_US) { pick = &s; break; }
    if (!pick || s.createdUs < pick->createdUs) pick = &s;
  }
  memcpy(pick->id, out, 33);
  pick->createdUs = nowUs();
  pick->used = true;
}

inline void sessionDestroy(const String& id) {
  if (id.length() != 32) return;
  for (auto& s : gSessions) {
    if (s.used && constantTimeEquals(id.c_str(), id.length(), s.id, 32)) { s.used = false; s.id[0] = 0; }
  }
}

inline bool cookieSessionOk(AsyncWebServerRequest* req) {
  String c = cookieValue(req);
  return c.length() && sessionValid(c);
}

inline bool authenticated(AsyncWebServerRequest* req) {
  return headerTokenOk(req) || cookieSessionOk(req);
}

// ---- Lockout after repeated wrong credentials -------------------------------
// Two separate counters per client address:
//   TOKEN: wrong access tokens, from the sign-in form or from request headers.
//   OTA:   wrong or missing update passwords on firmware and web page uploads.
// After 5 failures of one kind, that address is refused with 429 for that kind
// of request for 60 seconds; each further lockout doubles the wait, up to 1 hour.
// A correct credential resets that kind's count. Failures older than 1 hour are forgotten.
enum class FailKind : uint8_t { Token = 0, Ota = 1 };
static constexpr size_t FAIL_KINDS = 2;

struct FailSlot {
  uint32_t ip = 0;
  uint8_t fails = 0;
  uint8_t lockouts = 0;
  int64_t lockedUntilUs = 0;
  int64_t lastFailUs = 0;
  bool used = false;
};
static constexpr size_t FAIL_SLOTS = 8;
static constexpr uint8_t FAILS_BEFORE_LOCK = 5;
static constexpr int64_t LOCK_BASE_US = 60000000LL;
static constexpr int64_t LOCK_CAP_US = 3600000000LL;
static FailSlot gFails[FAIL_KINDS][FAIL_SLOTS];

inline uint32_t clientIp(AsyncWebServerRequest* req) {
  return req->client() ? (uint32_t)req->client()->remoteIP() : 0;
}

inline bool slotLocked(const FailSlot& f, int64_t now) {
  return f.used && f.lockedUntilUs && f.lockedUntilUs > now;
}

// Finds this address's slot for one kind. When creating and the table is full:
// reuse an unused slot, else the least recently failed unlocked slot, and only
// if every slot is locked, the locked slot whose lockout ends first.
inline FailSlot* failSlot(FailKind kind, uint32_t ip, bool create) {
  FailSlot* table = gFails[(size_t)kind];
  int64_t now = nowUs();
  FailSlot* free_ = nullptr;
  FailSlot* oldestUnlocked = nullptr;
  FailSlot* earliestLocked = nullptr;
  for (size_t i = 0; i < FAIL_SLOTS; i++) {
    FailSlot& f = table[i];
    if (f.used && f.ip == ip) return &f;
    if (!f.used) { if (!free_) free_ = &f; continue; }
    if (slotLocked(f, now)) {
      if (!earliestLocked || f.lockedUntilUs < earliestLocked->lockedUntilUs) earliestLocked = &f;
    } else if (!oldestUnlocked || f.lastFailUs < oldestUnlocked->lastFailUs) {
      oldestUnlocked = &f;
    }
  }
  if (!create) return nullptr;
  FailSlot* f = free_ ? free_ : (oldestUnlocked ? oldestUnlocked : earliestLocked);
  *f = FailSlot();
  f->ip = ip;
  f->used = true;
  return f;
}

// Seconds remaining in this kind of lockout for this client, or 0.
inline uint32_t lockedFor(AsyncWebServerRequest* req, FailKind kind) {
  FailSlot* f = failSlot(kind, clientIp(req), false);
  if (!f || !f->lockedUntilUs) return 0;
  int64_t left = f->lockedUntilUs - nowUs();
  if (left <= 0) { f->lockedUntilUs = 0; f->fails = 0; return 0; }
  return (uint32_t)((left + 999999) / 1000000);
}

// Longest remaining lockout of either kind, for requests that need both.
inline uint32_t lockedForAny(AsyncWebServerRequest* req) {
  uint32_t a = lockedFor(req, FailKind::Token);
  uint32_t b = lockedFor(req, FailKind::Ota);
  return a > b ? a : b;
}

inline void noteAuthFailure(AsyncWebServerRequest* req, FailKind kind) {
  FailSlot* f = failSlot(kind, clientIp(req), true);
  int64_t now = nowUs();
  if (slotLocked(*f, now)) return;   // already locked: do not extend
  if (now - f->lastFailUs > LOCK_CAP_US) { f->fails = 0; f->lockouts = 0; }
  f->lastFailUs = now;
  if (f->fails < 250) f->fails++;
  if (f->fails >= FAILS_BEFORE_LOCK) {
    int64_t us = LOCK_BASE_US;
    for (uint8_t i = 0; i < f->lockouts && us < LOCK_CAP_US; i++) us *= 2;
    if (us > LOCK_CAP_US) us = LOCK_CAP_US;
    if (f->lockouts < 250) f->lockouts++;
    f->fails = 0;
    f->lockedUntilUs = now + us;
  }
}

inline void noteAuthSuccess(AsyncWebServerRequest* req, FailKind kind) {
  FailSlot* f = failSlot(kind, clientIp(req), false);
  if (f && !slotLocked(*f, nowUs())) *f = FailSlot();
}

inline void denyLocked(AsyncWebServerRequest* req, uint32_t secs, bool json) {
  String msg = "Too many wrong attempts. Try again in " + String(secs) + " seconds.";
  AsyncWebServerResponse* res;
  if (json) res = req->beginResponse(429, "application/json", String("{\"detail\":\"") + msg + "\"}");
  else res = req->beginResponse(429, "text/plain; charset=utf-8", msg);
  res->addHeader("Cache-Control", "no-store");
  res->addHeader("Retry-After", String(secs));
  req->send(res);
}

// Firmware and web page uploads also need the separate update password.
inline bool otaPasswordOk(AsyncWebServerRequest* req) {
  return req->hasHeader("X-OTA-Password") && otaPasswordMatches(headerValue(req, "X-OTA-Password"));
}

// Fixed routes are registered with AsyncURIMatcher::exact(), so their paths match
// the paths checked by the middleware.
inline bool isUploadPath(const String& u) {
  return u == "/api/device/update" || u == "/api/device/page-update";
}

// Pages and files anyone may load; they contain no settings or network details.
inline bool isPublicPath(const String& u, WebRequestMethod m) {
  if (m != HTTP_GET && m != HTTP_HEAD) return false;
  if (u == "/" || u == "/login" || u == "/favicon.ico" || u == "/apple-touch-icon.png" ||
      u == "/apple-touch-icon-precomposed.png" || u == "/manifest.webmanifest" || u == "/manifest.json") return true;
  if (u.startsWith("/static/") && u.indexOf("..") < 0) return true;
  return false;
}

// Any API request that carries a body must label it as JSON (uploads are multipart).
inline bool isJsonBodyPath(AsyncWebServerRequest* req) {
  const String& u = req->url();
  if (!u.startsWith("/api/")) return false;
  if (isUploadPath(u)) return false;
  WebRequestMethod m = req->method();
  if (m != HTTP_POST && m != HTTP_PUT && m != HTTP_PATCH) return false;
  if (req->contentLength() > 0 || m == HTTP_PUT || m == HTTP_PATCH) return true;
  // Chunked bodies have no Content-Length.
  String te = lower(headerValue(req, "Transfer-Encoding"));
  return te.indexOf("chunked") >= 0;
}

inline bool contentTypeIsJson(AsyncWebServerRequest* req) {
  String ct = lower(req->contentType());
  ct.trim();
  return ct == "application/json" || ct.startsWith("application/json;");
}

inline void addSecurityHeaders(AsyncWebServerResponse* res) {
  if (!res) return;
  res->addHeader("X-Content-Type-Options", "nosniff");
  res->addHeader("X-Frame-Options", "DENY");
  res->addHeader("Referrer-Policy", "no-referrer");
  res->addHeader("Content-Security-Policy",
                 "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; "
                 "connect-src 'self'; font-src 'self'; manifest-src 'self'; object-src 'none'; "
                 "base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
}

inline void deny(AsyncWebServerRequest* req, int code, const char* detail, bool json) {
  AsyncWebServerResponse* res;
  if (json) {
    String body = String("{\"detail\":\"") + detail + "\"}";
    res = req->beginResponse(code, "application/json", body);
  } else {
    res = req->beginResponse(code, "text/plain; charset=utf-8", detail);
  }
  res->addHeader("Cache-Control", "no-store");
  if (code == 401) res->addHeader("WWW-Authenticate", "Bearer realm=\"rgb-lights\"");
  req->send(res);
}

// Set on a request when the upload callback or the middleware has already counted
// a credential success or failure for it. The attribute table compares key pointers,
// so every access uses this same array.
static constexpr char UPLOAD_AUTH_COUNTED[] = "bridge_upload_auth_counted";
inline bool uploadAuthCounted(AsyncWebServerRequest* req) {
  return req->hasAttribute(UPLOAD_AUTH_COUNTED);
}
inline void markUploadAuthCounted(AsyncWebServerRequest* req) {
  req->setAttribute(UPLOAD_AUTH_COUNTED, true);
}

// Permanent: set at startup if the upload mutex could not be created.
static bool uploadsDisabled = false;

struct FixedRoute {
  AsyncURIMatcher uri;
  WebRequestMethodComposite method;
};
static std::vector<FixedRoute> fixedRoutes;

struct RouteMethods {
  bool known = false;
  bool allowed = false;
  String allow;
  void add(WebRequestMethod requested, WebRequestMethodComposite methods) {
    known = true;
    if (methods.matches(requested)) allowed = true;
    static const struct { WebRequestMethod method; const char* name; } names[] = {
      {AsyncWebRequestMethod::HTTP_GET, "GET"}, {AsyncWebRequestMethod::HTTP_POST, "POST"},
      {AsyncWebRequestMethod::HTTP_PUT, "PUT"}, {AsyncWebRequestMethod::HTTP_PATCH, "PATCH"},
      {AsyncWebRequestMethod::HTTP_DELETE, "DELETE"}
    };
    for (const auto& item : names) {
      if (methods.matches(item.method)) {
        if (allow.length()) allow += ", ";
        allow += item.name;
      }
    }
  }
};

inline RouteMethods routeMethods(AsyncWebServerRequest* req) {
  const String& u = req->url();
  WebRequestMethod m = req->method();
  RouteMethods r;
  for (const auto& route : fixedRoutes) {
    if (route.uri.matches(req)) r.add(m, route.method);
  }
  if (u == "/api/events") r.add(m, AsyncWebRequestMethod::HTTP_GET);
  if (u.startsWith("/static/")) r.add(m, AsyncWebRequestMethod::HTTP_GET);
  auto dynamic = [&](const char* prefix, bool routines) {
    size_t start = strlen(prefix);
    if (!u.startsWith(prefix) || u.length() <= start) return;
    int slash = u.indexOf('/', start);
    if (slash < 0) {
      if (routines) {
        r.add(m, AsyncWebRequestMethod::HTTP_PATCH);
        r.add(m, AsyncWebRequestMethod::HTTP_DELETE);
      } else {
        r.add(m, AsyncWebRequestMethod::HTTP_PUT);
        r.add(m, AsyncWebRequestMethod::HTTP_DELETE);
      }
    } else {
      String sub = u.substring(slash + 1);
      if ((routines && sub == "apply") || (!routines && sub == "run"))
        r.add(m, AsyncWebRequestMethod::HTTP_POST);
    }
  };
  dynamic("/api/routines/", true);
  dynamic("/api/schedule/steps/", false);
  return r;
}

// Called only after the request passed its security checks.
inline bool routeAllowed(AsyncWebServerRequest* req) {
  RouteMethods r = routeMethods(req);
  if (r.allowed) return true;
  const bool api = req->url().startsWith("/api/");
  if (!r.known) {
    deny(req, 404, "not found", api);
    return false;
  }
  String body = api ? String("{\"detail\":\"Method not allowed\"}") : String("Method not allowed");
  AsyncWebServerResponse* res = req->beginResponse(405, api ? "application/json" : "text/plain; charset=utf-8", body);
  res->addHeader("Allow", r.allow);
  res->addHeader("Cache-Control", "no-store");
  req->send(res);
  return false;
}

// Returns true when the request may continue to its handler.
inline bool check(AsyncWebServerRequest* req) {
  const String& u = req->url();
  const bool api = u.startsWith("/api/");
  const WebRequestMethod m = req->method();
  const bool safe = (m == HTTP_GET || m == HTTP_HEAD || m == HTTP_OPTIONS);

  // 1. Host allowlist
  String host = req->hasHeader("Host") ? headerValue(req, "Host") : req->host();
  if (!hostAllowed(host)) {
    deny(req, 403, "Forbidden: unknown Host header", api);
    return false;
  }
  String hostNorm = lower(host);
  hostNorm.trim();

  // 2. Origin and Referer must name this board when a browser sends them
  if (req->hasHeader("Origin")) {
    String oh;
    if (!urlHost(headerValue(req, "Origin"), oh) || !hostAllowed(oh)) {
      deny(req, 403, "Forbidden: request came from another website", api);
      return false;
    }
  }
  if (req->hasHeader("Referer")) {
    String rh;
    String ref = headerValue(req, "Referer");
    if (ref.length() && !((urlHost(ref, rh)) && hostAllowed(rh))) {
      deny(req, 403, "Forbidden: request came from another website", api);
      return false;
    }
  }

  if (isPublicPath(u, m)) return routeAllowed(req);

  // 6. Locked-out clients cannot try credentials again until the wait is over.
  //    Every upload POST, with or without a file, is refused while either the
  //    token lockout or the update-password lockout is active.
  const bool upload = isUploadPath(u) && m == HTTP_POST;
  {
    uint32_t wait = upload ? lockedForAny(req) : lockedFor(req, FailKind::Token);
    if (wait) { denyLocked(req, wait, api); return false; }
  }
  const bool countHere = !upload || !uploadAuthCounted(req);

  // Login: the token is in the JSON body; cross-site pages cannot send JSON.
  if (u == "/api/login" && m == HTTP_POST) {
    if (!contentTypeIsJson(req)) { deny(req, 415, "Send Content-Type: application/json", true); return false; }
    return true;
  }

  // 3. Access token
  if (!authenticated(req)) {
    // Count only requests that presented a wrong credential, not requests with none.
    bool presented = req->hasHeader("X-RGB-Token") || req->hasHeader("Authorization");
    if (presented && countHere) {
      noteAuthFailure(req, FailKind::Token);
      if (upload) markUploadAuthCounted(req);
    }
    deny(req, 401, "Access token required. Sign in on the login page, or send Authorization: Bearer <BRIDGE_API_TOKEN>.", api);
    return false;
  }

  if (!safe) {
    // 4. CSRF: a cross-site page can make the browser send the cookie, but not a custom header.
    bool headerProof = headerTokenOk(req) || req->hasHeader("X-Requested-With");
    if (!headerProof && u == "/wifi" && m == HTTP_POST && req->hasParam("csrf", true)) {
      String v = req->getParam("csrf", true)->value();
      headerProof = constantTimeEquals(v.c_str(), v.length(), gCsrf, strlen(gCsrf));
    }
    if (!headerProof) {
      deny(req, 403, "Forbidden: state-changing requests must send the token in the X-RGB-Token or Authorization header", api);
      return false;
    }
    // Report unknown paths and unsupported methods only after lockout, authentication and CSRF checks.
    {
      RouteMethods route = routeMethods(req);
      if (!route.allowed) {
        if (countHere && headerTokenOk(req)) noteAuthSuccess(req, FailKind::Token);
        return routeAllowed(req);
      }
    }
    // 5. JSON handlers only accept JSON bodies
    if (isJsonBodyPath(req) && !contentTypeIsJson(req)) {
      deny(req, 415, "Send Content-Type: application/json", true);
      return false;
    }
    // Firmware and web page images need the update password as well
    if (upload && !otaPasswordOk(req)) {
      if (countHere) {
        noteAuthFailure(req, FailKind::Ota);
        markUploadAuthCounted(req);
      }
      deny(req, 403, "Update password missing or wrong (X-OTA-Password header). Nothing was changed.", true);
      return false;
    }
  }
  if (countHere && headerTokenOk(req)) noteAuthSuccess(req, FailKind::Token);
  if (upload) {
    if (countHere) {
      // A successful file-less upload POST resets the counters, like a first chunk.
      noteAuthSuccess(req, FailKind::Ota);
      markUploadAuthCounted(req);
    }
    if (uploadsDisabled) {
      deny(req, 503, "Uploads are disabled because the upload lock could not be created. Nothing was changed.", true);
      return false;
    }
  }
  return routeAllowed(req);
}

// Full check for the first chunk of an upload. Upload chunks arrive before the
// middleware runs, so the upload handler calls this before claiming the upload slot.
// On failure, code and message describe the refusal.
inline bool checkUploadStart(AsyncWebServerRequest* req, int& code, std::string& msg) {
  String host = req->hasHeader("Host") ? headerValue(req, "Host") : req->host();
  if (!hostAllowed(host)) { code = 403; msg = "Forbidden: unknown Host header. Nothing was changed."; return false; }
  if (req->hasHeader("Origin")) {
    String oh;
    if (!urlHost(headerValue(req, "Origin"), oh) || !hostAllowed(oh)) {
      code = 403; msg = "Forbidden: request came from another website. Nothing was changed."; return false;
    }
  }
  if (req->hasHeader("Referer")) {
    String rh;
    String ref = headerValue(req, "Referer");
    if (ref.length() && !(urlHost(ref, rh) && hostAllowed(rh))) {
      code = 403; msg = "Forbidden: request came from another website. Nothing was changed."; return false;
    }
  }
  uint32_t wait = lockedForAny(req);
  if (wait) { code = 429; msg = "Too many wrong attempts. Try again later. Nothing was changed."; return false; }
  // A second file in the same request must not count that request again.
  const bool counted = uploadAuthCounted(req);
  if (!authenticated(req)) {
    bool presented = req->hasHeader("X-RGB-Token") || req->hasHeader("Authorization");
    if (presented && !counted) { noteAuthFailure(req, FailKind::Token); markUploadAuthCounted(req); }
    code = 401; msg = "Access token required. Nothing was changed."; return false;
  }
  bool headerProof = headerTokenOk(req) || req->hasHeader("X-Requested-With");
  if (!headerProof) {
    code = 403; msg = "Forbidden: uploads must send the X-RGB-Token, Authorization, or X-Requested-With header. Nothing was changed."; return false;
  }
  if (!otaPasswordOk(req)) {
    if (!counted) { noteAuthFailure(req, FailKind::Ota); markUploadAuthCounted(req); }
    code = 403; msg = "Update password missing or wrong (X-OTA-Password header). Nothing was changed."; return false;
  }
  if (!counted) {
    if (headerTokenOk(req)) noteAuthSuccess(req, FailKind::Token);
    noteAuthSuccess(req, FailKind::Ota);
    markUploadAuthCounted(req);   // the update password was accepted
  }
  return true;
}

}  // namespace websec
