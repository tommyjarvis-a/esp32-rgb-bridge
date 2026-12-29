#pragma once
// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
#include <cmath>
#include <ctime>

namespace suncalc {

// NOAA Solar Calculation: returns UTC epoch seconds for sunrise or sunset on local date (y, m, d).
// Returns false for polar day/night (no event).
inline bool calcSunUtc(int year, int month, int day, double latDeg, double lonDeg, bool isSunrise, time_t& outUtc) {
  // Day of year (1..366)
  int n1 = (int)std::floor(275.0 * month / 9.0);
  int n2 = (int)std::floor((month + 9.0) / 12.0);
  int n3 = 1 + (int)std::floor((year - 4.0 * std::floor(year / 4.0) + 2.0) / 3.0);
  int N = n1 - (n2 * n3) + day - 30;

  constexpr double D2R = 3.14159265358979323846 / 180.0;
  constexpr double R2D = 180.0 / 3.14159265358979323846;
  constexpr double ZENITH = 90.833333; // official sunrise/sunset

  double lngHour = lonDeg / 15.0;
  double t = N + ((isSunrise ? 6.0 : 18.0) - lngHour) / 24.0;
  double M = (0.9856 * t) - 3.289;
  double L = M + (1.916 * std::sin(M * D2R)) + (0.020 * std::sin(2.0 * M * D2R)) + 282.634;
  L = std::fmod(L, 360.0); if (L < 0) L += 360.0;

  double RA = R2D * std::atan(0.91764 * std::tan(L * D2R));
  RA = std::fmod(RA, 360.0); if (RA < 0) RA += 360.0;
  double Lquad = std::floor(L / 90.0) * 90.0;
  double RAquad = std::floor(RA / 90.0) * 90.0;
  RA = (RA + (Lquad - RAquad)) / 15.0;

  double sinDec = 0.39782 * std::sin(L * D2R);
  double cosDec = std::cos(std::asin(sinDec));
  double cosH = (std::cos(ZENITH * D2R) - (sinDec * std::sin(latDeg * D2R))) / (cosDec * std::cos(latDeg * D2R));
  if (cosH > 1.0 || cosH < -1.0) return false; // polar night or midnight sun

  double H = isSunrise ? (360.0 - R2D * std::acos(cosH)) : (R2D * std::acos(cosH));
  H /= 15.0;

  double T = H + RA - (0.06571 * t) - 6.622;
  double UT = T - lngHour;
  // Convert (year, month, day) 00:00:00 UTC to epoch using Howard Hinnant's civil->days algorithm
  int y = year - (month <= 2 ? 1 : 0);
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  int64_t daysSinceEpoch = (int64_t)era * 146097 + (int64_t)doe - 719468;

  // UT may be negative or >= 24 relative to the local date; keep the exact offset from UTC midnight of (y,m,d)
  // Note: NOAA T - lngHour is wrapped to [0,24) for the UTC date of the event, which for western longitudes
  // like America/New_York can place sunset on the next UTC day (e.g. 00:30 UTC).
  // Adjust day offset by comparing approximate local hour:
  while (UT < 0.0) UT += 24.0;
  while (UT >= 24.0) UT -= 24.0;
  double localHour = UT + lonDeg / 15.0;
  int dayShift = 0;
  if (localHour < 0.0) dayShift = 1;       // event happened after UTC midnight of next day
  else if (localHour >= 24.0) dayShift = -1;

  int64_t sec = (daysSinceEpoch + dayShift) * 86400LL + (int64_t)std::llround(UT * 3600.0);
  outUtc = (time_t)sec;
  return true;
}

} // namespace suncalc
