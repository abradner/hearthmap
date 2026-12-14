# Repository Map

> Read this before touching anything boundary-sensitive: auth, tenancy, deletion/visibility,
> serialization, background delivery, routing, any external surface. Update it in the same PR as
> any change that moves an edge here. Never leave it describing a stale security boundary — a
> wrong map is worse than no map, because it is trusted.

## What belongs here — and what doesn't

This is a **boundary map, not a directory tree.** Anything an agent can answer with grep/glob in
seconds — where a symbol is defined, which files match a pattern — does *not* belong here: that
content goes stale fastest and helps least. What belongs is the knowledge that lives *between*
files and can't be reconstructed from any one of them:

- **Surfaces** — every distinct way into the system, each with its auth mechanism.
- **Trust boundaries** — for each edge: who is the caller, how is identity established, and what
  happens if they lie.
- **Cross-cutting flows** — the handful of sequences where one action touches many parts, and
  where a change to one part silently breaks an invariant held elsewhere.
- **Risk register** — numbered, stable IDs for known concentrations of risk, so rules, PRs, and
  code comments can cite them.

Start small and grow by incident: three accurate entries beat thirty aspirational ones. When the
map and the code disagree, the code is the truth and the map is the bug — fix it in the same
change that found the disagreement.

Every surface below exists and is tested. The firmware is built and flashed from the owner's
private configuration repository, never from this one (`AGENTS.md` §7).

## Surfaces

| Surface | Path / entry point | Auth mechanism | Notes |
|---|---|---|---|
| Config file -> build | `components/hearthmap/__init__.py` | None: the operator's own file, in their private repo | Validated against the schema before codegen; core's `validate()` runs at boot, and before a flash through `hearthmap-render --check` (D-048). Photo ids are pattern-restricted so they cannot name a path outside `photos/` (R-003) |
| Home Assistant -> device | ESPHome native API state subscriptions in `components/hearthmap` | ESPHome API encryption key, configured in the private device YAML, never here | Readings enter core as `Readings`; non-numeric states become `Unknown`. Values are re-stamped while connected (D-012, R-004). With `theme: auto` one more entity (`theme_entity`, default `sun.sun`) is subscribed; its state only picks the colour set, `above_horizon` light, `below_horizon` dark, anything else no change (D-084) |
| Device -> Home Assistant (history seed) | `components/hearthmap/history_seed.h`, sent from `hearthmap_component.cpp` through the native API | The same API connection, plus the device option "Allow the device to perform Home Assistant actions", which the operator turns on in Home Assistant (off for newly added devices; an older device entry with no stored choice counts as on, HA 2026.11.3 `esphome/const.py`) | One `recorder.get_statistics` per kept series at each connection, with a constant response template, for the config's own moisture, temperature and humidity entity ids only (plants first); the reply is parsed by a strict parser that delivers nothing unless every token is well formed, and seeds only buckets still empty (D-081, R-005). `history_seed: false` compiles it out |
| Touch -> UI state | LVGL events -> `hearthmap::route_touch()` -> `hearthmap::apply()` | Physical access to the panel | Read-only UI in v1: a tap selects a pin (its detail opens beside the map, or over the whole canvas as a takeover, D-083), closes it, or switches a tab, and can change nothing in Home Assistant |
| Device -> Home Assistant (feedback, D-086) | `components/hearthmap/__init__.py` creates the entities; `hearthmap_component.cpp` sets and fires them; the record is `feedback_record.h` | The same API connection; no device option: entity states and events are what every ESPHome device publishes | With `feedback: true`: an event entity (types: the config's plant and soil pin ids) and a text sensor holding a fixed-format record of numbers, the pin id and the rule version (under 255 characters, pinned by `test_cpp.py`). Sent only for a press the owner left standing 5 s (or until they pressed another plant's button, which commits it at once), at most once per plant per 5 minutes while the plant is among the last 16 saved (`kFeedbackRemembered`; past that the oldest is forgotten and can be sent again sooner), and only while Home Assistant is connected ("Not saved" otherwise). The pin ids are the operator's config, so they reach the operator's own Home Assistant only; nothing else leaves |
| Browser editor | `editor/`, static; GitHub Pages deploy is manual (`editor-pages.yml`) | Optional HA long-lived token typed into the page; opened config/photo/zip/calibration files | Token lives only in its password field, is read at fetch time and cleared after a successful fetch (R-002). Opened files are parsed and schema-checked, never executed; zips are unpacked in memory |
| Host renderer CLI | `host/` (`hearthmap-render`) | Local files | Reads config and fixture JSON; writes PNG, or with `--check` only reports `validate()`'s issues |
| Calibration tool | `tools/calibrate/` | HA token supplied at run time | Reads HA history; writes proposed ranges into a config for review |

## Trust boundaries

