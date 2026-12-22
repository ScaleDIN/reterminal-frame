// Streaming iCalendar reader: feed it a calendar of any size, get the next events in local time.
// Handles folded lines, VTIMEZONE, all-day and multi-day events, RRULE (DAILY..YEARLY with INTERVAL, COUNT, UNTIL,
// BYDAY, BYMONTHDAY, BYMONTH, BYSETPOS, WKST), EXDATE, and moved or cancelled single occurrences.
// Not handled: RDATE, BYWEEKNO, BYYEARDAY and repeats within a day (only the first occurrence is shown).
// No hardware here: tools/dash_test.py runs it on a PC.
#pragma once
#include <algorithm>
#include <string>
#include <utility>
#include <vector>
#include "tz.h"

namespace dash {

struct Occurrence {
  int64_t start = 0, end = 0;  // local
  bool allDay = false;
  char title[64] = "";
  uint32_t uid = 0;
  int64_t key = 0;  // which occurrence of the series: UTC, or the local day when all-day
};

// Copies UTF-8 without cutting a character in half.
inline void copyUtf8(char* dst, size_t size, const char* src) {
  size_t n = strlen(src);
  if (n >= size) {
    n = size - 1;
    while (n && ((uint8_t)src[n] & 0xC0) == 0x80) --n;
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

class Ical {
 public:
  // Events that haven't ended at `nowUtc` and start within `days` days (today is day 1).
  Ical(const Tz& home, int64_t nowUtc, int days) : home_(home) {
    now_ = home.toLocal(nowUtc);
    today_ = floorDiv(now_, 86400);
    until_ = (today_ + days) * 86400;
  }

  void feed(const char* p, size_t n) {
    for (; n; --n, ++p) {
      if (*p == '\r') continue;
      if (lineStart_) {
        lineStart_ = false;
        if (*p == ' ' || *p == '\t') continue;  // a folded line goes on
        line();
      }
      if (*p == '\n') lineStart_ = true;
      else if (buf_.size() < 2000) buf_ += *p;
    }
  }
  // Ends one calendar (several can be fed one after another). False if it wasn't a complete calendar.
  bool endCalendar() {
    line();
    const bool ok = complete_;
    complete_ = lineStart_ = false;
    in_ = None;
    skip_ = 0;
    zones_.clear();
    ++salt_;
    return ok;
  }
  // The soonest `max` events, sorted.
  std::vector<Occurrence> finish(size_t max) {
    std::vector<Occurrence> out;
    for (const Occurrence& o : series_)
      if (std::find(replaced_.begin(), replaced_.end(), std::make_pair(o.uid, o.key)) == replaced_.end()) out.push_back(o);
    out.insert(out.end(), single_.begin(), single_.end());
    trim(out, max);
    return out;
  }

 private:
  enum Where { None, Zone, ZoneStd, ZoneDst, Event };
  struct When {
    int64_t local = 0;
    bool date = false, set = false;
    Tz tz;
    int64_t key() const { return date ? local : tz.toUtc(local); }
  };
  struct Ev {
    When start, end, recurrence;
    int64_t duration = -1;
    bool cancelled = false;
    std::string title, rule, uid;
    std::vector<int64_t> except;
  };
  struct Part {  // STANDARD or DAYLIGHT of a VTIMEZONE; the newest one counts
    int64_t since = INT64_MIN;
    int32_t offset = 0;
    bool repeats = false;
    TzRule rule;
  };
  struct Rule {
    char freq = 0;  // D W M Y
    int interval = 1, count = 0, wkst = 1;
    bool hasUntil = false, unsupported = false;
    When until;
    std::vector<std::pair<int, int>> days;  // ordinal (0 = every), day of week
    std::vector<int> monthDays, months, positions;
  };

  Tz home_;
  int64_t now_, today_, until_;
  std::string buf_, zoneId_;
  bool lineStart_ = false, complete_ = false;
  Where in_ = None;
  int skip_ = 0;  // inside a component that doesn't matter (VALARM, VTODO, ...)
  uint32_t salt_ = 1;
  std::vector<std::pair<std::string, Tz>> zones_;
  Part part_, std_, dst_;
  Ev ev_;
  std::vector<Occurrence> series_, single_;
  std::vector<std::pair<uint32_t, int64_t>> replaced_;

  static bool before(const Occurrence& a, const Occurrence& b) {
    if (a.start != b.start) return a.start < b.start;
    if (a.allDay != b.allDay) return a.allDay;
    return strcmp(a.title, b.title) < 0;
  }
  static void trim(std::vector<Occurrence>& v, size_t max) {
    std::sort(v.begin(), v.end(), before);
    if (v.size() > max) v.resize(max);
  }
  static int num(const char* s, int n) {
    int v = 0;
    for (; n && *s >= '0' && *s <= '9'; --n, ++s) v = v * 10 + *s - '0';
    return n ? -1 : v;
  }
  static int weekday(const char* s) {
    static const char* D[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    for (int i = 0; i < 7; ++i)
      if (!strncmp(s, D[i], 2)) return i;
    return -1;
  }
  template <class F>
  static void split(const std::string& s, char sep, F f) {
    for (size_t a = 0; a <= s.size();) {
      size_t b = s.find(sep, a);
      if (b == std::string::npos) b = s.size();
      if (b > a) f(s.substr(a, b - a));
      a = b + 1;
    }
  }

  When when(const std::string& params, const std::string& v) const {
    When w;
    const char* s = v.c_str();
    const int y = num(s, 4), m = num(s + (y < 0 ? 0 : 4), 2), d = y < 0 || m < 0 ? -1 : num(s + 6, 2);
    if (y < 0 || m < 1 || m > 12 || d < 1 || d > 31) return w;
    w.local = daysFromCivil(y, m, d) * 86400;
    w.set = true;
    w.tz = home_;
    if (v.size() < 15 || s[8] != 'T') {
      w.date = true;
      return w;
    }
    w.local += num(s + 9, 2) * 3600 + num(s + 11, 2) * 60 + num(s + 13, 2);
    if (v[v.size() - 1] == 'Z') {
      w.tz = Tz();
    } else {
      const size_t p = params.find("TZID=");
      if (p != std::string::npos) {
        std::string id = params.substr(p + 5, params.find(';', p) == std::string::npos ? std::string::npos : params.find(';', p) - p - 5);
        id.erase(std::remove(id.begin(), id.end(), '"'), id.end());
        for (const auto& z : zones_)
          if (z.first == id) w.tz = z.second;
      }
    }
    return w;
  }
  static int32_t offset(const std::string& v) {
    if (v.size() < 5) return 0;
    const int32_t t = num(v.c_str() + 1, 2) * 3600 + num(v.c_str() + 3, 2) * 60;
    return v[0] == '-' ? -t : t;
  }
  static int64_t duration(const std::string& v) {
    int64_t t = 0, n = 0;
    for (char c : v) {
      if (c >= '0' && c <= '9') { n = n * 10 + c - '0'; continue; }
      t += n * (c == 'W' ? 604800 : c == 'D' ? 86400 : c == 'H' ? 3600 : c == 'M' ? 60 : c == 'S' ? 1 : 0);
      n = 0;
    }
    return v[0] == '-' ? 0 : t;
  }
  static std::string text(const std::string& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) {
      char c = v[i];
      if (c == '\\' && i + 1 < v.size()) {
        c = v[++i];
        if (c == 'n' || c == 'N') c = ' ';
      }
      o += (uint8_t)c < 32 ? ' ' : c;
    }
    return o;
  }

  void line() {
    std::string l;
    l.swap(buf_);
    bool quoted = false;
    size_t colon = 0;
    while (colon < l.size() && (quoted || l[colon] != ':')) quoted ^= l[colon++] == '"';
    if (colon >= l.size()) return;
    const std::string v = l.substr(colon + 1), head = l.substr(0, colon);
    const size_t semi = head.find(';');
    std::string name = head.substr(0, semi);
    const std::string params = semi == std::string::npos ? "" : head.substr(semi + 1);
    for (char& c : name)
      if (c >= 'a' && c <= 'z') c -= 32;

    if (name == "BEGIN") {
      if (skip_ || in_ == Event) ++skip_;
      else if (v == "VTIMEZONE") { in_ = Zone; zoneId_.clear(); std_ = dst_ = Part(); }
      else if (in_ == Zone && (v == "STANDARD" || v == "DAYLIGHT")) { in_ = v == "STANDARD" ? ZoneStd : ZoneDst; part_ = Part(); }
      else if (v == "VEVENT") { in_ = Event; ev_ = Ev(); }
      else if (v != "VCALENDAR") ++skip_;
      return;
    }
    if (name == "END") {
      if (skip_) --skip_;
      else if (in_ == ZoneStd || in_ == ZoneDst) {
        Part& best = in_ == ZoneStd ? std_ : dst_;
        if (part_.since >= best.since) best = part_;
        in_ = Zone;
      } else if (in_ == Zone) { endZone(); in_ = None; }
      else if (in_ == Event) { endEvent(); in_ = None; }
      else if (v == "VCALENDAR") complete_ = true;
      return;
    }
    if (skip_) return;
    if (in_ == Zone) {
      if (name == "TZID") zoneId_ = v;
    } else if (in_ == ZoneStd || in_ == ZoneDst) {
      if (name == "TZOFFSETTO") part_.offset = offset(v);
      else if (name == "DTSTART") {
        part_.since = when("", v).local;
        part_.rule.time = (int32_t)(part_.since - floorDiv(part_.since, 86400) * 86400);
      } else if (name == "RRULE") {
        const Rule r = parseRule(v);
        const bool ended = r.hasUntil && r.until.local < now_;
        if (r.months.size() == 1 && r.days.size() == 1 && !ended) {
          int w = r.days[0].first;
          if (w == 0 && !r.monthDays.empty()) w = (*std::min_element(r.monthDays.begin(), r.monthDays.end()) - 1) / 7 + 1;
          part_.repeats = w != 0;
          part_.rule.month = (int8_t)r.months[0];
          part_.rule.week = (int8_t)(w < 0 ? 5 : w);
          part_.rule.dow = (int8_t)r.days[0].second;
        }
      }
    } else if (in_ == Event) {
      if (name == "DTSTART") ev_.start = when(params, v);
      else if (name == "DTEND") ev_.end = when(params, v);
      else if (name == "DURATION") ev_.duration = duration(v);
      else if (name == "SUMMARY") ev_.title = text(v);
      else if (name == "UID") ev_.uid = v;
      else if (name == "RRULE") ev_.rule = v;
      else if (name == "RECURRENCE-ID") ev_.recurrence = when(params, v);
      else if (name == "STATUS") ev_.cancelled = v == "CANCELLED";
      else if (name == "EXDATE") split(v, ',', [&](const std::string& x) { ev_.except.push_back(when(params, x).key()); });
    }
  }

  void endZone() {
    Tz t;
    const bool onlyDst = std_.since == INT64_MIN;
    t.std = t.dst = onlyDst ? dst_.offset : std_.offset;
    if (!onlyDst && std_.repeats && dst_.repeats) {
      t.hasDst = true;
      t.dst = dst_.offset;
      t.on = dst_.rule;
      t.off = std_.rule;
    } else if (!onlyDst && dst_.since > std_.since) {
      t.std = t.dst = dst_.offset;
    }
    zones_.push_back(std::make_pair(zoneId_, t));
  }

  Rule parseRule(const std::string& s) const {
    Rule r;
    split(s, ';', [&](const std::string& kv) {
      const size_t e = kv.find('=');
      if (e == std::string::npos) return;
      const std::string k = kv.substr(0, e), v = kv.substr(e + 1);
      auto ints = [&](std::vector<int>& out) { split(v, ',', [&](const std::string& x) { out.push_back(atoi(x.c_str())); }); };
      if (k == "FREQ") r.freq = v == "DAILY" || v == "WEEKLY" || v == "MONTHLY" || v == "YEARLY" ? v[0] : 0;
      else if (k == "INTERVAL") r.interval = std::max(1, atoi(v.c_str()));
      else if (k == "COUNT") r.count = atoi(v.c_str());
      else if (k == "UNTIL") { r.until = when("", v); r.hasUntil = r.until.set; }
      else if (k == "WKST") r.wkst = std::max(0, weekday(v.c_str()));
      else if (k == "BYMONTHDAY") ints(r.monthDays);
      else if (k == "BYMONTH") ints(r.months);
      else if (k == "BYSETPOS") ints(r.positions);
      else if (k == "BYDAY") split(v, ',', [&](const std::string& x) {
        const int d = x.size() < 2 ? -1 : weekday(x.c_str() + x.size() - 2);
        if (d >= 0) r.days.push_back(std::make_pair(atoi(x.c_str()), d));
      });
      else if (k == "BYWEEKNO" || k == "BYYEARDAY" || k == "BYHOUR" || k == "BYMINUTE") r.unsupported = true;
    });
    return r;
  }

  static bool has(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }
  // Does day d fit BYDAY / BYMONTHDAY within the period first..last (a month or a year)?
  static bool fits(const Rule& r, int64_t d, int64_t first, int64_t last, int defaultDay) {
    int y, m, dd;
    civilFromDays(d, y, m, dd);
    if (r.days.empty() && r.monthDays.empty()) return dd == defaultDay;
    if (!r.monthDays.empty() && !has(r.monthDays, dd) && !has(r.monthDays, dd - daysInMonth(y, m) - 1)) return false;
    if (r.days.empty()) return true;
    const int w = dayOfWeek(d);
    for (const auto& x : r.days)
      if (x.second == w && (x.first == 0 || x.first == (d - first) / 7 + 1 || -x.first == (last - d) / 7 + 1)) return true;
    return false;
  }
  static bool matches(const Rule& r, int64_t d, int64_t d0) {
    int y, m, dd, y0, m0, dd0;
    civilFromDays(d, y, m, dd);
    civilFromDays(d0, y0, m0, dd0);
    if (!r.months.empty() && !has(r.months, m)) return false;
    if (r.freq == 'D' || r.freq == 'W') {
      if (r.freq == 'D') {
        if ((d - d0) % r.interval) return false;
      } else {
        const int64_t a = d - (dayOfWeek(d) - r.wkst + 7) % 7, b = d0 - (dayOfWeek(d0) - r.wkst + 7) % 7;
        if ((a - b) / 7 % r.interval) return false;
        if (r.days.empty() && dayOfWeek(d) != dayOfWeek(d0)) return false;
      }
      if (!r.monthDays.empty() && !has(r.monthDays, dd) && !has(r.monthDays, dd - daysInMonth(y, m) - 1)) return false;
      if (r.days.empty()) return true;
      for (const auto& x : r.days)
        if (x.second == dayOfWeek(d)) return true;
      return false;
    }
    const bool yearly = r.freq == 'Y';
    if (yearly ? (y - y0) % r.interval : (y * 12 + m - y0 * 12 - m0) % r.interval) return false;
    const bool wholeYear = yearly && r.months.empty() && (!r.days.empty() || !r.monthDays.empty());
    if (yearly && r.months.empty() && !wholeYear && m != m0) return false;
    const int64_t first = daysFromCivil(y, wholeYear ? 1 : m, 1);
    const int64_t last = wholeYear ? daysFromCivil(y, 12, 31) : first + daysInMonth(y, m) - 1;
    if (!fits(r, d, first, last, dd0)) return false;
    if (r.positions.empty()) return true;
    const int64_t from = yearly ? daysFromCivil(y, 1, 1) : first, to = yearly ? daysFromCivil(y, 12, 31) : last;
    int pos = 0, total = 0;
    for (int64_t x = from; x <= to; ++x) {
      int yy, mm, ddd;
      civilFromDays(x, yy, mm, ddd);
      if (yearly && !wholeYear && !(r.months.empty() ? mm == m0 : has(r.months, mm))) continue;
      const int64_t f = wholeYear ? from : daysFromCivil(yy, mm, 1), l = wholeYear ? to : f + daysInMonth(yy, mm) - 1;
      if (!fits(r, x, f, l, dd0)) continue;
      ++total;
      if (x == d) pos = total;
    }
    return has(r.positions, pos) || has(r.positions, pos - total - 1);
  }

  void add(int64_t local, int64_t length, bool series) {
    Occurrence o;
    const When& s = ev_.start;
    When w = s;
    w.local = local;
    o.key = w.key();
    o.allDay = s.date;
    o.start = s.date ? local : home_.toLocal(o.key);
    o.end = s.date ? local + length : home_.toLocal(o.key + length);
    if (o.start >= until_ || (o.end <= now_ && !(o.end == o.start && o.start == now_))) return;
    if (series && std::find(ev_.except.begin(), ev_.except.end(), o.key) != ev_.except.end()) return;
    uint32_t h = 2166136261u ^ salt_;
    for (char c : ev_.uid) h = (h ^ (uint8_t)c) * 16777619u;
    o.uid = h;
    copyUtf8(o.title, sizeof o.title, ev_.title.empty() ? "Busy" : ev_.title.c_str());
    std::vector<Occurrence>& v = series ? series_ : single_;
    v.push_back(o);
    if (v.size() >= 200) trim(v, 100);  // keeps memory bounded: only the soonest few are shown
  }

  void endEvent() {
    if (!ev_.start.set) return;
    const When& s = ev_.start;
    int64_t length = ev_.duration >= 0 ? ev_.duration : s.date ? 86400 : 0;
    if (ev_.end.set) length = std::max<int64_t>(0, s.date ? ev_.end.local - s.local : ev_.end.key() - s.key());
    if (s.date && length < 86400) length = 86400;

    if (ev_.recurrence.set) {  // replaces one occurrence of the series
      uint32_t h = 2166136261u ^ salt_;
      for (char c : ev_.uid) h = (h ^ (uint8_t)c) * 16777619u;
      const int64_t k = ev_.recurrence.key();
      if (k + 366 * 86400LL > now_ && k < until_ + 86400) replaced_.push_back(std::make_pair(h, k));
      if (!ev_.cancelled) add(s.local, length, false);
      return;
    }
    if (ev_.cancelled) return;
    const Rule r = ev_.rule.empty() ? Rule() : parseRule(ev_.rule);
    if (!r.freq || r.unsupported) return add(s.local, length, !ev_.rule.empty());

    const int64_t d0 = floorDiv(s.local, 86400), time = s.local - d0 * 86400, last = floorDiv(until_, 86400) + 1;
    int64_t d = d0;
    if (!r.count) d = std::max(d0, today_ - length / 86400 - 2);
    for (int n = 0; d <= last; ++d) {
      if (d != d0 && !matches(r, d, d0)) continue;
      const int64_t local = d * 86400 + time;
      if (r.hasUntil && (r.until.date || s.date ? d > floorDiv(r.until.local, 86400) : s.tz.toUtc(local) > r.until.key())) break;
      if (d >= today_ - length / 86400 - 2) add(local, length, true);
      if (r.count && ++n >= r.count) break;
    }
  }
};

}  // namespace dash
