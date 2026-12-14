# components/hearthmap/

The ESPHome external component that puts hearthmap on a panel. Verified against ESPHome
**2026.11.0** (source at that tag) with its bundled LVGL 9.6.0 and the native ESP-IDF toolchain.

```yaml
external_components:
  - source: github://abradner/hearthmap@<tag>   # or: {type: local, path: <checkout>/components}
    components: [hearthmap]

time:
  - platform: homeassistant
    id: ha_time

lvgl:
  # ...displays, touchscreens, rotation...
  widgets: []          # hearthmap draws the active screen itself

hearthmap:
  config: hearthmap.json   # schema-valid config (schema/hearthmap.schema.json)
  photos: photos           # <photo id>.png for each plant pin that names a photo
  time_id: ha_time
  # lvgl_id: ...            only needed with more than one lvgl instance
  # refresh_interval: 30s   re-judge freshness and redraw even when nothing changed (1s..10min)
  # min_redraw_interval: 500ms  coalesce bursts of state updates (50ms..10s)
  # heat_refresh_interval: 15s  how often changed readings may rebuild the heat image (1s..10min)
  # touchscreen_id: ...     the touchscreen, so the perf log can time touches (optional)
  # blitter: software       or ppa: large fills, blends and copies on the ESP32-P4's PPA (D-057)
  # present: false          true (with display_id): animated tiles skip LVGL's refresh (D-058)
  # display_id: ...         the display LVGL draws to (needed by present)
  # sprite_memory_share: 75 pulse sprites' percent of PSRAM spare past reserve and bake (50..90, D-082)
  # presenter_task: true    with present: frames pushed by a task on the other core (D-082);
  #                         no other display writers then, including from lambdas
  # internal_ram_floor: 64kB  below it: a warning, and pulse sprite builds pause (0: off, D-064)
  # diagnostics: false      true: a 10 s hosted Wi-Fi link report on the UART (D-063)
  # pulse_sprites: animated still or off: bisecting aids for the Wi-Fi link fault (D-063)
  # history_seed: true      false: never ask Home Assistant for plants' past week (D-081)
  # theme: dark             light, or auto: light while theme_entity is above the horizon (D-084)
  # theme_entity: sun.sun   with auto: the entity followed (states above_horizon / below_horizon)
  # feedback: false         true: the soil-rule pilot's feedback button, recorded through an
  #                         event and a text sensor this creates (D-086)
  # feedback_event: {...}   with feedback: overrides for the event (name, icon, id...)
  # feedback_detail: {...}  with feedback: overrides for the text sensor
```

A full example device is `examples/flat/esphome/flat-panel.yaml`.

## What happens at build time

`hearthmap_codegen.py` (pure Python, tested in `tests/`):

1. **Schema check** while ESPHome validates the YAML, so `esphome config` already fails on a bad
   config. ESPHome's image has no `jsonschema`, so the component carries a small checker for
   exactly the keywords `schema/hearthmap.schema.json` uses; it raises on any keyword it does not
   implement instead of skipping it, and its tests run every negative control of
   `schema/test_schema.py` through it and compare its verdicts with `jsonschema`'s.
2. **Photos**: every photo id a pin names must exist as `<photos>/<id>.png`, or the build fails
   (the editor exports the folder with the config, so a missing file is a broken export). Each is
   centre-cropped, flattened onto the plant disc colour, resized to **128 x 128** (the detail's
   disc in a wide takeover; the sidebar's 96 px disc is cut from it on the panel, once per photo,
   D-083), 52 x 52 (HUD card) and 44 x 44 (pin), each stored as RGB565 little-endian
   (`LV_COLOR_FORMAT_RGB565`), about 41 KiB per photo in flash. The panel's LVGL cannot scale
   RGB565 images (D-039), so ui_lvgl takes each size through `ImageProvider::plant_photo_sized()`
   and draws it unscaled. Plant pins with no photo id get ui_lvgl's own placeholder leaf.