- **Home Assistant -> panel.** The panel trusts HA's states as measurements. A lying or broken
  HA can make the map show wrong colours but cannot make core crash or misbehave: any
  non-numeric or non-finite state becomes `Unknown` (stale), and timestamps in the future are
  clamped (D-012). The panel sends back the history seed's read-only
  `recorder.get_statistics` request (D-081); a reply it cannot parse seeds nothing, and a reply
  can only fill buckets the panel has not observed itself, never overwrite them. With
  `feedback: true` it also publishes the feedback button's two entities (D-086): states it
  owns, read by Home Assistant, which acts on nothing from them unless the operator adds an
  automation.
- **Panel -> Home Assistant (actions).** The history seed needs the device option "Allow the
  device to perform Home Assistant actions". Home Assistant grants that per device and for every
  action, not per action: with it on, firmware on the panel could call any action. The firmware
  is built from this repo by the operator, so the option widens what a compromised build could
  do, not what this code does (R-005).
- **Config -> codegen and core.** The config is trusted operator input, but it is still parsed
  defensively: schema first, then core's `validate()`. Codegen must never interpolate config
  strings into generated C++ without escaping (display names are arbitrary text).
- **Browser -> Home Assistant (editor).** The operator's own browser talks to their own HA with a
  token they paste in. The editor must never persist the token, include it in an export, or send
  it anywhere but the HA URL the operator typed.
- **This repo -> the world.** Everything here is public. The boundary that matters most is the
  one that keeps real-house data out (`AGENTS.md` §4, R-001).

## Cross-cutting flows

1. **Reading to pixels.** HA state -> component glue -> `Readings` -> `assess()` (freshness, then
   severity against the band; moisture through calibration to thirst) -> `build_view_model()` and
   `heat_samples()` -> `compute_heat_field()` -> colour lookup table -> `ui_lvgl`. Invariant: a
   value that is not Fresh never reaches the heat field or the HUD, and never looks fresh on a
   pin. On the device "Fresh" means "Home Assistant still reports it" (R-004).
