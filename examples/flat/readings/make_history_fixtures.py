#!/usr/bin/env python3
"""Writes examples/flat/readings/history-*.json: all-ok's readings plus a history for basil.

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
cases = {
    "history-week": ("Basil's moisture over a full week (a slow dry-down with a daily ripple), seeded as the panel seeds from Home Assistant's statistics. Tap basil (580, 119) on the soil layer: the sparkline shows the whole week over basil's happy band.", week()),
    "history-gaps": ("Basil has only the last three days of history, with two outages. Tap basil: the line starts four days into the week (three days before now) and breaks at both gaps; nothing is drawn across them.", gaps()),
    "history-single": ("Basil has a single completed bucket of history. Tap basil: one sample is not a sparkline, so the overlay says No history yet.", single()),
    "history-watering": ("Basil dries out to 14% (below its happy band), is watered four and a half days in, and dries again. Tap basil: the line falls through the band, jumps up in one column, and falls again.", watering()),
}
for name, (desc, values) in cases.items():
    readings = json.loads(json.dumps(base["readings"]))
    # The current reading agrees with the newest bucket, so the bar and the line meet.
    readings["sensor.example_basil_moisture"]["value"] = [v for v in values if v is not None][-1]
    doc = {"$schema": base["$schema"], "description": desc, "now": base["now"],
           "readings": readings, "history": {"sensor.example_basil_moisture": values}}
    text = json.dumps(doc, indent=2, ensure_ascii=False)
    # Keep the long arrays on a few lines rather than one number per line.
    def compact(m):
        items = [x.strip() for x in m.group(1).split(",")]
        lines, line = [], []
        for it in items:
            line.append(it)
            if len(line) == 16: lines.append(", ".join(line)); line = []
        if line: lines.append(", ".join(line))
        return '"sensor.example_basil_moisture": [\n      ' + ",\n      ".join(lines) + "\n    ]"
    text = re.sub(r'"sensor\.example_basil_moisture": \[\s*([^\]]*?)\s*\]', compact, text)
    (root / "examples/flat/readings" / f"{name}.json").write_text(text + "\n", encoding="utf-8")
    print(name, sum(v is not None for v in values))
