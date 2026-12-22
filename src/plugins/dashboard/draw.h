// The dashboard's layout, drawn with filled rectangles only. No hardware here: the firmware passes a Canvas that
// writes to the panel, tools/dash_test.py one that writes a picture.
#pragma once
#include <stdio.h>
#include <algorithm>
#include <functional>
#include <string>
#include "data.h"
#include "fonts.h"
#include "tz.h"

namespace dash {

enum Ink : uint8_t { BLACK_INK, WHITE_INK, YELLOW_INK, RED_INK, BLUE_INK, GREEN_INK };

struct Canvas {
  int w, h;  // as the viewer sees it
  std::function<void(int x, int y, int w, int h, Ink ink)> rect;  // may be partly outside
};
struct Box { int x, y, w, h; };

class Painter {
 public:
  Painter(Canvas& c, const Data& d, const View& v) : c_(c), d_(d), v_(v) {}

  void draw() {
    c_.rect(0, 0, c_.w, c_.h, WHITE_INK);
    const int M = 60, G = 40, foot = v_.status || *v_.problem ? 60 : 0;
    const bool wx = v_.weather, cal = v_.calendar, home = v_.home && d_.home.count;
    const bool side = c_.w > c_.h && wx && cal;  // landscape with both: two columns, readings under the calendar
    const int per = side ? 3 : 4;
    const int tiles = home ? 125 * ((d_.home.count + per - 1) / per) : 0;
    const int bottom = c_.h - 50 - foot, mid = bottom - (tiles ? tiles + G : 0);  // mid = end of the main part
    if (c_.w < c_.h) {
      header({M, 60, c_.w - 2 * M, 190});
      int y = 290;
      if (wx) {
        now({M, y, c_.w - 2 * M, 220});
        hours({M, y + 260, c_.w - 2 * M, 200});
        y += 500;
      }
      if (wx && cal) {
        days({M, y, 400, mid - y});
        agenda({M + 450, y, c_.w - 2 * M - 450, mid - y});
      } else if (wx) {
        days({M, y, c_.w - 2 * M, mid - y});
      } else if (cal) {
        agenda({M, y, c_.w - 2 * M, mid - y});
      }
    } else {
      const int col = side ? (c_.w - 2 * M - 60) / 2 : c_.w - 2 * M, low = side ? bottom : mid;
      header({M, 50, col, 190});
      if (wx) {
        now({M, 265, col, 220});
        hours({M, 520, col, 200});
        days({M, 770, col, low - 770});
      }
      if (cal) agenda({side ? M + col + 60 : M, side ? 44 : 290, col, mid - (side ? 44 : 290)}, !side);
      if (home && side) readings({M + col + 60, bottom - tiles, col, tiles}, per);
    }
    if (home && !side) readings({M, bottom - tiles, c_.w - 2 * M, tiles}, per);
    if (foot) footer({M, c_.h - 75, c_.w - 2 * M, 40});
  }

  // ---------------------------------------------------------------- text
  static uint32_t next(const char*& s) {  // one UTF-8 character
    const uint8_t a = (uint8_t)*s++;
    const int more = a >= 0xF0 ? 3 : a >= 0xE0 ? 2 : a >= 0xC0 ? 1 : 0;
    uint32_t c = more == 3 ? a & 7 : more == 2 ? a & 15 : more ? a & 31 : a;
    for (int i = 0; i < more && ((uint8_t)*s & 0xC0) == 0x80; ++i) c = c << 6 | ((uint8_t)*s++ & 63);
    return c;
  }
  static const Glyph* find(const Font& f, uint32_t code) {
    const Glyph* e = f.glyph + f.count;
    const Glyph* g = std::lower_bound(f.glyph, e, code, [](const Glyph& a, uint32_t b) { return a.code < b; });
    return g != e && g->code == code ? g : nullptr;
  }
  static bool invisible(uint32_t c) { return c < 32 || (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F); }
  static int width(const Font& f, const char* s) {
    int w = 0;
    while (*s) {
      const uint32_t c = next(s);
      if (invisible(c)) continue;
      const Glyph* g = find(f, c);
      w += g ? g->advance : f.size * 3 / 4;
    }
    return w;
  }
  // y = baseline. Characters the fonts don't have (Chinese, emoji, ...) become a small box. Returns the end x.
  int text(const Font& f, int x, int y, const char* s, Ink ink = BLACK_INK) {
    while (*s) {
      const uint32_t c = next(s);
      if (invisible(c)) continue;
      const Glyph* g = find(f, c);
      if (!g) {
        const int b = f.size / 2;
        frame({x + 2, y - f.cap, b, f.cap}, 2, ink);
        x += f.size * 3 / 4;
        continue;
      }
      uint32_t bit = g->bits;
      for (int r = 0; r < g->h; ++r)
        for (int i = 0; i < g->w;) {  // runs of set pixels
          int n = 0;
          while (i + n < g->w && (f.data[(bit + n) >> 3] >> (7 - ((bit + n) & 7)) & 1)) ++n;
          if (n) c_.rect(x + g->x + i, y + g->y + r, n, 1, ink);
          i += n ? n : 1;
          bit += n ? n : 1;
        }
      x += g->advance;
    }
    return x;
  }
  void right(const Font& f, int x, int y, const char* s, Ink ink = BLACK_INK) { text(f, x - width(f, s), y, s, ink); }
  void centre(const Font& f, int x, int y, const char* s, Ink ink = BLACK_INK) { text(f, x - width(f, s) / 2, y, s, ink); }
  static std::string fit(const Font& f, const char* s, int w) {  // cut with "…" when too long
    if (width(f, s) <= w) return s;
    std::string o;
    const int dots = width(f, "…");
    for (const char* p = s; *p;) {
      const char* q = p;
      next(q);
      if (width(f, (o + std::string(p, q)).c_str()) + dots > w) break;
      o.append(p, q);
      p = q;
    }
    while (!o.empty() && o[o.size() - 1] == ' ') o.erase(o.size() - 1);
    return o + "…";
  }

