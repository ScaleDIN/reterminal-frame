// PC side of tools/dash_test.py: runs the dashboard's own parsing and drawing code.
//   host ical <tz> <now utc> <days> <max> <file.ics>...   prints "start end allday title" per event (local seconds)
//   host tz <tz>                                          reads "u <utc>" / "l <local>" lines, prints the conversion
//   host draw <w> <h> <case> <weather.json> <out.raw>     one byte (ink number) per pixel
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <fstream>
#include <iostream>
#include <sstream>
#include "../../src/plugins/dashboard/draw.h"
#include "../../src/plugins/dashboard/parse.h"
using namespace dash;

static std::string slurp(const char* f) {
  std::ifstream i(f, std::ios::binary);
  std::stringstream s;
  s << i.rdbuf();
  return s.str();
}

int main(int n, char** a) {
  const std::string cmd = n > 1 ? a[1] : "";
  if (cmd == "ical") {
    Tz tz;
    if (!parsePosixTz(a[2], tz)) return 2;
    Ical c(tz, atoll(a[3]), atoi(a[4]));
    for (int i = 6; i < n; ++i) {
      const std::string s = slurp(a[i]);
      for (size_t p = 0; p < s.size(); p += 7) c.feed(s.data() + p, std::min<size_t>(7, s.size() - p));  // odd pieces, as from a socket
      if (!c.endCalendar()) { std::cout << "incomplete\n"; return 3; }
    }
    for (const Occurrence& o : c.finish(atoi(a[5])))
      std::cout << (long long)o.start << ' ' << (long long)o.end << ' ' << o.allDay << ' ' << o.title << '\n';
    return 0;
  }
  if (cmd == "tz") {
    Tz tz;
    if (!parsePosixTz(a[2], tz)) return 2;
    char k;
    long long t;
    while (std::cin >> k >> t) std::cout << (long long)(k == 'u' ? tz.toLocal(t) : tz.toUtc(t)) << '\n';
    return 0;
  }
  if (cmd == "draw") {
    const int W = atoi(a[2]), H = atoi(a[3]);
    const std::string kind = a[4];
    static Data d;
    View v;
    v.now = daysFromCivil(2026, 12, 22) * 86400 + 7 * 3600 + 42 * 60;
    v.place = "Berlin";
    v.weather = kind != "calendar";
    v.calendar = v.home = kind != "weather";
    v.status = true;
    v.battery = 82;
    if (kind != "empty") {
      if (!parseWeather(slurp(a[5]), 1, d.weather)) return 4;
      const int64_t t = daysFromCivil(2026, 12, 22) * 86400;
      const struct { int64_t s, e; bool all; const char* title; } E[] = {
          {t - 86400, t + 3 * 86400, true, "Oma zu Besuch"}, {t + 34200, t + 36000, false, "Stand-up"},
          {t + 45000, t + 48600, false, "Lunch with Zoë at the café by the river, second floor"},
          {t + 66600, t + 70200, false, "Choir"}, {t + 86400, t + 2 * 86400, true, "Bin day"},
          {t + 86400 + 32400, t + 86400 + 36000, false, "Dentist 牙医"}, {t + 2 * 86400 + 61200, t + 2 * 86400 + 72000, false, "Dinner"},
          {t + 5 * 86400 + 36000, t + 5 * 86400 + 39600, false, "Train to Köln"}};
      for (const auto& e : E) {
        Event& o = d.calendar.event[d.calendar.count++];
        o.start = e.s; o.end = e.e; o.allDay = e.all;
        copyUtf8(o.title, sizeof o.title, e.title);
      }
      d.calendar.at = d.home.at = 1;
      const char* R[] = {R"({"state":"21.3718","attributes":{"friendly_name":"Living room","unit_of_measurement":"°C"}})",
                         R"({"state":"48","attributes":{"friendly_name":"Humidity","unit_of_measurement":"%"}})",
                         R"({"state":"unavailable","attributes":{"friendly_name":"Garage door sensor battery","unit_of_measurement":"%"}})",
                         R"({"state":"not_home","attributes":{"friendly_name":"Car"}})",
                         R"({"state":"0.2345","attributes":{"friendly_name":"Power price","unit_of_measurement":"EUR/kWh"}})"};
      for (int i = 0; i < (kind == "few" ? 3 : 5); ++i)
        if (!parseReading(R[i], "", d.home.reading[d.home.count++])) return 5;
    }
    if (kind == "extreme") {
      d.weather.temp = -28;
      d.weather.feels = -35;
      d.weather.code = 96;
      const uint8_t codes[] = {0, 1, 2, 45, 63, 73, 95, 0};
      for (int i = 0; i < HOURS; ++i) d.weather.hour[i].code = codes[i], d.weather.hour[i].temp = -28, d.weather.hour[i].rain = 100;
      for (int i = 0; i < DAYS; ++i) d.weather.daily[i].code = codes[i], d.weather.daily[i].hi = d.weather.daily[i].lo = i ? -28 : 104, d.weather.daily[i].rain = 100;
      while (d.home.count < READINGS) d.home.reading[d.home.count] = d.home.reading[0], ++d.home.count;
    }
    if (kind == "empty") v.problem = "No Wi-Fi: HomeNet not found";
    if (kind == "calendar") v.problem = "Calendar: the server said HTTP 404. Shown as of 06:42";
    std::vector<uint8_t> px((size_t)W * H, 9);
    Canvas c;
    c.w = W;
    c.h = H;
    int outside = 0;
    c.rect = [&](int x, int y, int w, int h, Ink k) {
      if (x < 0 || y < 0 || x + w > W || y + h > H) ++outside;
      for (int j = std::max(0, y); j < std::min(H, y + h); ++j)
        for (int i = std::max(0, x); i < std::min(W, x + w); ++i) px[(size_t)j * W + i] = k;
    };
    Painter(c, d, v).draw();
    std::ofstream(a[6], std::ios::binary).write((char*)px.data(), px.size());
    std::cout << "outside " << outside << ", data " << sizeof(Data) << " bytes\n";
    return 0;
  }
  return 1;
}
