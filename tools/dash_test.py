#!/usr/bin/env python3
"""Tests the dashboard plugin on a PC: compiles its own parsing and drawing code (test/dashboard/host.cpp), checks the
calendar and time zones against python-dateutil, and draws the screen into build/dash_test/*.png.

    python tools/dash_test.py            # needs zig or g++, pillow, numpy, python-dateutil; run `pio run` once first
    python tools/dash_test.py --draw     # only the pictures
"""
import random
import shutil
import subprocess
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path

import numpy as np
from dateutil import rrule
from dateutil import zoneinfo as dzi
from PIL import Image

from convert import INKS

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build" / "dash_test"
EXE = OUT / "host.exe"
UTC = timezone.utc
EPOCH = datetime(1970, 1, 1)
ZONES = {
    "Europe/Berlin": ("CET-1CEST,M3.5.0,M10.5.0/3", """STANDARD;+0200;+0100;19701025T030000;FREQ=YEARLY;BYMONTH=10;BYDAY=-1SU
DAYLIGHT;+0100;+0200;19700329T020000;FREQ=YEARLY;BYMONTH=3;BYDAY=-1SU"""),
    "America/New_York": ("EST5EDT,M3.2.0,M11.1.0", """DAYLIGHT;-0500;-0400;19700308T020000;FREQ=YEARLY;BYMONTH=3;BYDAY=2SU
STANDARD;-0400;-0500;19701101T020000;FREQ=YEARLY;BYMONTH=11;BYDAY=1SU"""),
    "Australia/Sydney": ("AEST-10AEDT,M10.1.0,M4.1.0/3", """STANDARD;+1100;+1000;19700405T030000;FREQ=YEARLY;BYMONTH=4;BYDAY=1SU
DAYLIGHT;+1000;+1100;19701004T020000;FREQ=YEARLY;BYMONTH=10;BYDAY=1SU"""),
    "Asia/Singapore": ("<+08>-8", "STANDARD;+0800;+0800;19700101T000000;"),
}
DB = dzi.get_zonefile_instance()
fails = 0


def secs(dt):
    return int((dt.replace(tzinfo=None) - EPOCH).total_seconds())


def utc_of(local, zone):  # wall clock -> UTC, naive in and out
    return local.replace(tzinfo=DB.get(zone)).astimezone(UTC).replace(tzinfo=None)


def local_of(utc, zone):
    return utc.replace(tzinfo=UTC).astimezone(DB.get(zone)).replace(tzinfo=None)


def run(*args, stdin=None):
    r = subprocess.run([str(EXE), *map(str, args)], input=stdin, capture_output=True, encoding="utf-8")
    if r.returncode:
        raise SystemExit(f"host {args[0]} failed ({r.returncode}): {r.stdout}{r.stderr}")
    return r.stdout.splitlines()


def check(what, got, want):
    global fails
    if got != want:
        fails += 1
        if fails <= 8:
            print(f"FAIL {what}\n  got  {got}\n  want {want}")


def vtimezone(zone):
    out = ["BEGIN:VTIMEZONE", f"TZID:{zone}"]
    for part in ZONES[zone][1].splitlines():
        kind, a, b, start, rule = part.split(";", 4)
        out += [f"BEGIN:{kind}", f"TZOFFSETFROM:{a}", f"TZOFFSETTO:{b}", f"DTSTART:{start}"] + ([f"RRULE:{rule}"] if rule else []) + [f"END:{kind}"]
    return out + ["END:VTIMEZONE"]


def fold(lines):
    out = []
    for l in lines:
        b = l.encode()
        out.append(b[:70])
        out += [b" " + b[i:i + 69] for i in range(70, len(b), 69)]
    return b"\r\n".join(out) + b"\r\n"


def calendar(name, lines, zones=()):
    f = OUT / f"{name}.ics"
    f.write_bytes(fold(["BEGIN:VCALENDAR", "VERSION:2.0"] + [x for z in zones for x in vtimezone(z)] + lines + ["END:VCALENDAR"]))
    return f


