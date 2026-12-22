// Dashboard plugin: the date, weather, calendar, Home Assistant values and the frame's own state on one screen.
//
//   Weather         api.open-meteo.com (no account). It gets the coordinates, rounded to about a kilometre.
//   Calendar        up to 3 private iCal links, read as a stream (ical.h), the next 14 days.
//   Home Assistant  <address>/api/states/<entity> with a long-lived access token.
//
// fetch() gets everything, render() draws it (draw.h). The last good values stay in RTC memory, so when something
// can't be reached the screen shows those, and the footer says what is wrong.
//
// Endpoints (under /p/dashboard/):
//   GET  config.json   the settings; links and token are never sent back, only whether they are set
//   POST config        change them; only the fields present                                      (login)
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>
#include <memory>
#include <vector>
#include "../../core/core.h"
#include "../../version.h"
#include "../../webkit.h"
#include "draw.h"
#include "parse.h"

namespace {

constexpr size_t MAX_CALENDAR = 12 * 1024 * 1024;
constexpr uint32_t MAX_CALENDAR_MS = 90 * 1000;
constexpr int CALENDAR_DAYS = 14, MAX_LINKS = 3;

struct Config {
  bool weather = false, calendar = false, home = false, status = true, fahrenheit = false;
  float lat = 0, lon = 0;
  String place, tz = "UTC0", zone;  // tz: POSIX rule, zone: its name, for people
  String links;                     // one per line
  String haUrl, haToken, entities;  // entities: "sensor.x" or "sensor.x = Label", one per line
};

RTC_DATA_ATTR dash::Data g_data;  // survives deep sleep, not a power cut

// Receives a download piece by piece, whatever its encoding.
class Sink : public Stream {
 public:
  Sink(std::function<bool(const uint8_t*, size_t)> f) : f_(f) {}
  size_t write(const uint8_t* b, size_t n) override { return f_(b, n) ? n : 0; }
  size_t write(uint8_t c) override { return write(&c, 1); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

 private:
  std::function<bool(const uint8_t*, size_t)> f_;
};

std::vector<String> lines(const String& s, size_t max) {
  std::vector<String> out;
  for (int a = 0; a < (int)s.length() && out.size() < max;) {
    int b = s.indexOf('\n', a);
    if (b < 0) b = s.length();
    String l = s.substring(a, b);
    l.trim();
    if (l.length()) out.push_back(l);
    a = b + 1;
  }
  return out;
}

// "" when fine, else what went wrong.
String get(const String& url, const String& token, std::function<bool(const uint8_t*, size_t)> f) {
  const bool tls = url.startsWith("https://");
  std::unique_ptr<WiFiClient> c;
  if (tls) {
    auto* s = new WiFiClientSecure();
    s->setCACertBundle(core::CA_BUNDLE);
    s->setTimeout(15);
    c.reset(s);
  } else {
    c.reset(new WiFiClient());
  }
  HTTPClient h;
  h.setUserAgent("reTerminal-frame/" FW_VERSION_STR);
  h.setTimeout(15000);
  h.setConnectTimeout(8000);
  // A token must not follow a redirect to somewhere else.
  h.setFollowRedirects(token.length() ? HTTPC_DISABLE_FOLLOW_REDIRECTS : HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!h.begin(*c, url)) return "bad address";
  if (token.length()) h.addHeader("Authorization", "Bearer " + token);
  const int code = h.GET();
  String err;
  if (code == 401 || code == 403) err = "access refused";
  else if (code == 404) err = "not found";
  else if (code < 0) err = "no answer";
  else if (code != 200) err = "HTTP " + String(code);
  if (err.isEmpty()) {
    Sink sink(f);
    if (h.writeToStream(&sink) < 0) err = "the download broke off";
  }
  h.end();
  return err;
}

String getText(const String& url, const String& token, String& body) {
  body = "";
  return get(url, token, [&](const uint8_t* b, size_t n) { return body.length() + n <= 32768 && body.concat((const char*)b, n); });
}

String js(const String& s) {  // webkit::jsonEscape drops line breaks; the lists here need them
  String o = "\"";
  for (const String& l : lines(s, 50)) o += (o.length() > 1 ? "\\n" : "") + webkit::jsonEscape(l);
  return o + "\"";
}

class Dashboard : public Plugin {
 public:
  const char* key() const override { return "dashboard"; }
  const char* title() const override { return "Dashboard"; }
  bool needsNetwork() override { return true; }