3. **Tables**: C++ that builds a `hearthmap::Config` (`hearthmap_gen::GeneratedConfigSource`,
   core's `ConfigSource` seam). Scalar defaults come from the schema's `default` keywords and an
   omitted `map_area` is the whole canvas (D-023); band defaults are left to core's
   `default_band()`, so neither set of numbers is copied here (D-007). `LayerConfig::present`
   gets a bit for exactly the band fields the JSON wrote, `null` included (D-011). Bindings are
   emitted in `Role` order whatever the JSON key order (D-019). `canvas.map_rotation` is
   emitted as written (default `0` from the schema) and rooms and pins stay in the plan's frame:
   core's `validate()` checks the value at boot and `apply_map_rotation()` turns the map once,
   at the end of the boot's validate stage (D-080). Nothing here turns a coordinate, so moving
   the panel is a one-field change and a rebuild.
4. **Library copy** (below).

**Before every flash, run the check** (D-048). The build checks the schema only, so a config
that the editor and the build accept can still be refused at boot by core's `validate()`, which
first runs on the panel. Build the host tools once and check the exact file the firmware will
compile:

```sh
cmake -S . -B build -DHEARTHMAP_BUILD_UI=ON && cmake --build build --target hearthmap-render
build/host/hearthmap-render --check --config <path to hearthmap.json>
```

It loads the config through the host's JSON source and core's `validate()`, prints every issue
with its JSON path, and exits non-zero on any error ("refused: the panel would not draw this
config"); "ok: no errors, N warnings" means the panel will accept it.

**Semantic rules are not re-implemented in Python** (D-017). The firmware runs core's
`validate()` at boot; on any Error it draws the first issues on screen, logs every issue with its
JSON-pointer path, sets the component's error status and renders nothing else. `tests/test_cpp.py`
links the generated tables with core's real `validate()` on the host, so a semantically broken
config is proven to be refused, and the example proven to load.

## At run time

- One Home Assistant state subscription per distinct bound entity (plus one for its
  `unit_of_measurement` attribute), straight from the generated table: no per-entity YAML.
  `predicted_dry_at` bindings are not subscribed (core ignores that role in v1).
- States go through `readings_ingest.h`: `unavailable` and `unknown` map to their reading states,
  a finite decimal number to a value, anything else to Unknown.
- **Ruling R8** (D-012): while the API connection with a state subscription is up, every reading
  holding a value is re-stamped to now on each view rebuild; when it drops, re-stamping stops and
  readings age into TooOld honestly. Two consequences (D-046):
  - **`stale_after_s` applies only while Home Assistant is disconnected.** While connected every
    value is "confirmed" each rebuild, so it never ages. A probe that dies without Home Assistant
    marking it `unavailable` keeps its last value and looks fresh (issue 11).
  - The detail shows **no "seen N min ago"** while connected (it would always read "just
    now"), only the room. While disconnected it shows the honest time since the last confirmation.
- **Offline**: while that connection is down, the top bar shows "Offline" in the warn colour in
  place of the house summary; it clears on reconnect. A change of connection state redraws at
  once. ESPHome reports "a client with a state subscription", not "Home Assistant" in
  particular, so a second native-API client subscribed to states hides a Home Assistant
  disconnect (D-046, known limit).
- **Theme** (D-084): `theme: auto` subscribes to `theme_entity` (`sun.sun` unless named) like
  any other state and shows the light theme while it reads `above_horizon`, the dark one while
  `below_horizon`. Until it first answers (every boot, and while Home Assistant has not connected)
  the panel is dark; `unavailable`, `unknown` and any other state keep the theme it has; a reboot
  forgets it (kept in RAM, never written to flash). An answer that comes while the panel is still
  booting is taken before the screen is built, so the screen is built once, in that theme. A
  change once the screen is up rebuilds it on the main loop:
  pulse frames stop being pushed, the heat rebuild and the sprite job are taken back from the
  worker, the screen is destroyed and built again in the new colours, then shows what it shows at
  boot (background and widgets at once, the heat image once the shown layer is redrawn, pulses as
  their sprites are built) for about the time boot takes for those. The layer, an open detail,
  readings and history are kept. Logged as `theme: light (sun.sun); Screen rebuilt in N ms`.
  Rebuilds come at most once per 10 s: an entity that flaps is followed to the theme it wants
  when the 10 s have passed.
  For the owner's panel:

  ```yaml
  hearthmap:
    theme: auto          # follows sun.sun
  ```
- **Soil rule** (D-086): with the config's `soil.rule: plateau` each plant and soil pin is judged
  on the higher of its reading and last night's plateau (03:00 to 06:30 in the panel's time zone,
  taken from the `time_id` source's zone for each night, so a daylight-saving night gets its own
  offset). Nothing is judged on a plateau until the clock is valid. After a boot, until a pot's
  history has arrived from Home Assistant (its seed reply, the end of the first seeding round, or
  3 minutes after the API connects, whichever is first), its live reading alone does not call it
  dry: the detail shows the reading with "history loading", and the HUD and the room's pulse
  leave it out (D-086).
- **Feedback button** (D-086): `feedback: true` puts a "Wrong?" button on plant and soil details
  and creates two entities, no Home Assistant configuration needed: an event, "Plant feedback",
  whose event types are the plant and soil pins' ids (from the config, at build time; ESPHome's
  API indexes them in a byte with 255 meaning none, so at most 255), and a text sensor, "Plant
  feedback detail". A press shows "Noted, undo" for 5 s (a second tap undoes it; a press on
  another plant's button ends the 5 s at once); then, if Home Assistant is
  connected, the text sensor is set to the record of what the panel showed at the press
  (`feedback_record.h`: pin, press number, local time, boot id, rule version, verdict, E, live,
  plateau, thresholds, watered today; under 255 characters) and the event fires with the pin's id,
  and the button says "Saved". The press number counts presses that reached "Noted" since boot:
  a press that sends nothing keeps its number (undone, Home Assistant disconnected when the 5 s
  ended, or its record could not be formed); the undo tap and a debounced press use none, so a
  gap in `seq` is not always an undo;
  otherwise it says "Not saved" and nothing is sent. A second saved press for the same plant
  within 5 minutes is not sent again (the debounce remembers the last 16 plants saved; past that,
  the oldest is forgotten and could be sent again sooner). The event is the button's product event: one per press
  recorded, no other logging of it beyond `feedback recorded (<pin id>)` at INFO. Home Assistant
  usually receives the event about 100 ms before the text sensor's record (ESPHome's API sends
  events at once and states in its next batch): pair an event with the same pin's record that
  arrives within a few seconds of it; the press number makes every record a new state.
  For the owner's panel:

  ```yaml
  hearthmap:
    feedback: true
  ```