def event(uid, *props):
    return ["BEGIN:VEVENT", f"UID:{uid}", *props, "END:VEVENT"]


def ask(files, now, home="Europe/Berlin", days=14, top=50):
    """now: UTC naive. -> [(local start, local end, all day, title)]"""
    out = []
    for l in run("ical", ZONES[home][0], secs(now), days, top, *files):
        s, e, a, t = l.split(" ", 3)
        out.append((EPOCH + timedelta(seconds=int(s)), EPOCH + timedelta(seconds=int(e)), a == "1", t))
    return out


# ---------------------------------------------------------------- time zones
def test_zones():
    rnd = random.Random(1)
    for z, (posix, _) in ZONES.items():
        ts = [rnd.randrange(secs(datetime(2024, 1, 1)), secs(datetime(2036, 1, 1))) for _ in range(3000)]
        got = run("tz", posix, stdin="".join(f"u {t}\n" for t in ts))
        check(f"UTC to {z}", [int(x) for x in got], [secs(local_of(EPOCH + timedelta(seconds=t), z)) for t in ts])
        locs = [EPOCH + timedelta(seconds=t) for t in ts]
        locs = [l for l in locs if local_of(utc_of(l, z), z) == l]  # skipped hours: no right answer to compare
        got = run("tz", posix, stdin="".join(f"l {secs(l)}\n" for l in locs))
        check(f"{z} to UTC", [int(x) for x in got], [secs(utc_of(l, z)) for l in locs])


# ---------------------------------------------------------------- random repeating events against dateutil
def random_rule(rnd, start):
    freq = rnd.choice(["DAILY", "WEEKLY", "WEEKLY", "MONTHLY", "MONTHLY", "YEARLY"])
    D = ["MO", "TU", "WE", "TH", "FR", "SA", "SU"]
    r = [f"FREQ={freq}"]
    if rnd.random() < .5:
        r.append(f"INTERVAL={rnd.randint(1, 4)}")
    if freq == "WEEKLY" and rnd.random() < .7:
        r.append("BYDAY=" + ",".join(rnd.sample(D, rnd.randint(1, 4))))
        if rnd.random() < .4:
            r.append("WKST=" + rnd.choice(["SU", "MO"]))
    if freq == "DAILY" and rnd.random() < .3:
        r.append("BYDAY=MO,TU,WE,TH,FR")
    if freq in ("MONTHLY", "YEARLY"):
        if freq == "YEARLY" and rnd.random() < .6:
            r.append(f"BYMONTH={','.join(map(str, sorted(rnd.sample(range(1, 13), rnd.randint(1, 3)))))}")
        k = rnd.random()
        if k < .3:
            r.append(f"BYDAY={rnd.choice(['1', '2', '3', '4', '-1', '-2'])}{rnd.choice(D)}")
        elif k < .5:
            r.append(f"BYMONTHDAY={rnd.choice(['1', '15', '31', '-1', '-3', '10,20'])}")
        elif k < .7 and (freq == "MONTHLY" or len(r) and r[-1].startswith("BYMONTH=")):
            r += ["BYDAY=MO,TU,WE,TH,FR", f"BYSETPOS={rnd.choice(['1', '-1', '2'])}"]
    return r