  void begin() override {
    lock_ = xSemaphoreCreateMutex();
    Preferences p;
    p.begin("dash", true);
    c_.weather = p.getBool("wx", false);
    c_.calendar = p.getBool("cal", false);
    c_.home = p.getBool("ha", false);
    c_.status = p.getBool("status", true);
    c_.fahrenheit = p.getBool("f", false);
    c_.lat = p.getFloat("lat", 0);
    c_.lon = p.getFloat("lon", 0);
    c_.place = p.getString("place", "");
    c_.tz = p.getString("tz", c_.tz);
    c_.zone = p.getString("zone", "");
    c_.links = p.getString("links", "");
    c_.haUrl = p.getString("haurl", "");
    c_.haToken = p.getString("hatok", "");
    c_.entities = p.getString("haent", "");
    p.end();
  }

  // A few minutes past midnight, for the new date.
  uint32_t showAgainS() override {
    if (!core::timeKnown()) return UINT32_MAX;
    const int64_t local = zone(config()).toLocal(core::nowUtc());
    return (uint32_t)(86400 + 180 - local % 86400);
  }

  void fetch() override {
    setProblem(core::online() ? "" : core::offlineReason());
    if (!core::online()) return;
    for (int i = 0; i < 50 && !core::timeKnown(); ++i) delay(100);  // right after power-on
    if (!core::timeKnown()) say("The clock", "no answer from the time server");
    const Config c = config();
    const uint32_t version = version_;
    if (c.weather) getWeather(c, version);
    if (c.calendar && core::timeKnown()) getCalendar(c, version);
    if (c.home) getHome(c, version);
  }

  bool render(TFT_eSprite& canvas, core::Step, String& what) override {
    const Config c = config();
    dash::View v;
    if (core::timeKnown()) v.now = zone(c).toLocal(core::nowUtc());
    v.weather = c.weather;
    v.calendar = c.calendar;
    v.home = c.home;
    v.status = c.status;
    v.place = c.place.c_str();
    const String trouble = problem();
    v.problem = trouble.c_str();
    if (c.status) {
      const core::Power p = core::power();
      v.battery = p.percent;
      v.charging = p.charging;
    }
    static const uint16_t INKS[] = {TFT_BLACK, TFT_WHITE, TFT_YELLOW, TFT_RED, TFT_BLUE, TFT_GREEN};
    const uint8_t rot = core::rotation();
    dash::Canvas to;
    to.w = rot & 1 ? core::H : core::W;
    to.h = rot & 1 ? core::W : core::H;
    // Same turns as tools/convert.py: landscape = a quarter turn anticlockwise.
    to.rect = [&canvas, rot](int x, int y, int w, int h, dash::Ink ink) {
      int px = x, py = y;
      if (rot == 1) px = y, py = core::H - x - w;
      else if (rot == 2) px = core::W - x - w, py = core::H - y - h;
      else if (rot == 3) px = core::W - y - h, py = x;
      if (rot & 1) std::swap(w, h);
      canvas.fillRect(px, py, w, h, INKS[ink]);
    };
    xSemaphoreTake(lock_, portMAX_DELAY);
    const std::unique_ptr<dash::Data> d(new dash::Data(g_data));
    xSemaphoreGive(lock_);
    dash::Painter(to, *d, v).draw();
    what = "Dashboard";
    return true;
  }

  String statusJson() override { return "\"problem\":\"" + webkit::jsonEscape(problem()) + "\""; }

  void routes(WebServer& s) override {
    s.on("/p/dashboard/config.json", HTTP_GET, [this, &s] {
      const Config c = config();
      auto b = [](bool x) { return x ? "true" : "false"; };
      String j = String("{\"weather\":") + b(c.weather) + ",\"calendar\":" + b(c.calendar) + ",\"home\":" + b(c.home) +
                 ",\"status\":" + b(c.status) + ",\"fahrenheit\":" + b(c.fahrenheit) + ",\"lat\":" + String(c.lat, 2) +
                 ",\"lon\":" + String(c.lon, 2) + ",\"place\":" + js(c.place) + ",\"zone\":" + js(c.zone) +
                 ",\"links\":" + String(lines(c.links, MAX_LINKS).size()) + ",\"ha_url\":" + js(c.haUrl) +
                 ",\"ha_token\":" + b(c.haToken.length()) + ",\"entities\":" + js(c.entities) + "}";
      s.send(200, "application/json", j);
    });
    s.on("/p/dashboard/config", HTTP_POST, [this, &s] { save(s); });
  }

 private:
  SemaphoreHandle_t lock_ = nullptr;  // for c_, g_data and problem_: the page and the display task both use them
  Config c_;
  volatile uint32_t version_ = 0;  // counts changes: a fetch that began before one is thrown away
  String problem_;