  // ---------------------------------------------------------------- shapes
  void frame(Box b, int t, Ink ink) {
    c_.rect(b.x, b.y, b.w, t, ink);
    c_.rect(b.x, b.y + b.h - t, b.w, t, ink);
    c_.rect(b.x, b.y, t, b.h, ink);
    c_.rect(b.x + b.w - t, b.y, t, b.h, ink);
  }
  void disc(float cx, float cy, float r, Ink ink) {
    for (int y = (int)floorf(cy - r); y <= (int)ceilf(cy + r); ++y) {
      const float dy = y + .5f - cy, d = r * r - dy * dy;
      if (d <= 0) continue;
      const float e = sqrtf(d);
      const int x0 = (int)lroundf(cx - e), x1 = (int)lroundf(cx + e);
      if (x1 > x0) c_.rect(x0, y, x1 - x0, 1, ink);
    }
  }
  void line(float x0, float y0, float x1, float y1, float t, Ink ink) {
    const float len = hypotf(x1 - x0, y1 - y0);
    const int n = std::max(1, (int)(len / std::max(1.f, t / 4)));
    for (int i = 0; i <= n; ++i) disc(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, t / 2, ink);
  }

  void sun(float cx, float cy, float r, float t) {
    for (int i = 0; i < 8; ++i) {
      const float a = i * (float)M_PI / 4, c = cosf(a), s = sinf(a);
      line(cx + c * r * 1.4f, cy + s * r * 1.4f, cx + c * r * 1.8f, cy + s * r * 1.8f, t * 1.2f, BLACK_INK);
    }
    disc(cx, cy, r, BLACK_INK);
    disc(cx, cy, r - t, YELLOW_INK);
  }
  void moon(float cx, float cy, float r, float t) {
    disc(cx, cy, r, BLACK_INK);
    disc(cx, cy, r - t, YELLOW_INK);
    disc(cx + r * .5f, cy - r * .3f, r * .85f, BLACK_INK);
    disc(cx + r * .5f + t * .7f, cy - r * .3f - t * .5f, r * .85f, WHITE_INK);
  }
  void cloud(float x, float y, float w, float t, Ink fill) {  // x, y = top left; about 0.62 w high
    const float C[3][3] = {{.24f, .41f, .2f}, {.5f, .27f, .27f}, {.78f, .4f, .21f}};
    for (int pass = 0; pass < 2; ++pass) {
      const float in = pass ? t : 0;
      const Ink ink = pass ? fill : BLACK_INK;
      for (const auto& c : C) disc(x + c[0] * w, y + c[1] * w, c[2] * w - in, ink);
      c_.rect((int)lroundf(x + .24f * w), (int)lroundf(y + .4f * w), (int)lroundf(.54f * w),
              (int)lroundf(.21f * w - in), ink);
    }
  }
  // Weather symbol for a WMO code, s x s.
  void icon(float x, float y, float s, int code, bool day) {
    const float t = std::max(2.f, s * .035f);
    const bool snow = (code >= 71 && code <= 77) || code == 85 || code == 86, storm = code >= 95;
    const bool fog = code == 45 || code == 48, wet = code >= 51 && !snow;
    if (code <= 1) {
      if (day) sun(x + s / 2, y + s / 2, s * .25f, t);
      else moon(x + s / 2, y + s / 2, s * .34f, t);
      return;
    }
    if (code == 2) {
      if (day) sun(x + s * .64f, y + s * .34f, s * .17f, t);
      else moon(x + s * .66f, y + s * .3f, s * .22f, t);
      cloud(x + s * .04f, y + s * .32f, s * .8f, t, WHITE_INK);
      return;
    }
    const bool low = !wet && !snow && !fog;
    cloud(x + s * .06f, y + s * (low ? .2f : .06f), s * .88f, t, WHITE_INK);
    const float top = y + s * .7f;
    if (fog) {
      for (int i = 0; i < 3; ++i) line(x + s * (.16f + .06f * (i & 1)), top + i * s * .11f, x + s * (.78f + .06f * (i & 1)), top + i * s * .11f, t * 1.3f, BLACK_INK);
    } else if (snow) {
      for (int i = 0; i < 3; ++i) {
        const float cx = x + s * (.27f + .23f * i), cy = top + s * (i == 1 ? .17f : .07f), r = s * .07f;
        for (int k = 0; k < 3; ++k) {
          const float a = k * (float)M_PI / 3;
          line(cx - cosf(a) * r, cy - sinf(a) * r, cx + cosf(a) * r, cy + sinf(a) * r, t * .8f, BLUE_INK);
        }
      }
    } else if (wet) {
      const int n = code <= 55 || code == 80 ? 2 : 3;
      for (int i = 0; i < n; ++i) {
        const float cx = x + s * (n == 2 ? .4f + .24f * i : .3f + .22f * i);
        if (storm && i == 1) continue;
        line(cx + s * .035f, top, cx - s * .045f, top + s * .2f, t * 1.7f, BLUE_INK);
      }
      if (storm) {
        const float cx = x + s * .52f;
        for (int pass = 0; pass < 2; ++pass) {
          const float w = pass ? t * 1.3f : t * 3.2f;
          const Ink ink = pass ? YELLOW_INK : BLACK_INK;
          line(cx + s * .05f, top - s * .06f, cx - s * .05f, top + s * .1f, w, ink);
          line(cx - s * .05f, top + s * .1f, cx + s * .06f, top + s * .1f, w, ink);
          line(cx + s * .06f, top + s * .1f, cx - s * .03f, top + s * .25f, w, ink);
        }
      }
    }
  }
  static const char* describe(int code, bool day) {
    switch (code) {
      case 0: return day ? "Sunny" : "Clear";
      case 1: return day ? "Mostly sunny" : "Mostly clear";
      case 2: return "Partly cloudy";
      case 45: case 48: return "Fog";
      case 51: case 53: case 55: return "Drizzle";
      case 56: case 57: case 66: case 67: return "Freezing rain";
      case 61: return "Light rain";
      case 63: return "Rain";
      case 65: return "Heavy rain";
      case 71: return "Light snow";
      case 73: case 77: return "Snow";
      case 75: return "Heavy snow";
      case 80: case 81: return "Showers";
      case 82: return "Heavy showers";
      case 85: case 86: return "Snow showers";
      case 95: return "Thunderstorm";
      case 96: case 99: return "Storm with hail";
      default: return "Cloudy";
    }
  }

