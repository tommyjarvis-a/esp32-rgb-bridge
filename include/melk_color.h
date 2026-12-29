#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include "melk_packets.h"
#include <cmath>

namespace melk {

struct Swatch {
  const char* name;
  const char* hex;
};

static constexpr Swatch SWATCHES[12] = {
  {"Red", "#ff0000"}, {"Orange", "#ff4000"}, {"Amber", "#ff8000"}, {"Yellow", "#ffc000"},
  {"Green", "#00ff00"}, {"Cyan", "#00ffff"}, {"Blue", "#0000ff"}, {"Purple", "#8000ff"},
  {"Magenta", "#ff00ff"}, {"Pink", "#ff0060"}, {"Warm white", "#ffb46b"}, {"White", "#ffffff"},
};

inline RGB vividRgb(uint8_t r, uint8_t g, uint8_t b) {
  int ch[3] = {r, g, b};
  int mx = std::max({ch[0], ch[1], ch[2]});
  if (mx == 0) return {0, 0, 0};
  int sorted[3] = {ch[0], ch[1], ch[2]};
  std::sort(sorted, sorted + 3);
  int lo = sorted[0], mid = sorted[1];
  if (4 * lo < mx) {
    return {
      (uint8_t)(4 * ch[0] < mx ? 0 : ch[0]),
      (uint8_t)(4 * ch[1] < mx ? 0 : ch[1]),
      (uint8_t)(4 * ch[2] < mx ? 0 : ch[2]),
    };
  }
  if (2 * lo < mx && 2 * mid < mx) {
    double w = (double)lo / (double)mx;
    double w2 = 2.0 * w - 0.5;
    double k = (1.0 - w2) / (1.0 - w);
    int out[3];
    for (int i = 0; i < 3; i++) {
      // Exact algebraic form for lo (2*lo - mx/2) avoids FMA rounding drift on exact .5 ties
      double raw = (ch[i] == lo) ? (2.0 * (double)lo - 0.5 * (double)mx)
                                 : ((double)mx - ((double)(mx - ch[i]) * k));
      int v = (int)std::nearbyint(raw);
      if (v < 0) v = 0;
      if (v > mx) v = mx;
      out[i] = v;
    }
    return {(uint8_t)out[0], (uint8_t)out[1], (uint8_t)out[2]};
  }
  return {r, g, b};
}

inline std::string vividHex(const std::string& hex) {
  RGB c;
  if (!parseHexColor(hex, c)) return hex;
  return rgbToHex(vividRgb(c.r, c.g, c.b));
}

inline void vividFrames(std::vector<Frame9>& frames) {
  bool changedDiy = false;
  for (auto& f : frames) {
    if (f[0] == FRAME_START && f[1] == 0x07 && f[2] == CMD_COLOR) {
      RGB v = vividRgb(f[4], f[5], f[6]);
      f[4] = v.r; f[5] = v.g; f[6] = v.b;
    } else if (f[0] == FRAME_START && f[1] == CMD_DIY_COLOR) {
      RGB v1 = vividRgb(f[2], f[3], f[4]);
      RGB v2 = vividRgb(f[5], f[6], f[7]);
      if (v1.r != f[2] || v1.g != f[3] || v1.b != f[4] ||
          v2.r != f[5] || v2.g != f[6] || v2.b != f[7]) {
        f[2] = v1.r; f[3] = v1.g; f[4] = v1.b;
        f[5] = v2.r; f[6] = v2.g; f[7] = v2.b;
        changedDiy = true;
      }
    }
  }
  if (changedDiy) {
    for (size_t i = 0; i < frames.size(); i++) {
      auto& f = frames[i];
      if (f[0] == FRAME_START && f[1] == CMD_DIY_START) {
        uint32_t total = (uint32_t)f[0] + f[1] + f[2] + f[3] + f[6] + f[7] + f[8];
        for (size_t j = i + 1; j < frames.size(); j++) {
          for (uint8_t b : frames[j]) total += b;
          if (frames[j][1] == CMD_DIY_END) break;
        }
        total &= 0xFFFFu;
        f[4] = (uint8_t)(total >> 8);
        f[5] = (uint8_t)(total & 0xFF);
      }
    }
  }
}

} // namespace melk
