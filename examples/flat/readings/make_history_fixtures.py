#!/usr/bin/env python3
"""Writes examples/flat/readings/history-*.json: all-ok's readings plus a history for basil
(the plant cases) or for the living room's climate pin (temperature and humidity).

Run from anywhere: python3 examples/flat/readings/make_history_fixtures.py
The sparkline goldens (host/README.md) render these; regenerate the goldens after changing them.
"""
import json
import math
import re
from pathlib import Path

root = Path(__file__).resolve().parents[3]
base = json.loads((root / "examples/flat/readings/all-ok.json").read_text())
N = 336  # 7 days of 30-minute buckets
def r1(x): return round(x, 1)
def week():
    # A slow dry-down from 44% to 31% with a daily ripple (warmer afternoons read drier).
    return [r1(44 - 13 * k / (N - 1) + 1.2 * math.sin(2 * math.pi * k / 48)) for k in range(N)]
def gaps():
    # The panel and HA have only the last three days, with a 5-hour and a 9-hour outage.
    v = [None] * N
    for k in range(N - 144, N):
        v[k] = r1(38 - 6 * (k - (N - 144)) / 143 + 0.8 * math.sin(2 * math.pi * k / 48))
    for k in range(N - 110, N - 100): v[k] = None
    for k in range(N - 50, N - 32): v[k] = None
    return v
def single():
    return [None] * (N - 1) + [30]
def watering():
    # Dries from 46% to 14% (water now), is watered at day 4.5 back to 47%, dries again.
    v = []
    jump = 216
    for k in range(N):
        if k < jump: v.append(r1(46 - 32 * k / (jump - 1)))
        else: v.append(r1(47 - 9 * (k - jump) / (N - 1 - jump)))
    return v
def r2(x): return round(x, 2)  # climate sensors report hundredths; rounding coarser draws stairs
def climate_week():
    # Heating cycles: 20 °C at night, 22.5 in the evening; humidity the other way round.
    t = [r2(21.2 + 1.3 * math.sin(2 * math.pi * (k - 30) / 48) + 0.3 * math.sin(k / 7)) for k in range(N)]
    h = [r2(50 - 6 * math.sin(2 * math.pi * (k - 30) / 48) + 2 * math.sin(k / 11)) for k in range(N)]
    return t, h
def climate_gaps():
    t, h = climate_week()
    for k in list(range(0, 100)) + list(range(180, 200)) + list(range(290, 296)):
        t[k] = None
        h[k] = None
    return t, h
def climate_flat():
    return [21.0] * N, [50.0] * N
def climate_single():
    return [None] * (N - 1) + [21.5], [None] * (N - 1) + [48]
def plateau_afternoon():
    # A pot in the sun (the soil rule's pilot, D-086): 30 raw every night, the probe drying to 8
    # raw at 14:00 and back by 18:00, every day. The newest bucket is 14:30, now is 15:00 UTC.
    # Bucket k (oldest first) starts (N - k) * 30 min before now.
    v = []
    for k in range(N):
        hour = (15.0 - (N - k) * 0.5) % 24.0
        dip = 22 * math.sin(math.pi * (hour - 10) / 8) if 10 <= hour < 18 else 0.0
        v.append(r1(30 - dip))
    return v
T = "sensor.example_living_temperature"
H = "sensor.example_living_humidity"
B = "sensor.example_basil_moisture"
cases = {
    "history-week": ("Basil's moisture over a full week (a slow dry-down with a daily ripple), seeded as the panel seeds from Home Assistant's statistics. Tap basil (580, 119) on the soil layer: the sparkline shows the whole week over basil's happy band.", week()),
    "history-gaps": ("Basil has only the last three days of history, with two outages. Tap basil: the line starts four days into the week (three days before now) and breaks at both gaps; nothing is drawn across them.", gaps()),
    "history-single": ("Basil has a single completed bucket of history. Tap basil: one sample is not a sparkline, so the overlay says No history yet.", single()),
    "history-watering": ("Basil dries out to 14% (below its happy band), is watered four and a half days in, and dries again. Tap basil: the line falls through the band, jumps up in one column, and falls again.", watering()),
    "plateau-afternoon": ("Basil in a sunny window at 15:00 UTC: every night 30 raw (55 %), every afternoon down to 8 raw (15 %) at 14:00, back by 18:00; now 9.7 raw (18 %). With soil.rule plateau (D-086) basil is judged on last night's 55 % and is happy; with raw it is thirsty. Tap basil (580, 119) on the soil layer.", plateau_afternoon()),
    "history-climate-week": ("The living room's climate pin over a full week: temperature with heating cycles (20 to 22.5 °C) and humidity moving the other way. Tap it (220, 292) on the temperature layer: temperature is the large graph over its comfort band, humidity the small one below; on the humidity layer they swap.", climate_week()),
    "history-climate-gaps": ("The living room's climate pin with two days missing at the start of the week and two outages since. Tap it (220, 292): both graphs start late and break at the gaps.", climate_gaps()),
    "history-climate-flat": ("The living room's climate pin holding 21.0 °C and 50 % all week. Tap it (220, 292): flat lines, the scale widened to its minimum (4 °C, 20 %) around them.", climate_flat()),
    "history-climate-single": ("The living room's climate pin with one completed bucket of history. Tap it (220, 292): both graphs say No history yet.", climate_single()),
}
for name, (desc, values) in cases.items():
    series = {T: values[0], H: values[1]} if name.startswith("history-climate") else {B: values}
    readings = json.loads(json.dumps(base["readings"]))
    # The current reading agrees with the newest bucket, so the bar and the line meet.
    for entity, v in series.items():
        readings[entity]["value"] = [x for x in v if x is not None][-1]
    now = base["now"]
    if name == "plateau-afternoon":
        # Six hours later than the others: every reading confirmed five minutes before now, and
        # basil's live reading on the afternoon curve (15:00), not the newest bucket.
        now = "2026-01-15T15:00:00Z"
        for r in readings.values():
            r["last_updated"] = "2026-01-15T14:55:00Z"
        readings[B]["value"] = r1(30 - 22 * math.sin(math.pi * 5 / 8))
    doc = {"$schema": base["$schema"], "description": desc, "now": now,
           "readings": readings, "history": series}
    text = json.dumps(doc, indent=2, ensure_ascii=False)
    # Keep the long arrays on a few lines rather than one number per line.
    def compact(m):
        items = [x.strip() for x in m.group(2).split(",")]
        lines, line = [], []
        for it in items:
            line.append(it)
            if len(line) == 16: lines.append(", ".join(line)); line = []
        if line: lines.append(", ".join(line))
        return '"' + m.group(1) + '": [\n      ' + ",\n      ".join(lines) + "\n    ]"
    text = re.sub(r'"(sensor\.example_[a-z_]+)": \[\s*([^\]]*?)\s*\]', compact, text)
    (root / "examples/flat/readings" / f"{name}.json").write_text(text + "\n", encoding="utf-8")
    print(name, {e: sum(x is not None for x in v) for e, v in series.items()})
