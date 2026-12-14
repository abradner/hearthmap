# examples/

Public-safe examples only. Everything here is **fictional**: the flat, its rooms, its plants and
every entity id (all `sensor.example_*`). A real house's config lives in a private repository
and never here (`AGENTS.md` §4).

## `flat/`: a six-room flat with a balcony

`flat/config.json` is a fictional flat on a 12 x 10 grid (map area 864 x 720 px at x 40, y 76,
the map region of the UI spec below the 64 px top bar, so one grid unit is 72 px in both
directions and map distances are undistorted):

```
x: 0          5     8          12
   +----------+-----+----------+  y=0
   |          |Kitch| Study    |
   |  Living  +-----+----------+  y=4
   |          | Hallway        |
   +----------+   +-----+------+  y=6
   | Balcony  |Hal|Bath-| Bed- |
   | (outdoor)|l  |room | room |
   +----------+---+-----+------+  y=10
              5   7    9.5    12
```

Rooms: living (0–5 x 0–6), kitchen (5–8 x 0–4), study (8–12 x 0–4), an L-shaped hallway, bathroom
(7–9.5 x 6–10), bedroom (9.5–12 x 6–10), and an outdoor balcony (0–5 x 6–10).

Pins: six climate pins (one outdoor), two air-quality pins, one soil probe in a balcony planter
(a `soil` pin: on the soil layer, never in the HUD), and eight plants chosen to exercise
calibration: an ordinary 0–100-ish percentage (monstera), a happy range on both sides (fiddle-leaf
fig), a sensor that really reads 0% (basil, which also binds the reserved `predicted_dry_at`), an
**inverted** ADC range, dry 2900 / wet 1300 (pothos), a one-sided happy range (fern), and a per-pin
stale override of 6 h (cherry tomato). The HUD cap is 4 so a fixture can overflow it.

The air layer's `warn_above` is lowered to 1000 ppm to show a partial layer override.

## Readings fixtures

`flat/readings/*.json` are snapshots of Home Assistant state for the host renderer and tests.
Format (`schema/readings.schema.json`):

```json
{
  "description": "free text: what this fixture shows",
  "now": "2026-01-15T09:00:00Z",
  "readings": {
    "sensor.example_living_temperature": {
      "value": 21.5,
      "unit": "°C",
      "last_updated": "2026-01-15T08:55:00Z"
    }
  }
}
```

- `now`: the moment the snapshot represents, passed to core as `now`. RFC 3339 with an explicit
  offset.
- `readings`: entity id → reading. An entity bound in the config but **absent** here is
  *missing* (never received), which core reports as stale.
- `value`: a number, or the literal HA states `"unavailable"` / `"unknown"`.
- `unit`: HA's `unit_of_measurement`, informational (core does not convert). Optional.
- `last_updated`: when HA last changed or refreshed the state. RFC 3339 with an offset.
- `history` (optional): the entity id of a kept series (a plant's or soil pin's moisture, a
  temperature or humidity pin's temperature or humidity) → its past values, one per 30-minute bucket, oldest
  first, the last being the bucket completed just before `now`; `null` is a gap; at most 336
  (a week). Raw sensor units, like `value`. The host seeds each plant's history ring from it
  through core's `seed_history()`, as the panel seeds from Home Assistant's statistics
  (`docs/decisions.md` D-081). Its keys must be kept series (`schema/validate.py` checks).

Every entity a fixture mentions must be bound by a pin in the config (`schema/validate.py`
checks), so a typo cannot silently test nothing.

### What each fixture should show

Thirst values below are 1 − (raw − dry) / (wet − dry). The view-model tests and golden
images assert these outcomes; if a rule in `docs/decisions.md` changes, update this table
in the same PR.

**`all-ok`**: every sensor fresh, inside its comfort band. The balcony is 9 °C and 80% RH but
outdoor, so it is "ok". Nothing pulses on any layer. HUD empty.

**`thirsty-many`** (soil layer; HUD cap 4):

| Pin | Raw | Thirst | Severity |
|---|---|---|---|
| plant_basil | 0 | 1.000 | danger (a real 0%) |
| plant_monstera | 6 | 0.982 | danger |
| plant_lavender | 2 | 0.960 | danger |
| plant_pothos | 2750 (inverted range) | 0.906 | danger |
| plant_snake | 9 | 0.838 | warn |
| plant_fern | 38 | 0.646 | warn (its happy_min 40 moves warn_above to 0.615) |
| plant_tomato | 40 | 0.397 | ok |
| plant_fiddle | 45 | 0.417 | ok |
| soil_planter | 4 | 0.949 | danger, but a soil pin: not in the HUD |

HUD: basil, monstera, lavender, pothos, then "+2 more" (snake, fern). Pulsing on the soil layer:
living, kitchen, study, balcony at danger; bedroom and bathroom at warn.

**`stale-sensors`**:

| Entity | Situation | Expected |
|---|---|---|
| kitchen temperature | last updated 12 h before now | stale (too old) |
| study temperature | 3.5 h old, default timeout 3 h | stale (too old) |
| bathroom humidity | `"unavailable"` | stale (unavailable) |
| snake plant moisture | `"unknown"` | stale (unknown) |
| bedroom CO2 | absent from the fixture | stale (missing) |
| cherry tomato moisture | 4 h old, pin override 6 h | fresh |
| lavender moisture | exactly 3 h old | fresh (the boundary is not stale) |

Stale pins show as stale and never pulse a room.

**`humid-bathroom`** (humidity layer): bathroom 82% RH (danger, above 75) pulses at danger;
bedroom 66% (warn, above 65) pulses at warn; balcony 92% is outdoor and does not pulse. The
bathroom fern is well watered (thirst 0.154).

**`history-week`, `history-gaps`, `history-single`, `history-watering`**: `all-ok`'s readings
(basil's set to its newest bucket) plus a history for basil (calibrated 0..55; happy band 40 to
90% moisture from the layer's defaults), for the sparkline goldens: a full week drying from 44%
to 31% raw with a daily ripple; only the last three days, with a 5-hour and a 9-hour outage
(the line breaks at both); one completed bucket ("No history yet"); and a dry-down to 14% raw,
below the band, a watering back to 47% four and a half days in, and a second dry-down. They are
written by `flat/readings/make_history_fixtures.py`.

**`plateau-afternoon`** (soil layer; the soil rule's pilot, D-086): `all-ok`'s readings six hours
later (now 15:00 UTC, every reading confirmed five minutes before) and a week of history for
basil in a sunny window: 30 raw (55 %) every night, down to 8 raw (15 %) at 14:00 and back by
18:00; basil reads 9.7 raw (18 %) now. With `soil.rule` `raw` basil is "water soon" (thirst
0.82) and the kitchen pulses; with `plateau` it is judged on last night's 55 %: happy, no pulse,
not in the HUD. Same generator.

**`history-climate-week`, `-gaps`, `-flat`, `-single`**: `all-ok`'s readings plus a history for
the living room's climate pin (temperature and humidity, current readings set to the newest
bucket), for the climate graph goldens: a week of heating cycles (20 to 22.5 °C, humidity moving
the other way); the same with the first two days and two outages missing; 21.0 °C and 50 % all
week; one completed bucket ("No history yet" in both graphs). Same generator.