- **Time**: until the `time_id` source is valid the screen says "Waiting for time" and nothing is
  judged, rather than marking every sensor stale.
- **Nothing blocks** (D-038). `setup()` only subscribes, takes over LVGL's log output (to count
  warnings) and shows "Starting". All heavy work is `PanelPipeline`'s (`panel_pipeline.h`, pure
  C++, host-tested), run from `loop()` in slices of about 20 ms of small steps; then `loop()`
  returns so the watchdog, Wi-Fi, the API and LVGL run:
  - boot: build (the generated tables, one room or pin per step), validate (core's
    `ConfigValidator`, one room or pin per step), prepare (one colour table per step, then the
    room scanner), mask rows and rasterizer rows (4 per step), then the `Screen`. Each stage logs
    `boot: <stage> started (N units)` and `boot: <stage> done in N ms over K loop slices (longest
    step X ms)` at INFO, then `boot: complete in N ms`;
  - view (D-047): on a state change (at most every `min_redraw_interval`), at least every
    `refresh_interval`, on a change of connection state, and in the same `loop()` call as a
    touch: core's view model and the screen update, a few milliseconds. Pins, values, the HUD,
    the tabs and the detail always show the latest readings and the latest tap, even while a
    heat image is being rebuilt;
  - heat image (D-047): rebuilt in the rest of each slice, one heat-field row per step, then
    eight image rows per step into a back buffer, swapped in whole when complete. A rebuild
    starts at once for the first image and for a layer change (restarting one in flight for
    another layer); for changed readings on the same layer at most once per
    `heat_refresh_interval`, so chatty sensors cannot keep the pipeline busy; for unchanged
    readings never. Until a layer change's image lands (about a second on the panel) the map's
    heat image is **hidden** (background under walls, labels and pins), so one layer's colours
    never show under another's tab, and then revealed a strip at a time (D-052). Otherwise a new image is repainted in 48-row bands, one per
    `loop()` call at most every 25 ms, instead of one long LVGL refresh. The first image logs its
    time at INFO; later ones log at DEBUG with the running count of LVGL warnings and errors.
- LVGL's image cache is off in ESPHome's build (`LV_CACHE_DEF_SIZE` 0), so pointing the heat
  image descriptor at the other buffer is enough for LVGL to draw the new pixels.

## History (the detail's graphs, D-081)

