#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stddef.h>
#include <array>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>

namespace melk {

static constexpr uint8_t FRAME_START = 0x7E;
static constexpr uint8_t FRAME_END   = 0xEF;
static constexpr size_t  PACKET_LEN  = 9;

static constexpr uint8_t CMD_BRIGHTNESS = 0x01;
static constexpr uint8_t CMD_SPEED      = 0x02;
static constexpr uint8_t CMD_MODE       = 0x03;
static constexpr uint8_t CMD_POWER      = 0x04;
static constexpr uint8_t CMD_COLOR      = 0x05;
static constexpr uint8_t CMD_DIY_START  = 0x32;
static constexpr uint8_t CMD_DIY_COLOR  = 0x33;
static constexpr uint8_t CMD_DIY_END    = 0x34;
static constexpr uint8_t CMD_DIY_STRIP  = 0x37;

static constexpr int DEFAULT_TOTAL_PIXELS = 72;
static constexpr int DIY_MIN_COLORS       = 10;
static constexpr int DIY_MAX_COLORS       = 30;
static constexpr int DIY_MAX_SECTIONS     = 255;
static constexpr int MAX_TOTAL_PIXELS     = DIY_MAX_SECTIONS * DIY_MAX_COLORS; // 7650

struct RGB {
  uint8_t r = 0, g = 0, b = 0;
};

using Frame9 = std::array<uint8_t, PACKET_LEN>;

inline bool isE1Length(uint8_t b) {
  return b == 0x04 || b == 0x06 || b == 0x07;
}

inline bool isBlockedCommand(uint8_t b) {
  return b == 0x87 || b == 0x8C || b == 0x88 || b == 0x8F;
}

inline bool isAllowedCommand(uint8_t b) {
  switch (b) {
    case CMD_BRIGHTNESS:
    case CMD_SPEED:
    case CMD_MODE:
    case CMD_POWER:
    case CMD_COLOR:
    case CMD_DIY_START:
    case CMD_DIY_COLOR:
    case CMD_DIY_END:
    case CMD_DIY_STRIP:
      return true;
    default:
      return false;
  }
}

inline bool isValidDiyMode(int mode) {
  return (mode >= 0 && mode <= 8) || mode == 10;
}

inline bool isValidDiyGradient(int g) {
  return g >= 0 && g <= 2;
}

inline uint8_t commandByte(const uint8_t* pkt) {
  return isE1Length(pkt[1]) ? pkt[2] : pkt[1];
}

inline bool checkPacket(const uint8_t* pkt, size_t len, std::string* err = nullptr) {
  if (!pkt || len < 2) {
    if (err) *err = "packet too short";
    return false;
  }
  // Check blocklist first against every byte position that could be read as a command
  if (isBlockedCommand(pkt[1]) || (len > 2 && isE1Length(pkt[1]) && isBlockedCommand(pkt[2]))) {
    if (err) *err = "blocked command byte";
    return false;
  }
  if (len != PACKET_LEN) {
    if (err) *err = "packet must be 9 bytes";
    return false;
  }
  if (pkt[0] != FRAME_START) {
    if (err) *err = "packet must start with 7e";
    return false;
  }
  uint8_t cmd = commandByte(pkt);
  if (isBlockedCommand(cmd)) {
    if (err) *err = "blocked command byte";
    return false;
  }
  if (!isAllowedCommand(cmd)) {
    if (err) *err = "command is not enabled in this build";
    return false;
  }
  if (isE1Length(pkt[1]) && pkt[8] != FRAME_END) {
    if (err) *err = "E1 packet must end with ef";
    return false;
  }
  return true;
}

inline bool checkPacket(const Frame9& f, std::string* err = nullptr) {
  return checkPacket(f.data(), f.size(), err);
}

inline int diySections(int totalPixels, int nColors, bool* clamped = nullptr) {
  int want = (totalPixels + nColors - 1) / nColors;
  if (clamped) *clamped = (want > DIY_MAX_SECTIONS);
  return want > DIY_MAX_SECTIONS ? DIY_MAX_SECTIONS : want;
}

inline int minColorsFor(int totalPixels) {
  int need = (totalPixels + DIY_MAX_SECTIONS - 1) / DIY_MAX_SECTIONS;
  return need > DIY_MIN_COLORS ? need : DIY_MIN_COLORS;
}

inline Frame9 pktPower(bool on) {
  if (on) return {0x7E, 0x07, 0x04, 0xFF, 0x00, 0x01, 0x02, 0x01, 0xEF};
  return {0x7E, 0x07, 0x04, 0x00, 0x00, 0x00, 0x02, 0x01, 0xEF};
}

inline Frame9 pktColor(uint8_t r, uint8_t g, uint8_t b) {
  return {0x7E, 0x07, 0x05, 0x03, r, g, b, 0x10, 0xEF};
}

inline bool pktBrightness(int pct, Frame9& out, std::string* err = nullptr) {
  if (pct < 0 || pct > 100) {
    if (err) *err = "brightness must be 0-100";
    return false;
  }
  out = {0x7E, 0x04, 0x01, (uint8_t)pct, 0x01, 0xFF, 0x02, 0x01, 0xEF};
  return checkPacket(out, err);
}

inline bool pktSpeed(int pct, Frame9& out, std::string* err = nullptr) {
  if (pct < 0 || pct > 100) {
    if (err) *err = "speed must be 0-100";
    return false;
  }
  out = {0x7E, 0x07, 0x02, (uint8_t)pct, 0xFF, 0xFF, 0xFF, 0x00, 0xEF};
  return checkPacket(out, err);
}

inline bool pktEffect(int code, Frame9& out, std::string* err = nullptr) {
  if (code < 0 || code > 255) {
    if (err) *err = "effect code must be 0-255";
    return false;
  }
  out = {0x7E, 0x07, 0x03, (uint8_t)code, 0x06, 0xFF, 0xFF, 0x00, 0xEF};
  return checkPacket(out, err);
}

inline bool buildDiyFrames(int totalPixels, int mode, int gradient, int speedPct,
                           const std::vector<RGB>& colors, int sectionsLimit,
                           std::vector<Frame9>& out, std::string* err = nullptr) {
  int n = (int)colors.size();
  if (n < DIY_MIN_COLORS || n > DIY_MAX_COLORS) {
    if (err) *err = "pattern needs 10-30 colors";
    return false;
  }
  if (!isValidDiyMode(mode)) {
    if (err) *err = "invalid DIY mode";
    return false;
  }
  if (!isValidDiyGradient(gradient)) {
    if (err) *err = "invalid DIY gradient";
    return false;
  }
  if (speedPct < 0 || speedPct > 100) {
    if (err) *err = "speed must be 0-100";
    return false;
  }
  if (totalPixels < 1 || totalPixels > MAX_TOTAL_PIXELS) {
    if (err) *err = "total_pixels out of range";
    return false;
  }
  int sections = diySections(totalPixels, n, nullptr);
  if (sectionsLimit > 0) {
    if (sectionsLimit > DIY_MAX_SECTIONS) {
      if (err) *err = "sections_limit must be 1-255";
      return false;
    }
    if (sectionsLimit < sections) sections = sectionsLimit;
  }

  Frame9 hdr = {0x7E, 0x07, CMD_DIY_STRIP, (uint8_t)n, 0x00, (uint8_t)sections, 0x01, 0x00, 0xEF};
  uint16_t ln = (uint16_t)(n * 3);
  Frame9 start = {0x7E, CMD_DIY_START, (uint8_t)(ln & 0xFF), (uint8_t)((ln >> 8) & 0xFF), 0, 0, 0xFF, 0xFF, 0xEF};

  std::vector<Frame9> body;
  body.reserve((n + 1) / 2);
  for (int i = 0; i < n; i += 2) {
    RGB c1 = colors[i];
    RGB c2 = (i + 1 < n) ? colors[i + 1] : RGB{0xFF, 0xFF, 0xFF};
    body.push_back(Frame9{0x7E, CMD_DIY_COLOR, c1.r, c1.g, c1.b, c2.r, c2.g, c2.b, (uint8_t)(i / 2 + 1)});
  }
  Frame9 end = {0x7E, CMD_DIY_END, (uint8_t)mode, (uint8_t)gradient, (uint8_t)speedPct, 0xFF, 0xFF, 0xFF, 0xEF};

  uint32_t sum = 0;
  for (uint8_t b : start) sum += b;
  for (const auto& bf : body) for (uint8_t b : bf) sum += b;
  for (uint8_t b : end) sum += b;
  sum &= 0xFFFFu;
  start[4] = (uint8_t)(sum >> 8);
  start[5] = (uint8_t)(sum & 0xFF);

  out.clear();
  out.reserve(body.size() + 3);
  out.push_back(hdr);
  out.push_back(start);
  for (const auto& bf : body) out.push_back(bf);
  out.push_back(end);

  for (const auto& f : out) {
    if (!checkPacket(f, err)) {
      out.clear();
      return false;
    }
  }
  return true;
}

inline int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline bool normalizeHex(const std::string& in, std::string& out) {
  size_t s = 0, e = in.size();
  while (s < e && std::isspace((unsigned char)in[s])) s++;
  while (e > s && std::isspace((unsigned char)in[e - 1])) e--;
  if (s < e && in[s] == '#') s++;
  size_t len = e - s;
  if (len == 6) {
    out = "#";
    for (size_t i = 0; i < 6; i++) {
      if (hexVal(in[s + i]) < 0) return false;
      out.push_back((char)std::tolower((unsigned char)in[s + i]));
    }
    return true;
  }
  if (len == 3) {
    out = "#";
    for (size_t i = 0; i < 3; i++) {
      if (hexVal(in[s + i]) < 0) return false;
      char c = (char)std::tolower((unsigned char)in[s + i]);
      out.push_back(c);
      out.push_back(c);
    }
    return true;
  }
  return false;
}

inline bool parseHexColor(const std::string& in, RGB& out) {
  std::string norm;
  if (!normalizeHex(in, norm)) return false;
  out.r = (uint8_t)((hexVal(norm[1]) << 4) | hexVal(norm[2]));
  out.g = (uint8_t)((hexVal(norm[3]) << 4) | hexVal(norm[4]));
  out.b = (uint8_t)((hexVal(norm[5]) << 4) | hexVal(norm[6]));
  return true;
}

inline std::string rgbToHex(RGB c) {
  static const char* H = "0123456789abcdef";
  std::string s(7, '#');
  s[1] = H[c.r >> 4]; s[2] = H[c.r & 0xF];
  s[3] = H[c.g >> 4]; s[4] = H[c.g & 0xF];
  s[5] = H[c.b >> 4]; s[6] = H[c.b & 0xF];
  return s;
}

} // namespace melk