  Config config() {
    xSemaphoreTake(lock_, portMAX_DELAY);
    Config c = c_;
    xSemaphoreGive(lock_);
    return c;
  }
  String problem() {
    xSemaphoreTake(lock_, portMAX_DELAY);
    String s = problem_;
    xSemaphoreGive(lock_);
    return s;
  }
  void setProblem(const String& s) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    problem_ = s;
    xSemaphoreGive(lock_);
  }
  static dash::Tz zone(const Config& c) {
    dash::Tz z;
    dash::parsePosixTz(c.tz.c_str(), z);
    return z;
  }
  template <class T>
  void store(uint32_t version, T& to, const T& from) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    if (version == version_) to = from;
    xSemaphoreGive(lock_);
  }
  void say(const char* what, const String& err, uint32_t lastGood = 0) {
    LOG.printf("[dash] %s: %s\n", what, err.c_str());
    if (problem().length()) return;  // the first one is enough for the footer
    String s = String(what) + ": " + err;
    if (lastGood) s += ", from " + String(dash::Painter::clock(zone(config()).toLocal(lastGood)).c_str());
    setProblem(s);
  }

  void getWeather(const Config& c, uint32_t version) {
    String body;
    String err = getText("https://api.open-meteo.com/v1/forecast?latitude=" + String(c.lat, 2) + "&longitude=" + String(c.lon, 2) +
                         "&current=temperature_2m,apparent_temperature,weather_code,is_day"
                         "&hourly=temperature_2m,precipitation_probability,weather_code,is_day&forecast_hours=25"
                         "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max&forecast_days=6"
                         "&timeformat=unixtime&timezone=auto" + (c.fahrenheit ? "&temperature_unit=fahrenheit" : ""), "", body);
    dash::Weather w;
    if (err.isEmpty() && !dash::parseWeather(body.c_str(), core::nowUtc(), w)) err = "an answer I can't read";
    if (err.length()) return say("Weather", err, g_data.weather.at);
    store(version, g_data.weather, w);
  }

  void getCalendar(const Config& c, uint32_t version) {
    dash::Ical cal(zone(c), core::nowUtc(), CALENDAR_DAYS);
    int n = 0;
    for (const String& url : lines(c.links, MAX_LINKS)) {
      ++n;
      size_t total = 0;
      const uint32_t t0 = millis();
      String err = get(url, "", [&](const uint8_t* b, size_t len) {
        cal.feed((const char*)b, len);
        total += len;
        return total <= MAX_CALENDAR && millis() - t0 < MAX_CALENDAR_MS;
      });
      const bool whole = cal.endCalendar();
      if (err.isEmpty() && !whole) err = "not a calendar";
      LOG.printf("[dash] calendar %d: %u bytes, %lu ms\n", n, (unsigned)total, (unsigned long)(millis() - t0));
      if (err.length()) return say(("Calendar " + String(n)).c_str(), err, g_data.calendar.at);  // keep the old list, complete
    }
    if (!n) return say("Calendar", "no link set");
    std::unique_ptr<dash::Calendar> k(new dash::Calendar);
    dash::setEvents(cal.finish(dash::EVENTS), core::nowUtc(), *k);
    store(version, g_data.calendar, *k);
  }

  void getHome(const Config& c, uint32_t version) {
    if (c.haUrl.isEmpty() || c.haToken.isEmpty()) return say("Home Assistant", "address or token missing");
    dash::Home h;
    memset(&h, 0, sizeof h);
    h.at = core::nowUtc();
    for (const String& l : lines(c.entities, dash::READINGS)) {
      const int eq = l.indexOf('=');
      String id = eq < 0 ? l : l.substring(0, eq), label = eq < 0 ? String() : l.substring(eq + 1), body;
      id.trim();
      label.trim();
      const String err = getText(c.haUrl + "/api/states/" + id, c.haToken, body);
      dash::Reading& r = h.reading[h.count];
      if (err == "not found" || (err.isEmpty() && !dash::parseReading(body.c_str(), label.c_str(), r))) {
        say("Home Assistant", "no " + id);  // the others may be fine
        dash::copyUtf8(r.name, sizeof r.name, label.length() ? label.c_str() : id.c_str());
        strcpy(r.value, "–");
      } else if (err.length()) {
        return say("Home Assistant", err, g_data.home.at);
      }
      ++h.count;
    }
    store(version, g_data.home, h);
  }

  static bool goodUrl(const String& u) {
    if (!u.startsWith("https://") && !u.startsWith("http://")) return false;
    for (char ch : u)
      if ((uint8_t)ch <= 32 || (uint8_t)ch >= 127) return false;
    return u.length() > 10 && u.length() <= 500;
  }