Each plant and soil pin keeps 7 days of moisture, and each temperature or humidity pin 7 days of
temperature and of humidity (where it binds them), in 30-minute buckets (core's `history.h`), one
two bytes a bucket, all in one PSRAM block (674 B a series: 31,004 B for 46). The pin's detail draws
them as graphs: a plant's moisture over its happy band; a climate pin's quantity for the layer
being looked at, large, and its other quantity small below. Two sources fill them:

- **Live**: once a minute, while Home Assistant is connected, the component observes every
  series' current reading, if it is fresh, so a bucket holds the mean of those once-a-minute
  samples (close to the time-weighted mean; Home Assistant's hourly means, which seed the
  buckets, approximate it). While Home Assistant is away the buckets stay empty (a last value
  still inside its `stale_after` would otherwise be recorded as a flat line), for the next
  connection's seed to fill. This holds only when Home Assistant is the panel's one native-API
  client subscribed to states: with another such client connected, an outage is not seen and is
  recorded flat (D-046, D-081). A series needs two completed buckets (about an hour) before its graph appears; until then
  the detail says "No history yet".
- **Seeded from Home Assistant** (`history_seed: true`, the default): 15 s after each API
  connection the panel asks Home Assistant's recorder, one series at a time (every plant first,
  then the climate pins), for the past week of hourly means (`recorder.get_statistics`, with a response template that shrinks the answer to a
  few KiB whatever the panel's clock says, `history_seed.h`), and fills only the buckets it has
  not observed itself. No round starts before the clock is valid. So the
  sparkline is full right after a flash or a power cut, and a reconnect fills the gap an outage
  left. 46 series take about 30 to 40 s per connection (an estimate: one round trip plus 250 ms
  each, after the 15 s delay).

**The seed needs a Home Assistant setting.** In Home Assistant, open the ESPHome integration,
choose the panel's device, open its options (Configure) and turn on **"Allow the device to perform
Home Assistant actions."** It is off for newly added devices. Without it Home Assistant does
not run the request and sends no reply (it raises a repair issue on its own side), the panel logs one warning per connection
(`history: no reply from Home Assistant to recorder.get_statistics ...`), stops asking until the
next connection, and each series fills from live readings only: empty after every
reflash, full after a week. Nothing else changes.

Know what the setting grants: Home Assistant allows a device every action or none, so with it on
the panel's firmware could call any action, not just this one (`docs/repo-map.md`, R-005). The
code sends only `recorder.get_statistics` for the config's own moisture, temperature and humidity
entities. If that
trade is not wanted, leave the setting off, or set `history_seed: false` to compile the request
out altogether.

Statistics exist only for sensors with a `state_class` (Home Assistant's long-term statistics); an
entity with none, or one the recorder does not know, gets an empty answer: one INFO line
(`history: Home Assistant has no statistics for ...`), it fills from live readings, and the round
goes on to the next entity. A refused or unreadable reply leaves that series unseeded with one
warning; each request waits at most 20 s, and only a request with no reply at all ends the round.
The round's result is logged at INFO (`history: asked Home Assistant for N series in S s: ...`).

## How core and ui_lvgl reach the firmware

ESPHome copies only the top-level files of a component directory into the build, and
`core/` and `ui_lvgl/` sit outside it. **Mechanism chosen: a build-time copy by the component's
Python.** For both a `github://` source (ESPHome clones the whole repository, depth 1, into its
data directory: `esphome/git.py`) and a local path, the rest of the checkout sits next to the
component, so `to_code` copies each library's `include/` tree to the root of the build's `src/`
(ESPHome's generated `src/CMakeLists.txt` globs `src/**` recursively and has `.` on the include
path: `esphome/build_gen/espidf.py`) and its `src/` tree to `src/hearthmap_lib/<lib>/`, together
with the generated files in `src/hearthmap_gen/`. Files are written only when changed, and stale
files in those directories are removed. Core's sources also get `-ffp-contract=off`, as on the
host, through `esp32.add_src_cmake`.

Properties: the library is pinned by the same ref as the component (one `@<tag>`, no second ref
to drift); no network access beyond ESPHome's own clone; a local path builds the working tree as
it is.

Rejected:

- **`add_idf_component(name=..., repo=..., ref=..., path=...)`** (`esphome/components/esp32/__init__.py`):
  the IDF component manager would fetch the repository a second time (network the build does not
  otherwise need), at a ref the component cannot know from its own source, so a local-path build
  would still compile the remote library; and core's `CMakeLists.txt` is a plain host build, not
  an IDF component, so it would need a second build description to keep in step.
  `add_idf_component(path=<checkout>)` avoids the fetch but still needs that IDF-specific
  `CMakeLists.txt` in `core/` and `ui_lvgl/`, which are not this PR's files.
- **`cg.add_library` with a git URL**: a PlatformIO library, which on the ESP-IDF toolchain is
  converted through PlatformIO's resolver; same second fetch and ref problem.
- **A vendored copy in `components/hearthmap/` with a CI check that it matches**: two copies of
  core in one repository, kept equal by a check rather than by construction.

Known limit: if `hearthmap:` is removed from a device's YAML, the copied directories stay in that
device's build tree until `esphome clean`.

## UI layer

The glue drives ui_lvgl's public API directly (`ui_lvgl/include/hearthmap/ui/`), composed the
same way as the host renderer (`host/src/app.cpp`): a `Screen` on the LVGL instance's active
screen with the built-in Montserrat fonts (the component declares the seven sizes and the
`label`, `line`, `image` and `arc` widgets to ESPHome's LVGL, which compiles only what a build
declares), a `HeatRasterizer` writing into a heat image buffer the glue allocates in PSRAM,
`colour_cells()` through core's `ColourLut` with the spec palette, the component as the
`EventSink` (events are queued and applied with core's `apply()` in `loop()`, as `ports.h`
asks) and the generated photos as the `ImageProvider`. The heat image is redrawn only when the
active layer or the heat samples changed (D-047). The glue tells the `Screen` what the view model
does not carry through `hm::ui::SourceStatus`: offline, re-stamped timestamps, and a heat image
behind the active layer (D-046). The top bar's house summary is core's `ViewModel::summary`
worded by ui_lvgl's `summary_text()`, the same path as the host (D-049).

## Memory and cost (example config, 1280 x 800, measured from the build and the headers)

| Item | Size | Where |
|---|---|---|
| Heat image, map area 864 x 720 RGB565: one buffer per enabled layer plus one to draw into, while 6 MiB of PSRAM stays free (D-055); at least two | up to 5 x 1,244,160 B | PSRAM (memory port, D-064) |
| Map bake (walls and labels, 3 B per map pixel, D-055) | about 1,870,000 B | PSRAM (memory port) |
| Pulse sprites (D-053): every frame, capture and table of every pulse, within `sprite_memory_share` percent (default 75, 50..90) of the PSRAM left past a 6 MiB reserve and the bake, at least 256 KiB (logged as `boot: N KiB for pulse sprites (P% of ...)`) | as used | PSRAM (memory port) |
| `HeatRasterizer` working set (per-pixel room index + tables) | about 643,000 B | PSRAM (memory port) |
| History samples (D-081): 674 B per series (337 two-byte buckets; each plant's moisture, each climate pin's temperature and humidity), one block | 31,004 B for 46 series | PSRAM only (`psram_memory()`, whatever `ui_storage` says) |
| History bookkeeping: one 80 B record per series, the two graphs' columns (`Screen::history_columns()`: 312 in the sidebar, 336 in a takeover; 2 x 624 B or 2 x 672 B), 12 B per seed target | about 6.2 KiB for 46 series, once at boot | internal (core's containers, D-064) |
| Detail graph images (D-083), RGB565, sized for the tallest shape: sidebar 328 x 392 and 328 x 128; wide takeover 744 wide, as tall as the canvas leaves | sidebar 257,152 B + 83,968 B, when first shown | PSRAM (memory port) |
| Detail disc photo cut round from the 128 px photo at the disc's size (the sidebar's 96 px; a wide takeover's 128 px, a compact one's 72 px), once per distinct photo opened (plants sharing a photo share it) | 18,432 B each in the sidebar (32,768 B or 10,368 B in a takeover) | PSRAM (memory port) |
| Presenter rotation buffer (`present: true` only, D-058) | 32,768 B | internal, DMA-capable, on purpose |
| Presenter task stack (`present: true` on two cores, D-082) | 8,192 B | internal, taken only above the RAM floor plus margin |
| Present table and the player's copy of it (`present: true`, D-082): a few dozen bytes per tile piece | about 20 KiB at 30 pulsing pins | PSRAM (memory port) |
| esp-hosted SDIO packet pool, with `esp32_hosted` over SDIO (D-065) | 47,616 B | internal, DMA-capable, reserved when the link starts |
| Photos: 5 photos x (128, 52, 44 px) RGB565 | 210,240 B | flash (rodata) |
| `HeatField` x 2 (48 x 40 x 8 B), `RoomMask`, 4 colour tables (core's own vectors) | about 37,000 B | heap (PSRAM above 16 KiB per block, D-037) |
| LVGL draw buffer at the default `buffer_size: 100%` | 2,048,000 B | PSRAM (ESPHome's lvgl) |
| Software rotation buffer (800 x 1280 panel shown landscape) | up to 2,048,000 B | ESPHome's lvgl / display driver |

The board has 32 MiB of PSRAM, so the total (about 6 MiB) fits with room to spare; internal RAM
use after the build was 15.6 % of 576 KiB (static only: the heap is not measured until it runs).

## Cost

History: the first hardware run boot-looped on the task watchdog (a per-pixel
`point_in_polygon()` loop inside `setup()`); the second booted, with a 216 ms load step and a
645 ms LVGL repaint (D-038). `tests/test_cpp.py` drives the device's pipeline on the host (-O2,
best of three boots) on fictional configs and checks, per stage, that the mean step scaled by
the device's measured slowdown stays under 50 ms, and caps any single step:

| Fictional config | Boot, host | Mean boot step (worst stage) | Frame, host |
|---|---|---|---|
| Panel-sized: 18 rooms, 22 pins, 131 x 105 grid, 920 x 736 map | 1.3 ms | 5 us (raster) | about 15 ms |
| Schema maximum, 64 comb rooms of 64 vertices, 256 pins, 256 x 256 grid, 1280 x 800 map | 20 ms | 60-70 us (mask) | about 35 ms |
| Schema maximum, all 256 pins in one room | 20 ms | 60 us (mask) | about 60 ms |

Measured on the panel (ESP32-P4 rev v1.3 at 360 MHz, 2d81b5a, a private config of the
panel-sized shape: 18 rooms, 22 pins, 75 entities, a 920 x 736 map). These numbers cover that
commit and the next one measured, c9282ff (the last component commit before the follow-up
review), which booted in 1.02 s, drew its first frame in 1.4 s and then steady frames of 16 to
23 ms, with no LVGL warnings and Home Assistant connected. The separate view and heat paths
(D-047) and the SourceStatus wiring (D-046) came after and have been compiled for the panel but
not measured on it:

| Boot stage | Wall time | Longest single step |
|---|---|---|
| build | 451 ms over 1 slice (mostly waiting for the next `loop()` call) | 0.25 ms |
| validate | 6 ms | 0.68 ms |
| prepare (colour tables, scanner) | 10 ms | 2.5 ms |
| mask | 70 ms | 13.0 ms |
| raster | 238 ms over 6 slices | 0.84 ms |
| screen (two 1,354,240 B heat buffers; rasterizer 710,747 B) | 233 ms, one call | - |
| boot complete | 1,011 ms | - |

Frames: first frame 1,446 ms, a frame with a new heat image 1,100 ms (both spread over many
slices), steady frames 15-21 ms. `LVGL warnings 0, errors 0` throughout. ESPHome still warns
once each at boot for the screen build (hearthmap, 249 ms) and two LVGL refreshes (224 ms and
139 ms).


## Accelerations (all optional, off by default)

Measured on the panel with `tools/bench` (its README has every number):

- **Not recommended with Wi-Fi: `lvgl: buffer_size: 12%`**, a 256,000 B draw buffer that ESPHome
  tries in internal RAM first. On the bench (no network) partial repaints were 1.3-2x faster than
  with the default 2 MB PSRAM buffer; on the panel with Wi-Fi it broke the hosted co-processor
  link, which needs that internal RAM. The example leaves it unset (D-059).
- **`blitter: ppa`**: `hm::ui::Blitter` on the PPA (`ppa_blitter.h`), used above per-operation
  sizes where it wins: fills 6x and translucent blends 7x faster than the CPU on large areas,
  large copies 2x; smaller calls, flash sources and unaligned buffers stay in software. Any other
  target, or a refused driver, gets `SoftwareBlitter` (`blitter_select.h`, D-057).
- **`present: true`** with `display_id`: `presenter()` returns a `DisplayPresenter`
  (`display_presenter.h`): an animated tile shown with `hm::ui::show_tile_frame()` is rotated on
  the CPU and handed to the display, 0.17 ms for 64 x 64 against about 1 ms for an LVGL refresh,
  whenever `present_check()` allows; otherwise the tile is invalidated as before (D-058). Every
  pulse frame goes this way when it is on: ring tiles and the outline grid's cells (D-053).
  Since D-082 a tile piece is checked once and admitted to a present table; a frame player then
  pushes each admitted piece's frame chosen from the clock (neighbours that change together in
  one push of up to 128 x 128), from a task on the other core (`presenter_task: true`, the
  default) or from `loop()` (`false`, or a single-core chip). Any LVGL invalidation touching a
  piece revokes it, and LVGL's flushes and the player share one lock on the display bus. That lock
  covers LVGL's flushes only: if the build finds anything else drawing to that display from the
  main loop (`lvgl.pause` with `show_snow`, an `update_interval` other than `never`, a
  `component.update` on it, a `component.resume` on it with an interval, `lvgl:
  update_when_display_idle`), it turns `presenter_task` off with a warning. Once the component's
  next `loop()` sees LVGL paused it revokes every piece, and nothing is pushed again until LVGL
  resumes; between the pause and that pass (and for a push already in flight then) the presenter
  task can still push (D-082). The build reads YAML keys only: with the presenter task on, nothing else may
  draw to that display, including from lambdas (no lambda that pauses LVGL with snow or calls the
  display's `update()`); otherwise set `presenter_task: false`.
- Not used, with reasons: LVGL's own PPA draw unit and ESP-IDF 6 (D-060), PIE SIMD (D-057).

`dump_config` logs `hearthmap blitter: <kind>, present: <state>, stall monitor: <state>`.

## Internal RAM and the Wi-Fi link

On the ESP32-P4 the hosted Wi-Fi driver (`esp32_hosted`) takes a DMA-capable frame from internal
RAM for every packet (ESP-IDF 5.5.6 registers the P4's PSRAM without `MALLOC_CAP_DMA`). When internal RAM ran out under the pulse sprites'
many small buffers the link died with nothing in the log (D-063). So:

- **The memory port** (D-064): everything ui_lvgl sizes by pixels, cells or pulses, and the
  heat images, comes from PSRAM through `hearthmap/ui/memory.h`, installed first thing in
  `setup()` (`psram_memory.h`). A request PSRAM cannot meet is refused, never moved to internal
  RAM: a sprite then stops animating (counted), the bake leaves walls and labels as objects.
- **The internal-RAM floor** (`internal_ram_floor`, default 64 kB, D-064): checked once a second.
  Below it a warning goes to the log at once and then at most once a minute:

  ```
  internal RAM low: <K> KiB free, floor <K> KiB (was <K> KiB), lowest <K> KiB, largest DMA-capable block <K> KiB; failed allocations <n>, DMA <n> (last <B> B, caps 0x<caps>); hearthmap holds <K> KiB in PSRAM (<n> refused) and captured <n> sprites since; pulse sprite builds paused (D-064)
  ```

  and pulse sprite builds pause (pulses already built keep playing; animation degrades, the
  network does not) until free RAM is back above the floor plus a quarter of it. `0` turns the
  guard off. The boot log has the same figures, and every perf window adds a second line,
  `perf mem: internal <K> KiB (lowest <K> KiB), largest DMA block <K> KiB|not probed | ui in
  psram <K> KiB, refused <n> | sprite builds on|paused | heap probe max <us> us | psram free <K>
  KiB (lowest <K> KiB)`. The last two are PSRAM's own counters (everything in it, LVGL and
  ESPHome included, not only hearthmap's port): the headroom a larger sprite budget would use.
- **Counters, not walks** (`heap_probe`, D-067): the once-a-second check reads free and
  lowest-free (per-heap counters, no lock). A largest-free-block figure means walking the heap
  with interrupts off, which can make the panel's frame DMA miss its restart and flash the
  screen blue, so the check and the warning say "not probed" for it. `heap_probe: walk` brings
  the walks back (to reproduce the flash), `off` stops the check (the floor is then blind).
  `heap probe max` is the longest heap read in the window.
- **DSI underruns are not counted** (D-067): a frame the panel could not fetch in time shows
  uniform blue, and ESP-IDF 5.5.6 reports it only with an `esp_rom_printf` line ("underrun
  happens") on ESP-IDF's primary console, never in ESPHome's log. ESPHome makes that console
  USB-Serial-JTAG when `logger: hardware_uart` is USB_SERIAL_JTAG (the ESP32-P4's default) and
  otherwise leaves ESP-IDF's default, UART0. Watch that port to see them.
- **A worker on the other core** (`worker`, D-069, default `true`): heat rebuilds and pulse
  sprite frames run on a FreeRTOS task (`hm_worker`, 16 KiB of internal RAM for its stack, the
  one internal allocation it makes, taken only if free internal RAM stays above
  `internal_ram_floor` plus its margin afterwards) pinned to the core the main loop does not
  use; `loop()` only hands work over and adopts it, and still captures sprite backgrounds itself
  (they render through LVGL). `worker: false` runs the same jobs inline in `loop()` slices: it
  bisects the threading only, not this release's other changes (kept sets, tile pieces, the jobs'
  steps), which run the same way with or without it. A single-core chip, a stack the floor
  cannot afford, or a task FreeRTOS cannot create also run inline (`dump_config` says which, and
  the boot log says why). Every perf window adds a third line, `perf work: worker core <n>|inline, busy
  <ms> ms (<%>), <n> jobs, <n> cancelled, stack free <B> B | sprite sets <n> built, <n> kept, <n>
  discarded, <n> starved | perf log <us> us` (kept: a recapture that found nothing changed, D-071;
  starved: units the memory port refused a buffer, at the window's end, freed with what needs
  them hidden, each asked again every 5 s, D-085; perf log:
  how long the previous window's three lines took to format and log, in the main loop).
- **Bisecting the blue flash** (D-067), one change per flash: `heap_probe: walk`,
  `hosted_packet_pool: false` (leave esp-hosted's packet pool at its default, off), `ui_storage:
  system` (no memory port: the UI's storage back on malloc as before D-064).
- **esp-hosted's packet pool** (D-065): with `esp32_hosted` over SDIO the component sets
  `CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL` (as a default: an `sdkconfig_options` value of your
  own wins), which reserves 31 frames (47,616 B) for the link when it starts instead of
  allocating each frame. `dump_config` says whether the build has it.
- **ESP-IDF's warnings** (D-066): ESPHome compiles ESP-IDF's log at ERROR, which removes
  esp-hosted's out-of-memory warnings. The example sets this, and the component warns at
  config time when a hosted device compiles below it:

  ```yaml
  esp32:
    framework:
      log_level: WARN
  ```

## Stalls and the task watchdog

- **Stall monitor** (always on, D-062): if the main loop has not turned for 2 s, a line like
  `[W][hearthmap.stall]: main loop has not turned for 2000 ms; in: <where> (for N ms)` goes straight
  to the UART console, an `[E]` line follows 0.5 s before the task watchdog is due, and a `[W]`
  line when the loop turns again. `<where>` is hearthmap's loop, LVGL rendering, LVGL's flush, a
  present, a PPA call, or elsewhere (another component, such as Wi-Fi).
- **Watchdog versus Wi-Fi** (D-061): with `esp32_hosted`, every Wi-Fi call from the main loop can
  wait up to the co-processor's RPC timeout (5 s by default), so the component refuses an
  `esp32: watchdog_timeout` below 16 s (three such waits and a second). This stops a dead link
  resetting the panel; it does not keep the link alive, and a panel that no longer resets may
  still have lost its network (the section above is what protects the link). Set it in the device
  YAML:

  ```yaml
  esp32:
    watchdog_timeout: 16s
  ```

- **Hosted link diagnostics** (`diagnostics: true`, off by default, D-063): a task prints two
  lines every 10 s straight to the UART (`[I][hm.diag]:`), and every 60 s one line per task:

  ```
  t=<s>s internal free <K> min <K> largest <K> | dma largest <K> (internal <K>) | psram free <K> largest <K> | failed allocs <n>, dma <n> (last <B> B caps 0x<caps>)
  sdio tx in <n> out <n> drop <n> stall <n> (out <s>s ago) rx in <n> (<s>s ago) out <n> (<s>s ago) | rssi <dBm> (<ms> ms) | ping gw ok <n> lost <n> (reply <s>s ago) | api up | loop <ms> ms ago
  task <name> prio <p> cpu <x.y>% stack free <B> B
  ```

  The heap figures come from `heap_caps`; failed allocations from ESP-IDF's failed-allocation
  hook (every `NULL` return, with its size and capability bits; `0x8` is `MALLOC_CAP_DMA`). The
  `sdio` counters are esp-hosted's own (`CONFIG_ESP_HOSTED_HOST_PKT_STATS`, which the option
  turns on), with how long each has stood still. `rssi` is one Wi-Fi call to the co-processor,
  made from the report task and timed (an `ESP_ERR_TIMEOUT` near 5000 ms is a co-processor that
  does not answer). `ping gw` is an ICMP echo to the gateway through lwIP every 10 s. The option
  also raises ESP-IDF's compiled log ceiling to INFO and its runtime level to WARN, so esp-hosted's
  warnings (`mempool OOM start`, `dma_alloc ... failed`, `rx_get_buffer ... failed`) appear; ESPHome
  builds ESP-IDF's log at ERROR by default, which hides them. The task, the ping session and the
  hook cost about 10 KiB of internal RAM, and the ping and the call add a little traffic, so the
  option changes what it measures slightly: compare like with like.
- **Bisecting aids** (`pulse_sprites`, default `animated`, D-063): `still` builds and keeps every
  pulse sprite but never animates one (each shows one frame); `off` never captures or composes
  them (the map bake still runs). With `present: false` these separate the sprites' memory from
  their per-frame work. `examples/flat/esphome/flat-panel-diag.yaml` is the example with
  `diagnostics: true`.
- ESPHome's own flush waits for the display copy with no timeout; the draft upstream report is
  `docs/upstream/mipi-dsi-unbounded-wait.md`. hearthmap's own display and PPA calls check their
  preconditions so they cannot be refused once started.

## Measuring

Every 5 s the component logs one line at DEBUG (tag `hearthmap`, `perf_stats.h`), always on:

```
perf 5000 ms: loop 41/s, gap max 380 ms | lvgl 12 refr, 2900 ms (58%), max 402 ms, flush 140 ms in 30, 6100 kpx/s flushed, 9800 kpx/s invalidated | hm view 18 ms, heat 410 ms, max 21 ms | touch 2 read, 2 press, 1 click, read>press max 350 ms, click>drawn max 900 ms (1)
```

- `loop N/s, gap max`: passes of ESPHome's main loop, counted as calls of this component's
  `loop()`, and the longest time between two of them. Everything on the main loop, touch reads
  included, waits at least that long.
- `lvgl`: LVGL refreshes that drew something (from the display's `LV_EVENT_REFR_START` to
  `LV_EVENT_REFR_READY`: layout, software rendering and the flushes), their total time and share
  of the window, and the longest one. `flush` is the time inside the lvgl component's flush
  callback (on the panel: PPA rotation and the copy into the DSI frame buffer) over that many
  calls; the rest of a refresh is rendering. `kpx/s flushed` is pixels handed to the panel,
  `kpx/s invalidated` pixels asked for by invalidations before LVGL joins them.
- `hm`: this component's own time: view model and screen updates, heat-rebuild steps (boot steps
  count as heat), and its longest single `loop()`.
- `refresh max by cause`: the longest refresh after a tap's screen update, after a heat image's
  band repaint, and otherwise (animation: pulse sprites).
- `sprites`: pulse frames shown per second (a ring's frame, or a room outline's step), `rate /N`
  when memory holds only 1/N of the frames per cycle (1 is full rate: rings 30 frames/s, outlines
  15 steps/s; N is 1, 1.33, 2, 4 or 8: 1.33 keeps 36 ring frames a cycle, 22.7 frames/s; the log
  line `pulse sprites: rate step ...` says which, the budget and what each step needs, whenever
  it changes), frames skipped because the loop was late, `not ready` frames
  held back because their set was incomplete or the clock asked for one outside it (always 0
  unless something is wrong), `canary` frame sets found written outside their bounds since boot
  (checked once a second, with an ERROR log the first time; always 0 unless something is wrong), the memory the sprites hold, time
  choosing frames (`frames`) and capturing and composing them (`prepare`) (D-053).
- `present`: pulse tiles put on the panel directly by the presenter, tiles invalidated instead,
  and the most common reason a present was refused (the `PresentBlock`, by a short name;
  `covered` is a ring's tile crossing an outline cell). All fall back while `present` is off
  (D-058).
- `touch`: `read` is a new contact reported by the touchscreen (only when `touchscreen_id` is
  set), `press` and `click` are LVGL's own input events on this display; `read>press` is the
  worst time from a read to LVGL seeing the press; `click>drawn` the worst time from a click to
  the end of the first refresh after the component applied it, with the number of clicks timed.

A fourth line (its own because the first is close to the logger's 512-byte buffer) follows every
pulse frame to the panel:

```
perf present: by main, 2736 pushes, 465 ms, mean 170 us, max 912 us, 11204 kpx, rotate 257 ms, draw 208 ms | checks 2740, 3900 ms | frames on main 4400 ms | unaccounted 120 ms
```

- `by`: the task that pushed (`main`, or the presenter task and its core).
- `pushes`: `Display::draw_pixels_at` calls the presenter made, their total time, mean and longest
  (rotation and draw together), the pixels pushed, and the two parts apart: `rotate` (undoing
  LVGL's rotation into the push buffer) and `draw` (inside `draw_pixels_at`).
- `checks`: `present_check()` calls (the LVGL-side conditions for a present, D-058) and their
  time.
- `frames on main`: all of `Screen::show_due_frames()` on the main loop, checks and pushes
  included.
- `unaccounted`: the window less what the lines account for on the main loop (`hm view`, `hm
  heat`, LVGL's refreshes, `frames`, `frames on main` and the previous window's logging): other
  components, ESPHome's own loop and its idle wait.
- With the frame player (D-082), appended: `player N ticks, F frames, S skipped, R refused, X
  restarts` (piece frames pushed, frames the clock passed between two pushes of a piece, pushes
  the presenter refused, pushes abandoned because the table changed mid-tick), then `admitted A,
  batches B, stack free N B` (pieces checked and admitted in the window, batches planned, and
  the presenter task's stack never touched; 0 without the task), then `frozen Z` (frames of
  pulse pieces an open detail panel touches, frozen on the frame they show: nothing pushed,
  drawn or checked for them, D-082 "Covered pieces"). Since D-083 the detail never covers the
  map, so `frozen` should read 0 always; anything else is a bug to report. While a takeover is
  open `player` keeps ticking with 0 frames, `checks` and `admitted` are 0, and `frames` (the
  pulse clock) stops. `checks` then counts
  admissions and refusals, not frames.

First reading (c182d6b, real config of the panel-sized shape, temperature layer, nobody
touching): `loop 13/s, gap max 86 ms | lvgl 64 refr, 3902 ms (76%), max 67 ms, flush 989 ms in
64, 2642 kpx/s flushed`. That is about 4.5 Mpx/s of software rendering and about 13 Mpx/s through
the flush path, the rates the host budget in `host/tests/perf_proxy_test.cpp` is set from
(D-051). Before time was valid the loop ran 61 times a second with gaps of 100 to 141 ms and no
LVGL refreshes, so about 100 ms of the worst gap comes from other components.