  // ---------------------------------------------------------------- sections
  static const char* weekday(int64_t days) {
    static const char* N[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    return N[dayOfWeek(days)];
  }
  static const char* month(int m) {
    static const char* N[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September",
                              "October", "November", "December"};
    return N[m - 1];
  }
  static std::string temp(int16_t t) {
    char b[12];
    snprintf(b, sizeof b, "%d°", t);
    return t == INT16_MIN ? "–" : b;
  }
  static std::string clock(int64_t local) {
    const int s = (int)(local - floorDiv(local, 86400) * 86400);
    char b[8];
    snprintf(b, sizeof b, "%02d:%02d", s / 3600, s / 60 % 60);
    return b;
  }
  static std::string date(int64_t day, bool year, bool brief = false) {
    int y, m, d;
    civilFromDays(day, y, m, d);
    char b[32];
    if (year) snprintf(b, sizeof b, "%d %s %d", d, month(m), y);
    else snprintf(b, sizeof b, "%d %.*s", d, brief ? 3 : 9, month(m));
    return b;
  }

  void header(Box b) {
    if (!v_.now) {
      text(F_BIG, b.x, b.y + F_BIG.cap, "Hello");
      text(F_HEAD, b.x, b.y + 170, "The clock isn't set yet");
      return;
    }
    const int64_t day = floorDiv(v_.now, 86400);
    text(F_BIG, b.x - 6, b.y + F_BIG.cap, weekday(day), dayOfWeek(day) == 0 ? RED_INK : BLACK_INK);
    text(F_HEAD, b.x, b.y + 170, date(day, true).c_str());
  }

  void none(Box b, const char* what) { text(F_BODY, b.x, b.y + 60, what); }

  void now(Box b) {
    const Weather& w = d_.weather;
    if (!w.at) return none(b, "No weather yet");
    const char* sky = describe(w.code, w.day);
    char s[40];
    snprintf(s, sizeof s, "Feels like %s", temp(w.feels).c_str());
    if (b.x + b.w - (b.x + b.h + 50 + width(F_HUGE, temp(w.temp).c_str())) < 330) {  // no room beside it: below
      icon(b.x - 6, b.y - 14, 180, w.code, w.day);
      text(F_HUGE, b.x + 200, b.y + F_HUGE.cap, temp(w.temp).c_str());
      const int e = text(F_BOLD, b.x, b.y + 214, sky);
      text(F_BODY, e + 24, b.y + 214, fit(F_BODY, s, b.x + b.w - e - 24).c_str());
      return;
    }
    icon(b.x - 10, b.y, b.h, w.code, w.day);
    int x = text(F_HUGE, b.x + b.h + 20, b.y + (b.h + F_HUGE.cap) / 2, temp(w.temp).c_str()) + 30;
    const int room = b.x + b.w - x;
    text(width(F_HEAD, sky) <= room ? F_HEAD : F_BOLD, x, b.y + 75, fit(F_BOLD, sky, room * (width(F_HEAD, sky) <= room ? 2 : 1)).c_str());
    text(F_BODY, x, b.y + 130, fit(F_BODY, s, room).c_str());
    text(F_SMALL, x, b.y + 178, fit(F_SMALL, v_.place, room).c_str());
  }

  void hours(Box b) {
    const Weather& w = d_.weather;
    int n = 0, first = 0;
    while (first < w.hours && v_.now && w.hour[first].local < v_.now) ++first;  // old forecast: skip what has passed
    n = w.hours - first;
    if (!w.at || n <= 0) return;
    c_.rect(b.x, b.y - 22, b.w, 3, BLACK_INK);
    const int cw = b.w / HOURS;
    for (int i = 0; i < n; ++i) {
      const Hour& h = w.hour[first + i];
      const int cx = b.x + cw * i + cw / 2;
      centre(F_SMALL, cx, b.y + 28, clock(h.local).c_str());
      icon(cx - 38.f, b.y + 40.f, 76, h.code, h.day);
      const std::string t = temp(h.temp);
      centre(width(F_BOLD, t.c_str()) + 14 <= b.w / n ? F_BOLD : F_SMALL, cx, b.y + 156, t.c_str());
      if (h.rain >= 20) centre(F_SMALL, cx, b.y + 192, percent(h.rain).c_str(), BLUE_INK);
    }
  }
  static std::string percent(int v) {
    char b[8];
    snprintf(b, sizeof b, "%d%%", v);
    return b;
  }

  void days(Box b) {
    const Weather& w = d_.weather;
    int first = 0;
    const int64_t today = floorDiv(v_.now, 86400);
    while (first < w.days && v_.now && floorDiv(w.daily[first].local, 86400) < today) ++first;
    const int n = w.days - first;
    if (!w.at || n <= 0 || b.h < 100) return;
    c_.rect(b.x, b.y - 22, b.w, 3, BLACK_INK);
    const bool columns = b.w * 10 > b.h * 13;
    const int step = columns ? b.w / DAYS : std::min(b.h / DAYS, 110);
    for (int i = 0; i < n; ++i) {
      const Day& d = w.daily[first + i];
      const int64_t day = floorDiv(d.local, 86400);
      const std::string name = std::string(weekday(day)).substr(0, 3);
      const Ink ink = dayOfWeek(day) == 0 ? RED_INK : BLACK_INK;
      if (columns) {
        const int cx = b.x + step * i + step / 2;
        centre(F_BOLD, cx, b.y + 34, name.c_str(), ink);
        icon(cx - 42.f, b.y + 46.f, 84, d.code, true);
        centre(F_BOLD, cx, b.y + 170, temp(d.hi).c_str());
        centre(F_SMALL, cx, b.y + 204, temp(d.lo).c_str());
        if (d.rain >= 20 && b.h >= 230) centre(F_SMALL, cx, b.y + 238, percent(d.rain).c_str(), BLUE_INK);
      } else {
        const int y = b.y + step * i, base = y + (step + F_BOLD.cap) / 2;
        const float s = std::min(step * .9f, 80.f);
        text(F_BOLD, b.x, base, name.c_str(), ink);
        icon(b.x + 98.f, y + (step - s) / 2, s, d.code, true);
        if (d.rain >= 20) right(F_SMALL, b.x + 236, base, percent(d.rain).c_str(), BLUE_INK);
        right(F_BOLD, b.x + 330, base, temp(d.hi).c_str());
        right(F_SMALL, b.x + std::min(b.w, 400), base, temp(d.lo).c_str());
      }
    }
  }

  void agenda(Box b, bool rule = true) {
    const Calendar& k = d_.calendar;
    if (rule) c_.rect(b.x, b.y - 22, b.w, 3, BLACK_INK);
    const int64_t today = floorDiv(v_.now, 86400);
    int y = b.y, shown = 0;
    int64_t last = INT64_MIN;
    for (int i = 0; i < k.count; ++i) {
      const Event& e = k.event[i];
      if (v_.now && e.end <= v_.now && e.end > e.start) continue;
      const int64_t day = std::max(floorDiv(e.start, 86400), v_.now ? today : INT64_MIN);  // running for days: under today
      const bool head = day != last;
      if (y + (head ? 62 + 52 : 52) > b.y + b.h) break;
      if (head) {
        const int64_t in = day - today;
        const std::string s = v_.now && in == 0 ? "Today" : v_.now && in == 1 ? "Tomorrow" : std::string(weekday(day)) + " " + date(day, false);
        y += shown ? 62 : 48;
        text(F_BOLD, b.x, y - 14, fit(F_BOLD, s.c_str(), b.w).c_str(), in == 0 ? RED_INK : BLACK_INK);
        last = day;
      }
      const bool began = floorDiv(e.start, 86400) < day;
      const int tx = b.x + 130;
      if (e.allDay || began) c_.rect(b.x, y + 14, 106, 22, GREEN_INK);
      else text(F_BODY, b.x, y + 38, clock(e.start).c_str());
      std::string t = e.title;
      const int64_t lastDay = floorDiv(e.end - 1, 86400);
      if (lastDay > day && e.end > e.start) t += " (to " + date(lastDay, false, true) + ")";
      text(F_BODY, tx, y + 38, fit(F_BODY, t.c_str(), b.x + b.w - tx).c_str());
      y += 52;
      ++shown;
    }
    if (!shown) none(b, k.at ? "Nothing planned" : "No calendar yet");
  }

  void readings(Box b, int per) {
    const Home& h = d_.home;
    const int cw = b.w / std::min<int>(per, h.count);
    c_.rect(b.x, b.y - 10, b.w, 3, BLACK_INK);
    for (int i = 0; i < h.count; ++i) {
      const Reading& r = h.reading[i];
      const int x = b.x + cw * (i % per), y = b.y + 125 * (i / per), room = cw - 24;
      text(F_SMALL, x, y + 36, fit(F_SMALL, r.name, room).c_str());
      // The value always comes first: a long unit gets smaller, then goes.
      const int body = width(F_BODY, r.unit) + 8, small = width(F_SMALL, r.unit) + 8;
      const Font& f = width(F_HEAD, r.value) + (*r.unit ? small : 0) <= room ? F_HEAD : F_BOLD;
      const int e = text(f, x, y + 94, fit(f, r.value, room).c_str()), left = x + room - e;
      if (body <= left) text(F_BODY, e + 8, y + 94, r.unit);
      else if (small <= left) text(F_SMALL, e + 8, y + 94, r.unit);
    }
  }

  void footer(Box b) {
    int x = b.x;
    if (*v_.problem) {
      const int room = b.w - (v_.status ? 420 : 0);
      text(F_SMALL, x, b.y + 28, fit(F_SMALL, v_.problem, room).c_str(), RED_INK);
    } else if (v_.now) {
      text(F_SMALL, x, b.y + 28, ("Updated " + clock(v_.now)).c_str());
    }
    if (!v_.status) return;
    char s[32] = "On USB power";
    if (v_.battery >= 0) snprintf(s, sizeof s, "Battery %d%%%s", v_.battery, v_.charging ? ", charging" : "");
    right(F_SMALL, b.x + b.w, b.y + 28, s, v_.battery >= 0 && v_.battery < 15 && !v_.charging ? RED_INK : BLACK_INK);
  }

 private:
  Canvas& c_;
  const Data& d_;
  const View& v_;
};

}  // namespace dash