  void save(WebServer& s) {
    if (!core::authorized()) return;
    core::touch();
    auto fail = [&](const String& m) { s.send(400, "application/json", "{\"ok\":false,\"msg\":\"" + webkit::jsonEscape(m) + "\"}"); };
    const Config old = config();
    Config c = old;
    auto flag = [&](const char* k, bool& b) { if (s.hasArg(k)) b = s.arg(k) == "1"; };
    flag("weather", c.weather);
    flag("calendar", c.calendar);
    flag("home", c.home);
    flag("status", c.status);
    flag("fahrenheit", c.fahrenheit);
    if (s.hasArg("lat") && s.hasArg("lon")) {
      c.lat = s.arg("lat").toFloat();
      c.lon = s.arg("lon").toFloat();
      if (!(fabsf(c.lat) <= 90) || !(fabsf(c.lon) <= 180)) return fail("That isn't a place on Earth.");
      c.place = s.arg("place").substring(0, 60);
    }
    if (s.hasArg("tz")) {
      dash::Tz z;
      if (!dash::parsePosixTz(s.arg("tz").c_str(), z)) return fail("Unknown time zone.");
      c.tz = s.arg("tz");
      c.zone = s.arg("zone").substring(0, 60);
    }
    if (s.hasArg("links")) {
      c.links = "";
      for (String l : lines(s.arg("links"), MAX_LINKS + 1)) {
        if (l.startsWith("webcal://")) l = "https://" + l.substring(9);
        if (!goodUrl(l)) return fail("A calendar link has to start with https:// or webcal://.");
        c.links += l + "\n";
      }
      if (lines(c.links, MAX_LINKS + 1).size() > MAX_LINKS) return fail("Up to 3 calendar links.");
    }
    if (s.hasArg("ha_url")) {
      c.haUrl = s.arg("ha_url");
      c.haUrl.trim();
      while (c.haUrl.endsWith("/")) c.haUrl.remove(c.haUrl.length() - 1);
      if (c.haUrl.length() && !goodUrl(c.haUrl)) return fail("The Home Assistant address has to start with http:// or https://.");
      // Never hand a stored token to a different server: it has to be entered again.
      if (c.haUrl != old.haUrl) c.haToken = "";
    }
    if (s.arg("ha_token").length()) {
      c.haToken = s.arg("ha_token");
      c.haToken.trim();
      for (char ch : c.haToken)
        if ((uint8_t)ch <= 32 || (uint8_t)ch >= 127) return fail("That doesn't look like an access token.");
      if (c.haToken.length() > 1000) return fail("That token is too long.");
    }
    if (s.hasArg("entities")) {
      c.entities = "";
      const std::vector<String> all = lines(s.arg("entities"), dash::READINGS + 1);
      if (all.size() > dash::READINGS) return fail("Up to 8 Home Assistant values.");
      for (const String& l : all) {
        String id = l.substring(0, l.indexOf('=') < 0 ? l.length() : l.indexOf('='));
        id.trim();
        bool ok = id.indexOf('.') > 0 && id.length() <= 120 && l.length() <= 200;
        for (char ch : id) ok = ok && (isalnum((unsigned char)ch) || ch == '_' || ch == '.');
        if (!ok) return fail("Not an entity: " + l.substring(0, 60));
        c.entities += l + "\n";
      }
    }
    if (c.weather && c.place.isEmpty()) return fail("Choose a place for the weather first.");
    if (c.calendar && c.links.isEmpty()) return fail("Add a calendar link first.");
    if (c.home && (c.haUrl.isEmpty() || c.haToken.isEmpty() || c.entities.isEmpty()))
      return fail(c.haUrl != old.haUrl && old.haToken.length() ? "New Home Assistant address: enter the token again."
                                                               : "Home Assistant needs an address, a token and at least one entity.");

    Preferences p;
    p.begin("dash", false);
    p.putBool("wx", c.weather);
    p.putBool("cal", c.calendar);
    p.putBool("ha", c.home);
    p.putBool("status", c.status);
    p.putBool("f", c.fahrenheit);
    p.putFloat("lat", c.lat);
    p.putFloat("lon", c.lon);
    p.putString("place", c.place);
    p.putString("tz", c.tz);
    p.putString("zone", c.zone);
    p.putString("links", c.links);
    p.putString("haurl", c.haUrl);
    p.putString("hatok", c.haToken);
    p.putString("haent", c.entities);
    p.end();

    xSemaphoreTake(lock_, portMAX_DELAY);
    c_ = c;
    ++version_;
    // Values that no longer belong to these settings must not come back when something can't be reached.
    if (c.lat != old.lat || c.lon != old.lon || c.fahrenheit != old.fahrenheit) memset(&g_data.weather, 0, sizeof g_data.weather);
    if (c.links != old.links || c.tz != old.tz) memset(&g_data.calendar, 0, sizeof g_data.calendar);
    if (c.haUrl != old.haUrl || c.entities != old.entities) memset(&g_data.home, 0, sizeof g_data.home);
    xSemaphoreGive(lock_);
    s.send(200, "application/json", "{\"ok\":true,\"msg\":\"Saved.\"}");
  }
};

}  // namespace

REGISTER_PLUGIN(Dashboard)