def test_rules(n=400):
    rnd = random.Random(7)
    jobs = []
    for i in range(n):
        zone = rnd.choice(list(ZONES))
        home = rnd.choice(list(ZONES))
        start = datetime(rnd.choice([2019, 2023, 2025, 2026]), rnd.randint(1, 12), rnd.randint(1, 28), rnd.randint(5, 23), rnd.choice([0, 30]))
        now = datetime(2026, rnd.randint(1, 12), rnd.randint(1, 28), rnd.randint(0, 23), rnd.randint(1, 29))
        rule = random_rule(rnd, start)
        k = rnd.random()
        if k < .25:
            rule.append(f"COUNT={rnd.randint(1, 60)}")
        elif k < .45:
            rule.append("UNTIL=" + max(start + timedelta(days=1), now + timedelta(days=rnd.randint(-20, 20), hours=rnd.randint(0, 23))).strftime("%Y%m%dT%H%M%SZ"))
        jobs.append((i, zone, home, start, now, rule))
    for i, zone, home, start, now, rule in jobs:
        text = ";".join(rule)
        naive = ";".join(x for x in rule if not x.startswith("UNTIL"))
        until = next((datetime.strptime(x[6:], "%Y%m%dT%H%M%SZ") for x in rule if x.startswith("UNTIL")), None)
        occ = list(rrule.rrulestr(naive, dtstart=start).between(now - timedelta(days=3650), now + timedelta(days=20), inc=True))
        first = [start] if start not in occ else []
        if first and "COUNT=" in text:  # iCalendar counts the first event even when it doesn't fit the rule
            c = int(text.split("COUNT=")[1].split(";")[0])
            occ = occ[:c - 1]
        skipped = {o for o in occ if rnd.random() < .15 and o != start}
        length = timedelta(minutes=rnd.choice([30, 90, 26 * 60]))
        want = []
        until_local = secs(local_of(now, home)) // 86400 * 86400 + 14 * 86400
        for o in sorted(set(first + occ)):
            u = utc_of(o, zone)
            if until and u > until and o != start or o in skipped:
                continue
            s, e = local_of(u, home), local_of(u + length, home)
            if e > local_of(now, home) and secs(s) < until_local and local_of(u, zone) == o:
                want.append((s, e, False, "x"))
        if any(local_of(utc_of(o, zone), zone) != o for o in occ):
            continue  # falls into a skipped hour: readings differ
        props = [f"DTSTART;TZID={zone}:{start:%Y%m%dT%H%M%S}", f"DTEND;TZID={zone}:{start + length:%Y%m%dT%H%M%S}", f"RRULE:{text}", "SUMMARY:x"]
        near = sorted(o for o in skipped if abs(o - now) < timedelta(days=40))
        if near:
            props.append(f"EXDATE;TZID={zone}:" + ",".join(f"{o:%Y%m%dT%H%M%S}" for o in near))
        # A DST change inside a long event moves its local end; DTEND is a wall time, so compare starts only then.
        got = ask([calendar("rule", event("a", *props), {zone})], now, home)
        check(f"#{i} {zone} -> {home} from {start} at {now}Z: {text}", [g[0] for g in got], [w[0] for w in want])


