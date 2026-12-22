// Dates and time zones without the C library (no hardware here: tools/dash_test.py runs this on a PC).
// "Local" times are seconds since 1970 as if the wall clock were UTC.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace dash {

inline int64_t floorDiv(int64_t a, int64_t b) { return a / b - (a % b < 0); }

inline int64_t daysFromCivil(int y, int m, int d) {  // days since 1970-01-01
  y -= m <= 2;
  const int64_t era = floorDiv(y, 400);
  const int yoe = (int)(y - era * 400), doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
inline void civilFromDays(int64_t z, int& y, int& m, int& d) {
  z += 719468;
  const int64_t era = floorDiv(z, 146097);
  const int doe = (int)(z - era * 146097);
  const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = (int)(yoe + era * 400) + (m <= 2);
}
inline int dayOfWeek(int64_t days) { return (int)(((days + 4) % 7 + 7) % 7); }  // 0 = Sunday
inline int daysInMonth(int y, int m) {
  return (int)(daysFromCivil(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) - daysFromCivil(y, m, 1));
}

struct TzRule {  // "the <week>th <dow> of <month>, at <time> s local"; week 5 = last
  int8_t month = 0, week = 0, dow = 0;
  int32_t time = 7200;
  int64_t local(int year) const {
    const int64_t first = daysFromCivil(year, month, 1);
    int d = (dow - dayOfWeek(first) + 7) % 7 + (week - 1) * 7;
    if (d >= daysInMonth(year, month)) d -= 7;
    return (first + d) * 86400 + time;
  }
};

struct Tz {
  int32_t std = 0, dst = 0;  // seconds east of UTC
  bool hasDst = false;
  TzRule on, off;            // when daylight time starts (standard clock) and ends (daylight clock)

  int32_t offsetAt(int64_t utc) const {
    if (!hasDst) return std;
    int y, m, d;
    civilFromDays(floorDiv(utc + std, 86400), y, m, d);
    const int64_t a = on.local(y) - std, b = off.local(y) - dst;
    return (a < b ? utc >= a && utc < b : !(utc >= b && utc < a)) ? dst : std;
  }
  int64_t toLocal(int64_t utc) const { return utc + offsetAt(utc); }
  int64_t toUtc(int64_t local) const {
    // A time that happens twice means the first one; one that is skipped is read with the clock from before.
    if (hasDst && offsetAt(local - dst) == dst) return local - dst;
    return local - std;
  }
};

// POSIX: "<+08>-8", "CET-1CEST,M3.5.0,M10.5.0/3" (only M rules).
inline bool parsePosixTz(const char* s, Tz& out) {
  Tz t;
  auto name = [&]() -> bool {
    const char* b = s;
    if (*s == '<') {
      while (*s && *s != '>') ++s;
      if (*s != '>') return false;
      ++s;
    } else {
      while ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')) ++s;
    }
    return s - b >= 3;
  };
  auto hms = [&]() -> int32_t {
    int sign = 1;
    if (*s == '-' || *s == '+') sign = *s++ == '-' ? -1 : 1;
    int32_t v = 0;
    for (int unit = 3600; unit; unit /= 60) {
      v += (int32_t)strtol(s, (char**)&s, 10) * unit;
      if (*s != ':') break;
      ++s;
    }
    return sign * v;
  };
  auto rule = [&](TzRule& r) -> bool {
    if (s[0] != ',' || s[1] != 'M') return false;
    s += 2;
    r.month = (int8_t)strtol(s, (char**)&s, 10);
    if (*s++ != '.') return false;
    r.week = (int8_t)strtol(s, (char**)&s, 10);
    if (*s++ != '.') return false;
    r.dow = (int8_t)strtol(s, (char**)&s, 10);
    r.time = 7200;
    if (*s == '/') { ++s; r.time = hms(); }
    return r.month >= 1 && r.month <= 12 && r.week >= 1 && r.week <= 5 && r.dow >= 0 && r.dow <= 6;
  };
  if (!name() || !(*s == '-' || *s == '+' || (*s >= '0' && *s <= '9'))) return false;
  t.std = -hms();
  if (*s) {
    if (!name()) return false;
    t.dst = t.std + 3600;
    if (*s != ',') t.dst = -hms();
    if (!rule(t.on) || !rule(t.off) || *s) return false;
    t.hasDst = true;
  }
  if (abs(t.std) > 15 * 3600 || abs(t.dst) > 16 * 3600) return false;
  out = t;
  return true;
}

}  // namespace dash
