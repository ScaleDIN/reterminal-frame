// Turns the answers of Open-Meteo and Home Assistant into Data. No hardware here (see tools/dash_test.py).
#pragma once
#include <ArduinoJson.h>
#include <stdio.h>
#include <string>
#include "data.h"
#include "ical.h"

namespace dash {

inline int16_t rounded(JsonVariantConst v) { return v.is<float>() ? (int16_t)lroundf(v.as<float>()) : INT16_MIN; }

template <class Input>
bool parseWeather(Input&& in, uint32_t nowUtc, Weather& out) {
  JsonDocument doc;
  if (deserializeJson(doc, in)) return false;
  JsonObjectConst cur = doc["current"], h = doc["hourly"], d = doc["daily"];
  if (!cur["temperature_2m"].is<float>() || !h["time"].is<JsonArrayConst>() || !d["time"].is<JsonArrayConst>()) return false;
  Weather w;
  memset(&w, 0, sizeof w);
  const int64_t off = doc["utc_offset_seconds"] | 0;
  w.at = nowUtc;
  w.temp = rounded(cur["temperature_2m"]);
  w.feels = rounded(cur["apparent_temperature"]);
  w.code = cur["weather_code"] | 3;
  w.day = (cur["is_day"] | 1) != 0;
  const int n = (int)h["time"].size();
  for (int i = 3; i < n && w.hours < HOURS; i += 3) {
    Hour& x = w.hour[w.hours++];
    x.local = h["time"][i].as<int64_t>() + off;
    x.temp = rounded(h["temperature_2m"][i]);
    x.code = h["weather_code"][i] | 3;
    x.day = (h["is_day"][i] | 1) != 0;
    for (int k = i - 2; k <= i; ++k) x.rain = std::max<uint8_t>(x.rain, h["precipitation_probability"][k] | 0);
  }
  const int m = (int)d["time"].size();
  for (int i = 0; i < m && w.days < DAYS; ++i) {
    Day& x = w.daily[w.days++];
    x.local = d["time"][i].as<int64_t>() + off;
    x.hi = rounded(d["temperature_2m_max"][i]);
    x.lo = rounded(d["temperature_2m_min"][i]);
    x.code = d["weather_code"][i] | 3;
    x.rain = d["precipitation_probability_max"][i] | 0;
  }
  out = w;
  return true;
}

// One entity of Home Assistant's /api/states/<id>. `label` empty = its friendly name.
template <class Input>
bool parseReading(Input&& in, const char* label, Reading& out) {
  JsonDocument filter, doc;
  filter["state"] = true;
  filter["attributes"]["friendly_name"] = true;
  filter["attributes"]["unit_of_measurement"] = true;
  if (deserializeJson(doc, in, DeserializationOption::Filter(filter)) || !doc["state"].is<const char*>()) return false;
  const char* state = doc["state"];
  char value[32];
  char* end = nullptr;
  const double v = strtod(state, &end);
  const char* dot = strchr(state, '.');
  if (*state && !*end && dot && strlen(dot) > 2) {  // 21.3718 -> 21.4, 0.2345 -> 0.23
    snprintf(value, sizeof value, "%.*f", fabs(v) >= 10 ? 1 : 2, v);
  } else if (!strcmp(state, "unavailable") || !strcmp(state, "unknown")) {
    strcpy(value, "–");
  } else {
    copyUtf8(value, sizeof value, state);
    if (value[0] >= 'a' && value[0] <= 'z') value[0] -= 32;  // on -> On
    for (char* c = value; *c; ++c)
      if (*c == '_') *c = ' ';
  }
  memset(&out, 0, sizeof out);
  copyUtf8(out.value, sizeof out.value, value);
  copyUtf8(out.unit, sizeof out.unit, strcmp(value, "–") ? doc["attributes"]["unit_of_measurement"] | "" : "");
  copyUtf8(out.name, sizeof out.name, *label ? label : doc["attributes"]["friendly_name"] | "");
  return true;
}

inline void setEvents(const std::vector<Occurrence>& v, uint32_t nowUtc, Calendar& out) {
  memset(&out, 0, sizeof out);
  out.at = nowUtc;
  for (const Occurrence& o : v) {
    if (out.count == EVENTS) break;
    Event& e = out.event[out.count++];
    e.start = o.start;
    e.end = o.end;
    e.allDay = o.allDay;
    copyUtf8(e.title, sizeof e.title, o.title);
  }
}

}  // namespace dash