# ---------------------------------------------------------------- tricky calendars by hand
def test_cases():
    B = "Europe/Berlin"
    now = datetime(2026, 12, 22, 6, 42)  # 07:42 in Berlin, a Tuesday
    d = lambda day, h=0, m=0: datetime(2026, 12, day, h, m)
    weekly = [f"DTSTART;TZID={B}:20261201T090000", f"DTEND;TZID={B}:20261201T100000", "RRULE:FREQ=WEEKLY;BYDAY=TU,TH"]
    c = [
        ("moved, cancelled and edited occurrences",
         event("w", *weekly, "SUMMARY:Stand-up") +
         event("w", f"RECURRENCE-ID;TZID={B}:20261224T090000", f"DTSTART;TZID={B}:20261223T110000", f"DTEND;TZID={B}:20261223T113000", "SUMMARY:Stand-up (moved)") +
         event("w", "RECURRENCE-ID:20261229T080000Z", f"DTSTART;TZID={B}:20261229T090000", "STATUS:CANCELLED"),
         [(d(22, 9), d(22, 10), False, "Stand-up"), (d(23, 11), d(23, 11, 30), False, "Stand-up (moved)"), (d(31, 9), d(31, 10), False, "Stand-up")]),
        ("all-day, several days, already running, over",
         event("1", "DTSTART;VALUE=DATE:20261221", "DTEND;VALUE=DATE:20261224", "SUMMARY:Trip") +
         event("2", "DTSTART;VALUE=DATE:20261225", "SUMMARY:Christmas") +
         event("3", "DTSTART;VALUE=DATE:20261220", "DTEND;VALUE=DATE:20261222", "SUMMARY:Over") +
         event("4", "DTSTART;VALUE=DATE:19901226", "DTEND;VALUE=DATE:19901227", "RRULE:FREQ=YEARLY", "SUMMARY:Birthday"),
         [(d(21), d(24), True, "Trip"), (d(25), d(26), True, "Christmas"), (d(26), d(27), True, "Birthday")]),
        ("text escapes, folding, alarms, duration, UTC",
         ["BEGIN:VEVENT", "UID:5", "DTSTART:20261222T170000Z", "DURATION:PT1H30M", r"SUMMARY:Dinner\, wine\; Zoë — a long title that is folded",
          "BEGIN:VALARM", "TRIGGER:-PT10M", "SUMMARY:wrong", "DURATION:PT5M", "END:VALARM", "DESCRIPTION:" + "x" * 5000, "END:VEVENT"],
         [(d(22, 18), d(22, 19, 30), False, "Dinner, wine; Zoë — a long title that is folded")]),
        ("a title without a name, and a to-do that is not an event",
         event("6", "DTSTART:20261223T100000Z", "DTEND:20261223T110000Z") + ["BEGIN:VTODO", "DTSTART:20261223T100000Z", "SUMMARY:Todo", "END:VTODO"],
         [(d(23, 11), d(23, 12), False, "Busy")]),
        ("all-day repeat with an excluded day",
         event("7", "DTSTART;VALUE=DATE:20261220", "RRULE:FREQ=DAILY;UNTIL=20261225", "EXDATE;VALUE=DATE:20261223", "SUMMARY:Advent"),
         [(d(x), d(x + 1), True, "Advent") for x in (22, 24, 25)]),
    ]
    for name, lines, want in c:
        check(name, ask([calendar("case", lines, [B])], now), want)
    # Outlook: Windows zone name in quotes, dates of the rule as BYDAY; Apple: old rules listed before the current ones.
    ol = ["BEGIN:VTIMEZONE", "TZID:Eastern Standard Time", "BEGIN:STANDARD", "DTSTART:16010101T020000", "TZOFFSETFROM:-0400", "TZOFFSETTO:-0500",
          "RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=1SU;BYMONTH=11", "END:STANDARD", "BEGIN:DAYLIGHT", "DTSTART:16010101T020000", "TZOFFSETFROM:-0500",
          "TZOFFSETTO:-0400", "RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=2SU;BYMONTH=3", "END:DAYLIGHT", "END:VTIMEZONE"]
    f = calendar("case", ol + event("o", 'DTSTART;TZID="Eastern Standard Time":20261222T090000', 'DTEND;TZID="Eastern Standard Time":20261222T100000', "SUMMARY:Call"))
    check("Outlook zone", ask([f], now), [(d(22, 15), d(22, 16), False, "Call")])
    apple = ["BEGIN:VTIMEZONE", "TZID:Asia/Singapore", "BEGIN:STANDARD", "DTSTART:19010101T000000", "TZOFFSETFROM:+0655", "TZOFFSETTO:+0700", "RDATE:19010101T000000", "END:STANDARD",
             "BEGIN:DAYLIGHT", "DTSTART:19330101T000000", "TZOFFSETFROM:+0700", "TZOFFSETTO:+0720", "RDATE:19330101T000000", "END:DAYLIGHT",
             "BEGIN:STANDARD", "DTSTART:19820101T000000", "TZOFFSETFROM:+0730", "TZOFFSETTO:+0800", "RDATE:19820101T000000", "END:STANDARD", "END:VTIMEZONE"]
    f = calendar("case", apple + event("s", "DTSTART;TZID=Asia/Singapore:20261223T200000", "DTEND;TZID=Asia/Singapore:20261223T210000", "SUMMARY:SG"))
    check("Apple zone", ask([f], now), [(d(23, 13), d(23, 14), False, "SG")])
    # Two calendars; same UID in both must not mix. A cut-off download is refused.
    a = calendar("a", event("u", *weekly, "SUMMARY:A"), [B])
    b = calendar("b", event("u", f"RECURRENCE-ID;TZID={B}:20261222T090000", f"DTSTART;TZID={B}:20261222T120000", f"DTEND;TZID={B}:20261222T130000", "SUMMARY:B"), [B])
    check("two calendars", [x[3] for x in ask([a, b], now, days=1)], ["A", "B"])
    (OUT / "cut.ics").write_bytes(a.read_bytes()[:-20])
    r = subprocess.run([str(EXE), "ical", ZONES[B][0], "0", "14", "9", str(OUT / "cut.ics")], capture_output=True, text=True)
    check("cut-off file", r.stdout.strip(), "incomplete")
    # Big: 20000 past events around one future one.
    big = [x for i in range(20000) for x in event(f"p{i}", f"DTSTART:20{i % 25:02d}0101T100000Z", f"DTEND:20{i % 25:02d}0101T110000Z", f"SUMMARY:{i}")]
    f = calendar("big", big + event("n", "DTSTART:20261224T100000Z", "DTEND:20261224T110000Z", "SUMMARY:Next"))
    check("big file", ask([f], now), [(d(24, 11), d(24, 12), False, "Next")])


