// What the dashboard shows. Plain data: it is kept in RTC memory, so the last values survive deep sleep.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace dash {

constexpr int HOURS = 8, DAYS = 6, EVENTS = 14, READINGS = 8;

struct Hour { int64_t local; int16_t temp; uint8_t code, rain; bool day; };
struct Day { int64_t local; int16_t hi, lo; uint8_t code, rain; };
struct Weather {
  uint32_t at;  // UTC of the last good fetch, 0 = never
  int16_t temp, feels;
  uint8_t code;
  bool day;
  uint8_t hours, days;
  Hour hour[HOURS];
  Day daily[DAYS];
};
struct Event { int64_t start, end; bool allDay; char title[64]; };  // local times
struct Calendar { uint32_t at; uint8_t count; Event event[EVENTS]; };
struct Reading { char name[28], value[20], unit[12]; };
struct Home { uint32_t at; uint8_t count; Reading reading[READINGS]; };

struct Data {
  Weather weather;
  Calendar calendar;
  Home home;
};

// Everything drawing needs besides Data.
struct View {
  int64_t now = 0;            // local, 0 = clock not set
  int32_t utcOffset = 0;
  bool weather = false, calendar = false, home = false, status = false;  // sections switched on
  const char* place = "";
  int battery = -1;           // %, -1 = none
  bool charging = false;
  const char* problem = "";   // why the latest update isn't complete, "" = fine
};

}  // namespace dash