2. **Config change.** Editor export -> private repo -> codegen (schema check, static tables, photo
   conversion) -> firmware -> OTA. Invariant: the schema, `config.h`, codegen and the editor agree
   on every field; a field known to one and not another is silently dropped somewhere. Rooms and
   pins travel in the floor plan's own frame all the way to the source; every `ConfigSource`
   (the host's JSON source, the generated tables' `load()`, the device's stepped boot) turns
   them by `canvas.map_rotation` with core's `apply_map_rotation()` once `validate()` accepts
   them, and nothing after that point knows a rotation exists (D-080). The editor draws the same
   turn itself, in TypeScript, for display and drag only; it never writes turned coordinates.
3. **History.** Once a minute, while Home Assistant is connected, the device observes each
   kept series (plants' moisture as 1 - thirst; climate pins' temperature and humidity as read;
   Fresh only) into a byte-per-bucket ring in PSRAM (core's `observe_history()`); at each API
   connection it asks Home Assistant's recorder for the past week of hourly means, plants first,
   and seeds the empty buckets (`seed_history()`); `build_view_model()` reduces the open pin's
   rings to the graphs' columns. Invariant: a gap stays a gap; seeded data never overwrites
   observed data, and a stale reading is never observed (D-081).
4. **Tap.** LVGL event -> `UiEvent` -> `apply()` -> `UiState` -> `build_view_model()` -> diffed
   redraw, in the same device `loop()` call as the tap, whatever the heat image is doing (D-047).
   Invariant: `UiState` is the only UI state; nothing in `ui_lvgl` remembers anything core would
   need to know. The embedder's `SourceStatus` (offline, re-stamped, heat image behind) is
   plumbing state, not UI state, and core never sees it (D-046).

4. **Pulse frame to the panel (D-058, D-082, D-085).** Worker task: composes a ring piece's or
   outline cell's frame set -> main loop: adopts it (`PulseLayer::finish_job()`), LVGL's pulse
   timer lists its pieces due -> `Screen::show_due_frames()`: a piece not yet admitted is checked once
   (`present_check()`) and admitted to the `PresentTable` -> presenter task: `FramePlayer::tick()`
   picks each admitted piece's frame from the clock and pushes it (`DisplayPresenter`,
   `draw_pixels_at`). Three tasks share one display bus and the table. Invariants: one writer
   on the bus at a time (the `BusLock`: every table write, every push, and LVGL's flush between
   `FLUSH_START` and `FLUSH_FINISH`); a piece is revoked before anything about it moves or its
   frames are freed, and by any LVGL invalidation touching it; the player re-checks the table's
   generation under the lock before each push. A piece an open detail panel reaches is frozen
   instead of admitted (out of the table, its descriptor held on the frame the panel shows) until
   it closes or anything changes over it (D-082, "Covered pieces"), and with it every piece of
   every shown ring whose tile holds it, and so on through the pieces those rings share, all on
   one moment (`PulseLayer::freeze_group()`, D-085: a ring is still or animated whole, so the
   slots are not independent: admitting or thawing one must respect its group); a frozen piece's frames are
   freed only after the same revocation thaws it. Since D-083 no detail reaches the map in normal
   operation (the sidebar lies beside it; a takeover hides it): the rule is a safety net. While
   a takeover is open the table is emptied, the pulse layer suspended and nothing is pushed;
   closing resumes it at the clock's frame. Anything new that draws to the display outside
   LVGL's flush (a second presenter, a display lambda) must take the same lock (R-006).

## Risk register

| ID | Risk | Where it lives | Mitigation / status |
|---|---|---|---|
| R-001 | Real-house data (floor plan, entity ids, photos, hostnames, tokens) committed to this public repo or written into a PR, issue or commit message | Every PR | `AGENTS.md` §4 rule; fictional `sensor.example_*` example; `.gitignore` guards `private/` and `*.private.json` (a guard, not a guarantee). Pre-push grep is manual. GitHub secret scanning and push protection are enabled on the repo (checked 2026-11-20); they catch credential formats GitHub knows, not house data such as entity ids or a floor plan |
| R-002 | The editor persists or leaks an HA token | `editor/` (PR 6) | Token never enters the store, autosave, config or messages (`editor/src/lib/haClient.ts`). Enforced by `editor/test/haClient.test.ts` (a planted token is absent from errors, console, localStorage and the export) and the e2e smoke test (absent from localStorage, the status line and the browser console after a failed fetch) |
| R-003 | A photo id or other config string reaches a file path or generated code unescaped | `components/hearthmap` | Schema restricts photo ids to `^[a-z0-9][a-z0-9_-]{0,47}$` and ids to `^[a-z][a-z0-9_]{0,47}$`, and the build-time checker enforces the same patterns. Codegen escapes every config string it writes into C++ (`hearthmap_codegen.py`); enforced by `components/hearthmap/tests/test_codegen.py` (string escapes, a lone surrogate in a name refused, the config file name never reaching a comment, escaped member paths) and `test_cpp.py` (names with an embedded NUL survive generation and compile) |
| R-004 | Stale or missing data shown as current | `core` severity and view model; the device's re-stamping | Freshness is assessed before severity, and stale never feeds the heat field or HUD (D-005, D-009, D-012), enforced by `core/tests/severity_test.cpp` and `core/tests/view_model_test.cpp` (stale bindings have no pin value, never pulse a room, never enter the HUD or the heat samples). **Gap on the device (D-046):** values are re-stamped while Home Assistant is connected, so `stale_after_s` applies only while disconnected, and a probe that stops reporting without Home Assistant marking it `unavailable` looks fresh (issue 11). What the screen claims is kept honest instead: no "seen" time is shown for re-stamped values, and "Offline" is shown while disconnected (`ui_lvgl/tests/screen_test.cpp`) |
| R-005 | Turning on "Allow the device to perform Home Assistant actions" for the history seed lets the panel's firmware call any Home Assistant action, not only `recorder.get_statistics` | The operator's Home Assistant device options; `components/hearthmap/history_seed.h` | The code sends one constant action name with the config's own moisture, temperature and humidity entity ids and a constant template (`test_cpp.py` pins every field of the request `build_seed_request()` makes, and renders the template as Home Assistant renders it). The option is off for newly added devices, and the panel works without it: no history is read, each ring fills from live readings, and one warning per connection says why (`components/hearthmap/README.md`, "History"). `history_seed: false` compiles the request out. Accepted risk, stated, not enforced: Home Assistant offers no per-action grant |
| R-006 | Two writers on the display bus at once, or a push from a frame set already freed: torn or wrong pixels, or a read of freed memory, on the panel only | `components/hearthmap/presenter_task.*`, `ui_lvgl` `frame_player.*`, `PulseLayer::unpublish()` (D-082) | One `BusLock` around every table write, push and LVGL flush; revocation before every move or free; the player's generation re-check before each push. Enforced on the host by `ui_lvgl/tests/frame_player_test.cpp` (a real second thread, poisoned old sets, ThreadSanitizer in CI) and `host/tests/present_table_test.cpp` (the panel equals LVGL's render, through a tap's overlay, and at every step while a card is open over pulsing pieces and as it closes: every piece the overlay's tree reaches is frozen, never pushed and its descriptor held, `reaches_into()` in `present.h`, and thawed when it closes or anything changes over it; LVGL's own renders revoke admitted pieces only). The lock covers LVGL's flushes and the player's pushes only: the display's own `update()` (timer, `component.update`, `component.resume` with an interval, LVGL's `update_when_display_idle`), its lambda, `fill()`/`clear()`, the test card and LVGL's paused snow bypass it, so the build turns the presenter task off when it finds any of them (`display_writers_outside_lvgl()`), and the player stops while LVGL is paused, from the first `loop()` pass that sees the pause (`present_gate.h`; it is polled once a pass). Not covered: a lambda that pauses LVGL with snow or calls the display's `update()` (the build reads YAML keys only, and the gate cannot stop a push in flight): no other display writers, including from lambdas, with the presenter task on. Ran on the panel 2026-12-03 (D-082) |