# ---------------------------------------------------------------- pictures
def draw():
    lut = np.array([rgb for _, _, rgb in INKS], np.uint8)
    names = [n for n, _, _ in INKS]
    lut = lut[[names.index(n) for n in ("black", "white", "yellow", "red", "blue", "green")]]
    for w, h, o in ((1200, 1600, "portrait"), (1600, 1200, "landscape")):
        for kind in ("full", "few", "weather", "calendar", "extreme", "empty"):
            raw = OUT / "d.raw"
            msg = run("draw", w, h, kind, ROOT / "test" / "dashboard" / "weather.json", raw)[0]
            check(f"{o} {kind}: drawn outside the screen", msg.split(",")[0], "outside 0")
            px = np.fromfile(raw, np.uint8).reshape(h, w)
            check(f"{o} {kind}: inks", bool(px.max() <= 5), True)
            Image.fromarray(lut[px]).save(OUT / f"{o}_{kind}.png")
    print("Pictures:", OUT, "-", msg)


def compiler():
    gxx = shutil.which("g++")
    if not gxx:
        return ["zig", "c++"]
    if sys.platform != "win32" or " " not in gxx:
        return [gxx]
    import ctypes  # a MinGW g++ in a folder with a space can't find its own files: give it the short (8.3) path
    lib = str(Path(gxx).resolve().parent.parent / "x86_64-w64-mingw32" / "lib")
    short = ctypes.create_unicode_buffer(1024)
    ctypes.windll.kernel32.GetShortPathNameW(lib, short, 1024)
    return [gxx, "-static", "-B" + short.value.replace("\\", "/") + "/"]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    json = ROOT / ".pio" / "libdeps" / "reterminal_e1004" / "ArduinoJson" / "src"
    subprocess.run([*compiler(), "-std=gnu++11", "-O1", "-Wall", "-Wextra", "-I", str(json), str(ROOT / "test" / "dashboard" / "host.cpp"), "-o", str(EXE)], check=True)
    if "--draw" not in sys.argv:
        test_zones()
        test_rules()
        test_cases()
    draw()
    print("all good" if not fails else f"{fails} FAILED")
    return bool(fails)


if __name__ == "__main__":
    sys.exit(main())
