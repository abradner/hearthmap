# Design decisions

Numbered, stable, cited from headers and docs as `D-NNN`. Each entry: the question, the default
chosen, why, and what would change the call. PR 1 set these defaults without an operator
available to ask; each is reversible and marked **provisional** until the operator confirms it
in review. Change one by editing it in place (old answer, new answer, why) in the same PR as the
code, never silently.

### D-001 Coordinates are normalised map space (provisional)

**Question:** what coordinate space do rooms and pins use? **Default:** 0..1 in both axes over
the map area, origin top-left, y down (`geometry.h`). Distances for interpolation and
hit-testing are measured in canvas pixels. **Why:** survives a change of panel, layout or
floor-plan image resolution; the editor can export without knowing the panel. **Would change
if:** non-rectangular map areas or zoom/pan appear (then a transform replaces the rectangle).

### D-002 Core throws no exceptions; errors are values (provisional)

**Default:** no `throw` in core; failures are `std::optional`, `ConfigIssue` lists, and
`Freshness` reasons. No RTTI either. **Why:** ESP-IDF builds commonly disable exceptions and
RTTI; a library that needs them would force flags onto the firmware. **Would change if:** never
for core; host-only code may use exceptions. **Amended (contract round 1, R15):** was stated only;
now enforced: `hearthmap_core` compiles with `-fno-exceptions -fno-rtti` (MSVC `/GR- /EHs-c-`),
including the header self-containment units, so a header that throws or uses RTTI fails the build.
The test executable keeps exceptions because doctest uses them.

### D-003 The air layer is CO2 only (provisional)

**Default:** `air_quality` pins must bind `co2`, and only CO2 feeds the air layer. `pm25` and
`voc` are optional and shown in the overlay. **Why:** one layer needs one unit; mixing ppm with
µg/m³ in one interpolated field is meaningless. CO2 is the common "open a window" signal.
**Would change if:** someone wants a PM2.5 heatmap: add a fifth layer rather than overloading air.
**Note (follow-up review):** this is about the heat layer only. The top bar's house summary also
shows a mean of fresh indoor PM2.5 (D-030, D-049), as a number, not judged and not a layer.

### D-004 Soil and plant pins' temperature/humidity are display-only (provisional)

**Default:** `feeds_layer()` returns false for `temperature`/`humidity` on `soil` and `plant`
pins; every other role on every kind feeds its layer (so a combined temperature + humidity
sensor is one pin feeding two layers). **Why:** a probe in a pot measures the pot (damp,
shaded), which would paint wrong room climate. **Would change if:** a per-binding `feeds`
override is asked for.

### D-005 Heat is room-local; unmeasured rooms show "no data" (provisional)

**Question:** should interpolation cross walls? **Default:** no. A cell takes influence only
from samples in its own room; a room with no sample for the layer is `CellState::NoData`, drawn
as "no data", never a value borrowed from a neighbour. **Why:** principle 1 (claims must hold):
a coloured room asserts a measurement. Walls also really do separate climates (a bathroom after
a shower). **Would change if:** large open-plan rooms want cross-room blending; that would be an
opt-in per room pair, not a global switch. **Amended (contract round 1):** (R4) the coincidence
rule is room-local too: a cell takes a sample's value exactly only when that sample is in the
cell's own room; before, "any sample within 0.5 px" could let a sample across a wall set a cell.
(R10) outdoor rooms are no longer "rooms like any other" here: their cells are `Outside` (D-006).
(R11) the interpolation runs in `float`, not `double` (D-022).

### D-006 Outdoor rooms are never judged against indoor comfort (provisional)

**Default:** in an `outdoor` room, `temperature`, `humidity` and `co2` assessments are `Ok`
whenever fresh (never pulsing). Plants outdoors are still judged by thirst and appear in the HUD.
**Amended (contract round 1, R10):** outdoor rooms were coloured on the heat field; now they get no
heat colour. `compute_heat_field()` marks their cells `Outside` and ignores samples in them; the
UI draws them in the outdoor treatment from the UI spec, using `RoomMask` to find them. Outdoor
pins still show their values. Why: a coloured room asserts a judgement against a comfort band,
and outdoor rooms have none, so colouring them contradicted this entry's own rule. **Why:** 5 °C on a balcony in winter is not a problem to
fix. **Would change if:** outdoor bands are wanted (e.g. frost warnings): add an `outdoor` band
set per layer.

### D-007 Defaults are applied by the config source, not core (provisional)

**Default:** every `ConfigSource` (host JSON parser, generated tables) fills the schema's
defaults; core's structs always hold concrete values. `default_band()` in `config.h` is the one
copy of the band defaults; `schema/README.md` documents the same numbers. ctest's
`core.defaults_match_docs` (`core/tests/check_defaults.py`) compares the compiled defaults with
that table, the README's other default cells and every `default` keyword in the schema, and fails
on any difference; `core.defaults_check_self_test` plants a mismatch in each source and fails
unless every one is caught (was: "stated, not yet enforced: PR 2"). Sources also record which band fields the
config set (`LayerConfig::present`), so `validate()` can judge the Fahrenheit rule (D-011) without
the source re-implementing it. **Why:** one place decides what a default is;
core functions never branch on "was this set". **Would change if:** runtime config editing on the
device arrives (then the device needs the same defaulting, which this already allows).

### D-008 Rooms pulse for the active layer only (provisional)

**Default:** a room pulses at the worst severity among its pins' active-layer assessments; stale
counts as ok for pulsing; a disabled active layer never pulses. **Amended (contract round 1,
R6):** `ViewModel::active_layer` is the layer actually shown (after substitution by
`default_layer`), not the requested one; roles feeding a disabled layer are not judged (D-020). **Why:** with many dry plants a
whole-house pulse on every tab would be constant noise; the HUD already shows thirst on every tab.
**Would change if:** the operator wants a cross-layer "something is wrong here" pulse; that would
be a second, quieter pulse level, not a change to this one.

### D-009 HUD: fresh, dry-side plants only; worst first; deterministic ties (provisional)

**Default:** candidates are `plant` pins whose moisture is fresh and on the dry side.
**Amended (contract round 1, R2):** "dry side" was "above the effective `warn_above`", which is
undefined when `warn_above` is null. Now: thirst > the effective band's `comfort_max` AND
`classify()` gives Warn or Danger. Because roles feeding a disabled layer are not judged (D-020),
the HUD calls `classify()` on the assessment's band itself instead of reading its severity, so it
keeps working with the soil layer disabled (this resolution is the contract-fix builder's call,
taken to keep this entry's "independent of the soil layer" promise; reversible). Order: danger before warn, thirst descending, config order. Cap
`hud.max_items`, remainder counted as overflow. Stale plants and too-wet plants are not listed
(their pins show it). `soil` pins never appear. **Why:** the HUD answers one question: what needs
water now. A stale plant may or may not; listing it would make the list untrustworthy. **Would
change if:** a "sensors to check" section is wanted; that is a separate list, not a mix.

### D-010 The soil layer's domain is thirst; happy ranges are in raw units (provisional)

**Default:** the soil layer interpolates and colours thirst (0 wet .. 1 dry), so dry is red
("hot") and over-wet is blue. `happy_min`/`happy_max` are in the sensor's raw units, the same as
`dry`/`wet`, and are converted per pin (`effective_soil_band()`). **Why:** thirst is comparable
across sensors with different raw scales, so one band works house-wide; raw units for the happy
range match what the operator sees in Home Assistant and in the editor. **Would change if:** the
calibrate tool proves better at emitting fractions; the conversion point would move, not the
domain.

### D-011 Core does not convert units (provisional)

**Default:** readings carry HA's unit string, which core ignores. Temperature bands are in
`temperature_unit`; the band defaults are Celsius, and a Fahrenheit config that leaves any
temperature band field to its default is refused. **Amended (contract round 1, R7):** the refusal
was assigned to every config source; now it is enforced once, in `validate()`, from
`LayerConfig::present`, and mirrored in the schema with `if`/`then`. `layers.temperature` must be
present with all eight band fields; `null` counts as set where the schema allows null; `enabled` is
not a band field. Why: a rule implemented per source is a rule that drifts per source. **Why:** unit conversion is a
source of silent wrongness; refusing is louder than converting. **Would change if:** mixed-unit
sensors in one house turn up (then the component converts at ingest, still not core).

### D-012 Staleness boundaries (provisional)

**Default:** stale when `now - last_updated > stale_after` (strictly greater; exactly the timeout
is fresh); a `last_updated` in the future counts as age 0; missing, `unavailable`, `unknown` and
non-numeric states are stale with distinct `Freshness` reasons. `Stale` ranks between `Ok` and
`Warn`. **Why:** clock skew between HA and the panel must not blank the screen; a silent sensor
must be visible but must not outrank a real alarm. **Would change if:** a stale sensor is judged
worse than a warning in practice. **Amended (contract round 1):** (R8) `last_updated` means "last
confirmed", not "last changed": Home Assistant pushes only on change, so the device glue
re-stamps every valid reading with the current time while the API is connected and stops when it
disconnects; fixtures and the host pass timestamps as given (`readings.h`). The 3-hour default
stays. (R13) when several reasons apply, precedence is Missing > Unavailable > Unknown >
BadCalibration > TooOld (`severity.h`).

### D-013 UI state is the active layer plus one open overlay (provisional)

**Default:** `UiState` holds only those two. Tapping a pin opens its overlay; tapping the same
pin again closes it; tapping a room or empty map closes it; switching layer keeps it open; a HUD
row opens that plant's overlay. Hit-testing covers the map only (pins first, nearest within
32 px, then rooms); LVGL handles its own widgets (tabs, HUD rows, the close control) and turns
them into `UiEvent`s. **Amended (contract round 1, R12):** while an overlay is open it is modal:
a tap on the scrim sends only `CloseOverlay`, a tap on the card sends nothing, and `TapMap` is sent
only when no overlay is open (`view_model.h`, `UiEvent`). **Why:** core stays free of widget layout, and every UI behaviour is still
a pure, tested function. **Would change if:** the overlay grows multiple pages or the map gains
zoom. **Amended (D-083, issue 49): the overlay is the selected pin's detail, and its modality
depends on where it is.** `UiState::overlay_pin` is `selected_pin`, and `CloseOverlay` is
`CloseDetail`. A tap is turned into an event by core's `route_touch()` (`view_model.h`), from
what LVGL says was touched and whether the detail is open: as a sidebar it is not modal (a tap on
another pin switches the detail in place, on the selected pin, a room or empty map closes it, a
HUD row selects, a layer tab keeps the selection, the back pill closes); as a takeover it is
modal (only its close control closes it, nothing else answers). The scrim and its "tap anywhere
outside" rule are gone with the card (D-083).

### D-014 Deferred work is tracked in GitHub issues on this repo (provisional)

**Default:** GitHub issues, since this repo is public and has no other tracker. Nothing private
goes in an issue. **Would change if:** the operator names a tracker.

### D-015 Calibration edge cases (provisional)

**Default:** an inverted range (wet < dry) is valid and needs no special case; readings beyond
either end clamp; a zero-width range (|wet − dry| < 1e-9) is a config error (`validate()`), and if
core meets one anyway the pin is stale with reason `BadCalibration`, never a guessed thirst.
**Why:** capacitive probes really do read inverted, and dividing by zero must not produce a
confident 0% or 100%. **Clarified (contract round 1):** the dry..wet span is closed; a happy edge
equal to `dry` or `wet` is inside it.

### D-016 Start-up layer defaults to temperature (provisional)

**Default:** `layers.default` is `temperature`. **Why:** the HUD already lists thirsty plants
on every tab, so the map's first view complements it rather than duplicating it. **Would change
if:** the operator prefers the soil layer first; it is one config field.

### D-017 `validate()` enforces every schema range (contract round 1, R3)

**Default:** core's `validate()` re-checks every range, pattern and cap the JSON Schema states
(positions and vertices in 0..1, grid, canvas, `max_items`, `idw_power`, vertex count, id pattern
and length, photo on plants only, at least one room), as well as the cross-checks. The schema gains
`maxItems` 64 for rooms and 256 for pins. Every `ConfigSource` runs `validate()`. **Why:** the
device's config arrives as generated tables that never pass a JSON Schema validator, so a range
stated only in the schema is a claim nothing on the device enforces. **Would change if:** never
while any source can skip the schema.

### D-018 Moisture binds only on soil and plant pins (contract round 1, R1)

**Default:** the schema rejects `moisture` on other kinds, `validate()` reports it as an error, and
`feeds_layer(kind, Moisture)` is false for other kinds. **Why:** moisture becomes thirst only
through a calibration, and only soil and plant pins carry one. **Would change if:** a combined
sensor kind with its own calibration appears.

### D-019 Overlay rows follow the `Role` enum order (contract round 1, R5)

**Default:** the detail overlay lists a pin's roles in `Role` order, never binding or JSON key
order. **Why:** JSON object order is not guaranteed to survive a parser or the code generator, and
the same pin must look the same on host and device.

### D-020 Disabled layers are not judged (contract round 1, R6)

**Default:** roles that feed a disabled layer get severity `Ok` (no badge, no pulse); their
freshness, values and band are still filled, and the overlay still shows them. The HUD judges
thirst itself (D-009), so it is unaffected. **Why:** turning a layer off says "I do not want to be
told about this quantity"; a badge for it would contradict that.

### D-021 Air scale starts below comfort; an empty side is neutral (contract round 1, R9)

**Default:** the air layer's default `scale_min` is 350 ppm (`comfort_min` stays 400). When
`comfort_min <= scale_min` the cold side is neutral rather than a step to full cold, and likewise
the hot side when `scale_max <= comfort_max`. **Why:** outdoor air is about 420 ppm, so with the old
400/400 default any reading just under 400 jumped straight to full blue: a loud colour for nothing.

### D-022 Performance contract for the device (contract round 1, R11)

**Default:** the ESP32-P4 has a single-precision FPU only, so interpolation and `HeatSample` use
`float` (`MapPointF` for sample positions). Colour is resolved per heat cell, never per screen
pixel, through a `ColourLut` (band + palette -> N `Rgb565`) built once per band. Reuse forms write
into caller-owned storage (`build_room_mask`, `compute_heat_field`, `heat_samples`,
`build_view_model`, `build_colour_lut`); the returning forms wrap them. Integer powers 1..8 use
multiplication and at most one `sqrtf` (D-024; the ruling's "`idw_power == 2` multiply-only" is
the special case); only non-integer powers call `powf`. Per-frame paths do not allocate once
warmed up. **Why:** double arithmetic is software-emulated on that chip, and a field per frame
(the schema default and the example are 48 x 40; the panel's config is 131 x 105) is cheap only if
it stays in float and off the heap. **Corrected (follow-up review):** this entry used to say
"other powers may use `powf`" and quoted only the 48 x 40 grid; D-024 already took integer powers
off `powf`, and real configs use finer grids. **Would change if:** profiling on the panel says
otherwise.

### D-023 `map_area` defaults to the whole canvas (contract round 1, R14)

**Default:** an omitted `map_area` is `{0, 0, canvas.width, canvas.height}`; it was the left 960 x
800 of a 1280 x 800 canvas, a default that only made sense for one panel. The example sets it
explicitly. **Why:** a default should not encode one layout's HUD width.

### D-024 Heat fields are bit-reproducible; core never fuses multiply-adds (provisional)

**Question:** how deterministic must `compute_heat_field()` be? **Default:** the same inputs give
byte-identical cells, on the same build and across IEEE-754 platforms, for integer `idw_power`
values 1..8. Core is compiled with `-ffp-contract=off` (Clang contracts `a*b+c` into fused
multiply-adds by default, GCC does in GNU modes), never with fast-math; cells and samples are
iterated in a fixed order; integer powers use multiplication and at most one `sqrtf`, both exactly
rounded, instead of `powf`, whose rounding differs between C libraries. A golden hash of the
example flat's field (`core/tests/heat_field_test.cpp`) is checked on every compiler CI runs.
Non-integer powers use `powf` and are reproducible only within one C library. **Why:** golden
images (PR 5) depend on the field; an image that changes with the compiler is a flaky test.
**Would change if:** a non-integer power becomes the default (then a portable power function
belongs in core), or the firmware toolchain needs contraction for speed (it does not today: the
P4 has no double-precision FPU, and the heat field is float).

### D-025 The default palette is the UI spec's dark heatmap (provisional)

**Question:** `Palette`'s defaults were a light warm grey, blue and red that appear nowhere in the
UI spec. **Default:** neutral rgb(30,35,41), cold rgb(42,120,214), hot rgb(227,73,72), the
spec's comfort-quiet diverging colours on its #0d1013 background. **Why:** principle 3 (quiet
when fine): on a dark panel a light grey neutral would make a healthy house the brightest thing on
the wall. **Would change if:** a light theme is added; it passes its own `Palette`. (It was: D-084,
`theme::kLight.heat_palette`, a near-white neutral on the light ground.)

### D-026 Choices the core implementations made where the contract was silent (provisional)

Each is the reversible reading; each has a test that would change with it.

- **A non-finite number in a `Value` reading is `Unknown`** (`assess_freshness`), though sources
  promise never to send one: showing it would print `nan`.
- **A calibration span is usable** only when dry, wet and wet - dry are finite and |wet - dry|
  is at least `kMinCalibrationWidth`: one predicate, `calibration_span_usable()`, used by both
  `validate()` and `moisture_fraction()`, so a valid config never reports `BadCalibration`.
- **Moisture on a pin with no calibration** (only possible in an invalid config) is treated like
  a degenerate calibration: `BadCalibration`, in the D-012 precedence.
- **Polygon simplicity**: a zero-length edge (a repeated vertex, including the first vertex
  repeated at the end), zero area (every vertex on one line, by the same test
  `point_in_polygon()` uses to enclose nothing), or an edge that folds back over its neighbour
  makes a polygon non-simple. Both are checked explicitly, not left to the crossing tests.
  When a vertex is out of range, only the per-vertex error is reported (`/rooms/i/polygon/j`),
  not also "not simple"; when a pin's position is out of range, the outside-its-room warning is
  skipped. `validate()` reports every problem in one pass.
- **HUD ordering** uses a stable insertion sort (no allocation, n <= 256). Under the current
  `effective_soil_band()`, "Danger before Warn" never contradicts "thirst descending" (a Warn
  plant's thirst is at most its `danger_above`, which is at least the layer's), so that rule has
  no observable test today; it is implemented as written in case the band algorithm changes.
- **Overlay storage reuse**: a reused `ViewModel` keeps its overlay rows' storage while an
  overlay stays open; closing it releases them, and reopening allocates once. Each row's unit
  is reserved to `kOverlayUnitCapacity` (16 bytes) when the row is created, so a reading that
  arrives later with a real unit does not allocate; a longer unit is shown in full and may
  allocate (`Reading::unit` has no length bound, so no fixed buffer can promise more).
- **HUD storage** is reserved for every Plant pin (all candidates are collected before the cut
  to `max_items`), so warming up on healthy readings does not leave a later thirsty frame to
  allocate.

### D-027 Calibration proposals: method defaults (provisional, PR 8)

**Default:** `tools/calibrate` takes `wet` as the wetter of the median post-watering plateau and
the 95th time-weighted wetness percentile, and `dry` as the drier of the median pre-watering
trough (with at least two waterings) and the 5th percentile: top-ups of a still-moist pot have
troughs far wetter than its dry spells. A watering is a rise of at least 20% of the sensor's
span within 3 h. Samples hold until the next one (Home Assistant records only changes), for at
most 7 days. A run of one value longer than 72 h is a frozen sensor, ignored, when it is
mid-range; at either end of the range it is kept and reported as saturation, because a pot
that reads 0 for days is the case this project exists for. Polarity is detected from the
direction of sharp moves, else from the slow trend, and can be forced. **Why:** the brief's
method, with defaults chosen against synthetic series; the README states each one. **Would
change if:** real histories show a different watering signature (slow bottom watering, for
one), which would need a different event detector rather than retuned numbers.

### D-028 Default happy range is 30% to 100% of dry to wet (provisional, PR 8)

**Default:** the proposed `happy_min` is 30% of the way from `dry` to `wet` and `happy_max` is
`wet` itself, both labelled defaults (`happy_is_default: true`) to be tuned per species.
**Why:** a `happy_max` short of `wet` would make every just-watered plant warn "too wet"
(`effective_soil_band()` turns `happy_max` into the warn edge on the wet side), and history
holds no evidence of over-watering. 30% gives thirst 0.7, the soil layer's default warn edge, so
adding the default changes no plant's warning point. **Would change if:** per-species presets
arrive in the editor.

### D-029 calibration.json lists sensors as an array (provisional, PR 8)

**Default:** `schema/calibration.schema.json`: `sensors` is an array of objects keyed by
`entity_id`, each carrying `status`; only `status: "ok"` carries a `calibration`, whose shape is
the config's `$defs/calibration` by `$ref`, with all four fields present. Sensors that cannot be
calibrated are listed with a `message` rather than left out, so the editor can say why.
**Why:** an array keeps the tool's order and leaves room for more than one proposal per entity
later; reusing the config's calibration definition means the two cannot drift. **Would change
if:** the editor's import needs something else; it is the only consumer.

### D-030 The top bar's house summary is computed on the host for now (provisional)

**Question:** the UI spec's top bar shows "House 24.2°   68% RH   PM2.5 2", but the view model
carries no house-level figure. **Default:** the embedder formats the summary text and passes it to
`Screen::update()`; the host computes it (`host/src/summary.cpp`) as the mean of fresh
temperature and humidity assessments that feed their layers on indoor pins, and the mean fresh
indoor PM2.5, using core's `assess()` and `feeds_layer()`. A part with no fresh reading is left
out. **Why:** keeps ui_lvgl free of logic and unblocks the screen tonight. This is a principle-2
stopgap: averaging is logic a test could check, so it belongs in core. **Would change if:** core
grows a `ViewModel` summary field (then the host function goes, and the device gets the same
numbers). **Superseded by D-049.**

### D-031 Choices the UI made where the spec was silent (provisional)

Each is reversible and visible in the golden images.

- **Room pulse colour follows severity** (warn amber, danger red); the spec names only the warn
  colour, for its humidity example.
- **Rooms with no data** for the active layer are drawn as dark diagonal stripes, so "no sensor"
  never reads as a colour (D-005). Outdoor rooms get the spec's garden fill without rounded
  corners.
- **Pin badges stay at full strength on dimmed (off-layer) pins**, so a thirsty plant is badged
  on every tab like its HUD row; the danger pulse runs only on the active layer.
- **Plain pin values sit on a dark translucent pill**, so a value in its status colour reads on
  heat of the same colour.
- **Soil pins** (a probe with no plant) use the plant disc and moisture ring with no leaf.
- **The HUD's empty state** reads "Nothing needs water" and hides the count.
- **The overlay's sparkline** section says "No history yet": no source of history exists in the
  contract. The plant overlay always shows its three stats (soil temp, air humidity, battery),
  with "none" where the pin binds no such sensor. **Amended (D-081):** plant and soil pins now
  keep a week of moisture (the panel remembers it, seeded from Home Assistant's statistics), and
  the section draws it as a sparkline over the plant's happy band once two completed buckets
  exist; "No history yet" remains for fewer, and for pins of other kinds, which keep none.
- **Thirst verdicts**: danger dry "water now", warn dry "water soon", warn or danger wet (thirst
  below comfort) "too wet", ok "happy", stale "no data".
- **Fonts**: built-in Montserrat at even sizes, so the spec's 21 px is 20 px.
- **Room labels move rather than hide under pins**: limited to the room's width with an
  ellipsis, dropped below three characters, and placed in the first free corner of the room
  (ui_lvgl/README.md, "Layout rules"). The HUD gap shrinks (not the cards) so seven cards and
  "+N more" fit.

**Would change if:** the operator marks any of these against mockup A.

### D-032 The example flat's map area matches the UI spec's map region (provisional)

**Default:** `examples/flat/config.json` sets `map_area` to x 40, y 76, 864 x 720: inside the
spec's map region (x 0..920, y 64..800, about 40 px left margin), clear of the 64 px top bar and
the HUD column, and at the flat's 12:10 aspect (72 px per grid unit). **Why:** core hit-tests and
interpolates in `map_area`, so the screen must draw the map exactly there, and the previous
0,0,960,800 overlapped both the top bar and the HUD. **Would change if:** the layout changes; the
map area is one config field. The editor's default for new projects now follows the UI's free
region too (D-044, amended).

### D-033 (unused)

Intentionally unused: numbers were handed out to parallel builders on one night, and this one was
never claimed. Kept empty so later references do not shift.

### D-034 core and ui_lvgl reach the firmware by a build-time copy (provisional)

**Question:** ESPHome copies only a component directory's top-level files into the build, and
`core/` and `ui_lvgl/` live outside `components/hearthmap/`. How do they get compiled? **Default:**
the component's Python copies each library's `include/` tree to the root of the build's `src/` and
its `src/` tree to `src/hearthmap_lib/<lib>/` (plus `host/src/summary.*`, the D-030 stopgap),
writing only changed files and deleting stale ones in those directories. ESPHome 2026.11.0 clones
the whole repository for a `github://` source and a local source is a working tree, so the files
are always beside the component; the generated `src/CMakeLists.txt` globs `src/**` and has `src/`
on the include path. **Why:** one ref pins component and library together, no network beyond
ESPHome's own clone, a local path builds the working tree, and no second build description of core
is needed. Rejected: `add_idf_component` (a second fetch at a ref the component cannot know, and an
IDF-specific CMakeLists in core), `cg.add_library` with a git URL (same), a vendored copy with a
CI equality check (two copies kept equal by a check, not by construction). Details:
`components/hearthmap/README.md`. **Would change if:** ESPHome stops cloning the whole repository,
or core gains an IDF component description for other reasons.

### D-035 Device config errors: schema at build time, validate() at boot, never a guess (provisional)

**Default:** the component checks the config against the JSON Schema while ESPHome validates the
YAML (so `esphome config` fails), with a small built-in checker because ESPHome's image has no
`jsonschema`; it refuses any schema keyword it does not implement, and its tests compare it with
`jsonschema`. Semantic rules stay in core: the generated `ConfigSource` runs `validate()` at boot,
and a refused config draws its errors on screen, logs every issue with its path and sets the
component's error status; nothing else is rendered. A photo id with no `<id>.png` fails the build;
a plant with no photo id gets ui_lvgl's placeholder. **Why:** D-017 puts enforcement in one place;
a second Python copy of `validate()` would drift. Running `validate()` at boot rather than at build
time is the honest form available without a host compiler in the build. **Would change if:** the
build gains a host compile step, in which case the same generated tables could be validated before
flashing.

### D-036 Device readings: what is subscribed, and before time is valid (provisional)

**Default:** one Home Assistant state subscription per distinct bound entity, plus one for its
`unit_of_measurement` attribute (`Reading::unit`); `predicted_dry_at` bindings are not subscribed
(core ignores the role in v1). R8 re-stamping applies to readings in state Value only, on every
rebuild while the API connection with a state subscription is up. Until the configured time source
is valid the screen says "Waiting for time" and nothing is judged; readings received before that
carry time 0 until the first re-stamp. **Why:** a unit is part of what the overlay shows; HA
confirming "unavailable" says nothing new about a value; and a screen of "stale" before the clock
is set would be a false claim. **Would change if:** units prove constant enough to take from the
role instead, halving the subscriptions.

### D-037 The component lets malloc use PSRAM for large blocks (provisional)

**Default:** when a device has `psram:`, the component sets `CONFIG_SPIRAM_USE_MALLOC` (and clears
the psram component's `CONFIG_SPIRAM_USE_CAPS_ALLOC`), so allocations above
`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` (16 KiB by default) come from PSRAM. **Why:** ui_lvgl's
`HeatRasterizer` holds a per-pixel room index in a `std::vector` (about 620 KiB for the example),
more than the ESP32-P4's internal RAM can spare, and with exceptions off a failed allocation aborts.
The heat image itself is allocated explicitly in PSRAM. **Would change if:** ui_lvgl takes an
allocator for its working set, after which this global setting can go.
**Amended (D-064):** ui_lvgl now allocates its whole working set through the memory port (PSRAM
on the panel), so the rasterizer no longer depends on this setting. It stays for core's own
vectors (the heat field and room mask, over 100 KiB on the panel-sized house) and other
components' large blocks. The same setting is what sent the sprite code's many 4-12 KiB buffers
to internal RAM (D-064): it moves only blocks over 16 KiB, so it is no substitute for the port.
Would change now if core's working set also took an allocator.

### D-038 Nothing on the device blocks: scanline room maps and sliced boot and frame work (provisional)

**Question:** how much work may one call do on the panel? **What happened:** the first hardware
run with a larger config (18 rooms, a 920 x 736 map) boot-looped. `HeatRasterizer`'s constructor,
called from the component's `setup()`, tested every map pixel against every room with
`point_in_polygon()`, which also re-checked each polygon for zero area on every call, all in
double precision, which the ESP32-P4 does in software (ROM routines). It ran for 7+ seconds and
the task watchdog fired at 12 s on every boot. **Default:** (1) room ownership for any grid is
computed by scanline (`RoomScanner`, `build_room_mask()`): per row, only the edges crossing it do
double-precision work, with exactly `point_in_polygon()`'s arithmetic (shared in
`core/src/polygon_edges.h`), so the answer is identical at every centre, ties included; (2)
`validate()`'s edge-pair test rejects disjoint bounding boxes with comparisons first (exact); (3)
the device does all boot and frame work in bounded steps from `loop()`, about 20 ms of steps per
call: load (with `validate()`), mask rows, rasterizer rows (`HeatRasterizer::Deferred` and
`build_rows()`), then per frame one heat-field row (`compute_heat_field_rows()`) or eight
heat-image rows (`HeatRasterizer::render_rows()`) per step; `setup()` only subscribes and shows
"Starting". Each boot stage logs its start and its elapsed time. **Why:** a watchdog reset is the
one failure the screen cannot report, and the cost scaled with pixels x rooms x vertices, so a
bigger house would only have made it worse. **Guard:** `components/hearthmap/tests/test_cpp.py`
drives the device's pipeline on fictional configs at the schema's maximums and fails if any one
step exceeds a host cap (see the amendment below: now 2 ms per step plus a bound on each stage's
mean step scaled by the device's measured slowdown; the first version used 5 ms per step); the
pre-fix construction took 7.2 s there, 37 ms per step.
**Would change if:** a step proves too slow on the panel, in which case the step size shrinks.
**Amended (second hardware run, b68f721):** the panel booted, but the single load step (build,
whole `validate()`, colour tables) held `loop()` for 216 ms and a full heat-image repaint held
LVGL for 645 ms. Now the build is one room or pin per step (generated `build_step()`), validation
is one room or pin per step (core's `ConfigValidator`, which gives exactly `validate()`'s issues
in order), each colour table is its own step, frames render the heat image into a back buffer
and swap it in whole (so a repaint between slices never shows a half-written image), and the
swapped-in image is invalidated in 48-row bands, one per `loop()` call at most every 25 ms. The
host guard now bounds the mean step per stage scaled by the measured device slowdown (boot
about 200x, frames about 55x; bounds use 300x and 100x) and caps any single step.

### D-039 The panel never scales an RGB565 image; the host draws with the panel's formats (provisional)

**What happened:** on the panel LVGL logged "Color format 0x12 is not enabled" about three times
a second. LVGL 9.6's software transform of an RGB565 image needs both
`LV_DRAW_SW_SUPPORT_RGB565` and `LV_DRAW_SW_SUPPORT_RGB565A8`
(`src/draw/sw/lv_draw_sw_transform.c`); ESPHome 2026.11.0 enables only RGB565, ARGB8888 and
RGB888 for this device (its `lvgl` component sets them from the display format and the YAML's
images). ui_lvgl scaled the 128 px RGB565 plant photos to cover the 44 px pin and 52 px HUD
discs, so those discs were not drawn. The host never saw it: its `lv_conf.h` left every format
on. **Default:** the build generates each photo at every disc diameter ui_lvgl uses (44, 52 and
128 px; a test reads the radii from `screen.cpp`), `ImageProvider` gains
`plant_photo_sized(id, diameter)` (additive, default nullptr), and the Screen draws a pre-sized
photo centred, without a transform; the host's `lv_conf.h` now has exactly the panel's format set,
and a ui test proves a scaled RGB565 photo fails there the same way. **Rejected:** declaring
RGB565A8 to ESPHome's LVGL from the component: it would work, but every frame would then scale
photos in software on a 360 MHz core, and the pre-sized images cost about 9 KB of flash per photo
instead. **Would change if:** the UI needs a disc size chosen at run time.

### D-040 The editor repeats some `validate()` checks, as politeness (provisional)

**Question:** the editor must "validate with the real schema and show errors next to the item",
but several rules (unique ids, room references, polygon simplicity, calibration width, happy
range, band order, Fahrenheit, moisture role, map area) live in core's `validate()`, which the
browser cannot run. **Default:** the editor validates with the schema (Ajv, pinned) and repeats
those checks in `editor/src/lib/validate.ts`, blocking export on any error. Core stays the
enforcement (D-017): deleting the editor's copies changes where the author sees a problem, not
what the firmware accepts (AGENTS.md §8, layered checks). Numbered D-040 rather than the next
free number to avoid colliding with other PRs written the same night. **Would change if:** core
is compiled to WebAssembly for the editor, which would replace the copies with the real thing.

### D-041 Editor export: schema key order, no defaults written, 4-decimal coordinates (provisional)

**Default:** the exported `config.json` orders keys as the schema declares them (read from the
schema at runtime), except `entities`, which keeps the author's order; the editor never writes a
schema default the author did not set (empty fields show the default as a placeholder); edits
round map coordinates to 4 decimals (0.1 px on a 960 px map). A loaded config is exported
unchanged apart from formatting, which the round-trip test checks against `examples/flat/`.
**Why:** a config that grows defaults on every save hides what the author chose, and a stable
key order keeps diffs in the private repo small. **Would change if:** codegen wants a fully
populated config (it should apply defaults itself, D-007).

### D-042 Plant photos are exported as 128 x 128 PNG, centre-cropped (provisional)

**Default:** every image, whether attached in the inspector or opened with a project or zip, is
decoded, cut to its largest centred square and re-encoded as a 128 x 128 PNG, saved as
`photos/<photo-id>.png`; only re-encoded photos can enter the editor's store (a branded type), so
no original bytes or metadata (EXIF, GPS) reach an export, and a file that does not decode is
rejected. A folder export offers to remove `photos/<photo-id>.png` files an earlier export left
that no pin references; a referenced photo not loaded this session is kept on disk. Only photos some pin references are exported; photos are not
autosaved (they would fill `localStorage`), so after a reload the editor warns until they are
attached again. **Why:** 128 px is the largest size the UI spec draws a plant photo (the detail
overlay's 64 px radius disc); the ESPHome component converts to RGB565 at build time. **Would
change if:** the overlay grows, or the component wants a fixed RGB565 blob from the editor.

### D-043 The editor reads tools/calibrate's interchange format as that tool defines it (provisional)

**Default:** `schema/calibration.schema.json` is owned by the calibrate tool (D-029); the editor
compiles against it and tests its importer on the tool's own example output
(`tools/calibrate/examples/calibration.json`), read in place. Import applies every `status: "ok"`
sensor's calibration (all four fields) to each soil or plant pin whose `entities.moisture` matches, replacing the pin's
calibration as a whole; failed sensors are skipped with their message; confidence, warnings and
`happy_is_default` are shown, never written into the config. **Would change if:** the tool's
format changes (its schema is the contract).

### D-044 New editor projects set `map_area` to the panel layout explicitly (provisional)

**Default:** a blank project writes `canvas.map_area` = `{0, 64, 920, 736}`, the map region of
the UI spec's 1280 x 800 layout (below the 64 px top bar, left of the HUD column at x 936), rather
than relying on the whole-canvas default (D-023), which would put the map under the HUD. "Match
plan shape" keeps the area inside that region, anchored at its corner. The numbers are
`kMapRegion*` in ui_lvgl's `theme.h`, and `editor/test/defaults.test.ts` reads them from there,
so the two cannot drift. **Amended (follow-up review, issue 15):** the first default,
`{0, 0, 960, 800}`, overlapped the top bar and the HUD's left edge. **Would change if:** the
panel layout changes.

### D-045 Editor UI structure: pure `lib/`, tested; thin vanilla-TS `ui/` (provisional)

**Question:** no convention existed for a web UI in this repo (AGENTS.md §8, "building structure
where no convention is stated"). **Default:** no framework. Everything a test can check is a pure
function in `editor/src/lib/` or `editor/src/preview/scene.ts` (data in, data out, Vitest);
`editor/src/ui/` renders state with a small hyperscript helper and canvas code, and is covered by
the Playwright smoke test only. Config edits are pure functions over an immutable config, and undo
is a list of snapshots. **Why:** minimal dependencies (two at runtime: Ajv and fflate) and the
same "logic where tests reach it" rule as core (principle 2). **Would change if:** the UI grows
enough that a component framework pays for itself; `lib/` would not change.

### D-046 The UI is told when timestamps are re-stamped and when the source is offline (provisional)

**Question:** on the panel every value is re-stamped while Home Assistant is connected (D-012),
so the overlay's "seen N min ago" always read "seen just now", a claim nothing checked; and
nothing on screen said when Home Assistant was disconnected. Where does the UI learn either?
**Default:** from the embedder, in a `hm::ui::SourceStatus` passed to `Screen::update()` (a new
overload; the old three-argument form passes the host's defaults, all false). `restamped`: the
overlay shows the room only, no "seen" text. `offline`: the top bar's summary label shows
"Offline" in the warn colour in place of the house summary, until an update without it.
`heat_behind` (D-047): the heat image is dimmed. The device sets `offline` = not
`is_connected_with_state_subscription()` and `restamped` = connected (re-stamping runs exactly
then); while offline the overlay shows the honest time since the last confirmation. A change of
connection state redraws at once. **Known limit:** ESPHome 2026.11.0's
`is_connected_with_state_subscription()` is true while any API client subscribes to entity
states, and no public API says which client subscribed to Home Assistant states (the per-client
flag is private, and compiled only with wizard inputs). So a second client subscribed to states
(another Home Assistant, a script using the native API) keeps "connected" true after Home
Assistant itself disconnects: no "Offline", and values keep being re-stamped. With Home
Assistant as the only state subscriber, as in the intended setup, the flag is exact. **Why not the view model:** these describe the plumbing around
core (a connection, a re-stamping policy, an image in flight), not anything core judges from
config and readings; putting them in `ViewModel` would make core carry UI state it never uses.
**Consequences, documented in `readings.h`, `schema/README.md` and the component README:** on the
device `stale_after_s` applies only while Home Assistant is disconnected, and a probe that dies
without going `unavailable` looks fresh (issue 11). **Would change if:** Home Assistant's
`last_reported` reaches the device (the overlay could then show a real "seen" time), or the
summary is wanted alongside the warning.

### D-047 Heat images are rebuilt on a layer change at once, on new readings at most every 15 s; taps never wait (provisional)

**What happened:** on the panel one heat rebuild (field, cell colours, 920 x 736 image) takes about
1.1 s. Frames were allowed every 500 ms and compared fields exactly, so chatty sensors kept the
pipeline permanently mid-frame; UI events were applied only between frames and the screen updated
only at frame end, so a tap could wait a second or more. **Default:** `PanelPipeline` splits the
two. `update()` rebuilds the view model at once (a few ms) and the component calls it in the same
`loop()` call as a tap, a connection change, or (coalesced by `min_redraw_interval`) new readings,
then updates the screen. `heat_step()` does the heat work in the rest of each slice. A rebuild
starts at once for the first image and for a layer change (one in flight for another layer is
restarted, or dropped when the shown image is current again); for changed samples on the shown
layer at most once per `heat_refresh_interval` (new YAML option, default 15 s, 1 s to 10 min),
counted between rebuild starts; for unchanged samples never (samples are the image's whole
input, compared exactly, so the field is not computed to find out). Samples that change while a
rebuild runs are picked up when it lands, under the same interval. **What the user sees:** pins,
values, the HUD, tabs and the overlay follow every reading and tap at once; the heat image may lag
the pins by up to the interval. After a layer change the tab and the pins switch at once and the
map is dimmed to 40 % (since D-052: hidden) until the new layer's image lands (about a second on the panel), so one
layer's colours never show at full strength under another's tab. Dimming and undimming each
repaint the map whole (a style change invalidates the image); other new images still repaint in
48-row bands (D-038). The first image is dimmed the same way until it lands. **Guard:**
`components/hearthmap/tests/test_cpp.py::test_heat_rebuild_policy_and_immediate_taps` (unchanged
readings, layer-only change, readings changing within the interval, a tap and a layer change
during a rebuild, tabbing away and back); each of "always rebuild", "never record the shown
samples", "ignore a layer change", "no interval" and "update() waits for the rebuild" was seen to
fail it. **Would change if:** the panel shows the lag is confusing (shorter interval), or rebuilds
get cheap enough to drop the interval.

### D-048 A pre-flash `--check`, and one table of semantic cases for core and the editor (provisional)

**What happened:** a config the editor exported and the firmware build accepted could still be
refused at boot, because core's `validate()` first runs on the panel. Three collinear points
with inexact coordinates (`[[0.0551,0.2332],[0.0681,0.2855],[0.0941,0.3901]]`) were one: the
editor's simplicity check compared cross products with exactly zero, core's zero-area test
allows a few ulps. **Default:** (1) `hearthmap-render --check --config <json>` loads a config
through the host's JSON source and `validate()`, prints every issue with its JSON path and exits 1
on any error; the component README makes it the required step before a flash (it needs the host
build, `-DHEARTHMAP_BUILD_UI=ON`). A separate binary was not added: the render CLI already owns
the JSON source. (2) `schema/semantic-cases.json` holds configs the schema accepts and the
verdict `validate()` must give, as one change each to a base config (a room polygon or a map
area): inexact and exact collinear points, a repeated vertex, a closing vertex repeated, a
fold-back, a bow tie, a 1e-6 sliver that must be accepted, map areas off and exactly on the
canvas. Core's test reads it through a C++ table CMake generates at configure time (core's tests
stay free of a JSON parser); the editor's test reads the JSON. A case either side disagrees with
fails that side. (3) The editor now runs core's exact zero-area test (`isZeroArea()`, the same
double arithmetic) before its other polygon checks. The editor's fold-back loop, like core's, is
a second guard: every fold-back is also caught by the edge-touch test or the zero-area test, so
removing it fails no test. **Would change if:** the editor gains a WebAssembly build of core, at
which point the editor would call `validate()` itself and the table would test one
implementation.

### D-049 The house summary is core's; ui_lvgl words it (provisional)

**Question:** D-030's stopgap computed the top bar's averages in `host/src/summary.cpp`, and the
component copied that host file into the firmware build, so the device depended on `host/`
(against the layering rule, AGENTS.md §4). **Default:** core's `house_summary(config, readings,
now)` returns a `HouseSummary` of three optional means with exactly D-030's rules (fresh
temperature and humidity that feed their layers on indoor pins; fresh PM2.5 on any indoor pin; a
part with nothing fresh is empty), and `build_view_model()` fills `ViewModel::summary` with it.
ui_lvgl's `summary_text()` words it ("House 21.0°   51% RH   PM2.5 6", "House: no data"), the
same `printf` formats as before, so every golden image is unchanged. The host and the component
both use `summary_text(vm.summary)`; the build no longer copies any host file. The host's clock
formatting stays in `host/src/clock_text.cpp`. Additive to core's API: no signature changed.
**Why numbers in core and words in ui_lvgl:** averaging is logic a test can check (principle 2);
wording is presentation, like every other string on screen. **Would change if:** the summary
gains judgement (a colour for a hot house), which would be core's too.

### D-050 On the soil layer a room takes one plant's colour, against the layer's band (provisional)

**What exists:** the heat field is room-local (D-005) and the soil layer's value is thirst
(D-010), so a room with one plant is filled with that plant's thirst, coloured through the soil
layer's band (one colour table per layer). The plant's pin ring, badge and HUD entry judge the
same thirst against the plant's own band (`effective_soil_band()`: the layer band with the pin's
happy range). So the room and the pin can disagree: a plant whose happy range ends at 40 % thirst
can be badged "water soon" in a room drawn neutral, or the reverse. Two plants in one room are
blended by distance like any other samples. **Accepted for the first version:** the pin, the
badge and the HUD are the judgement; the room colour is a picture of how dry the soil is overall.
**Would change if:** the room colour should agree with the pins, by giving each soil sample a
value already normalised against its own band (issue 17), which would make the field's
domain "fraction of the way out of the happy range" rather than raw thirst.

### D-051 Pulses are stepped on one clock, and drawing cost has a budget (provisional)

**Pulses superseded by D-053** (the owner rejected the steps; sprites replace them). The rest stands.

**What happened:** on the panel the screen looked right but touch was slow. The first measured
build (c182d6b, perf log, real config, temperature layer, nobody touching) spent 76 % of all time
in LVGL refreshes, 12.8 a second of about 61 ms each, flushing 2.6 Mpx/s; the main loop ran 13
times a second. Two causes, both in `ui_lvgl/src/screen.cpp`: the room pulse animated `line_opa`
on one `lv_line` per room, and LVGL 9.6 sizes a line object from its own origin to its farthest
point, so the line sat at the map's origin and every animation frame invalidated everything from
the map's top-left corner to the room's far corner, about 60 times a second; and each danger ring
was resized every 16 ms. The host proxy measured those scenes asking for 21 to 42 Mpx/s, at a
software rendering rate on the panel of about 4.5 Mpx/s. **Default:** (1) pulses are steps on one
LVGL timer, a pure function of LVGL's tick: a ring shows radius 30, 40, 50 px at opacity 1, 0.6,
0.25, then nothing, over 1.6 s; a room outline opacity 1, 0.67, 0.35, 0.67 over 2.8 s; objects are
offset over eight slots so their steps spread over different refreshes; the timer stops when
nothing pulses. (2) A room outline is one line object per edge, positioned on its edge, so a step
invalidates strips along the walls. (3) The heat image tells LVGL it covers the area it is asked
about when it is opaque RGB565 at full opacity, so a refresh inside the map does not fill the
background first (the private cover-check struct is written: LVGL's public setter can only weaken
the verdict). (4) The component holds heat-rebuild steps for 300 ms after a press. **Trade:** the
spec's smooth ripple (radius 26 to 52, fading, 1.6 s) and eased outline (0.35 to 1, 2.8 s) become
three ring frames and four outline steps over the same periods; adjacent rooms may show different
steps at one instant. **Guard:** `host/tests/perf_proxy_test.cpp` runs the real Screen for 10
simulated seconds on the example and on a panel-shaped fictional house and bounds pixels flushed
(500 kpx/s, about 15 % of the loop at the panel's rates) and the largest single refresh (75 kpx,
about 22 ms); the previous code fails every bound by 40 to 80 times. `ui_lvgl/tests/screen_test.cpp`
checks the step counts, that no property animation runs, the strip geometry, that a cleared pulse
leaves nothing moving and stops the timer, and the cover check. **Not changed here** (D-052 takes the dimmed map and the overlay scrim): the heat repaint after
a swap; the draw buffer size. **Would change if:** the device
shows the remaining cost elsewhere, or the steps read as flicker on the glass.

### D-052 A tap's answer repaints only what it changes: no full-screen scrim, no dimmed map (provisional)

**Question:** the detail overlay drew a 72 % scrim over the whole screen, and a layer change
dimmed the whole map to 40 % until its image landed (D-047). Each is a full-area blend, and
showing or hiding it repaints the area: on the panel, about 230 ms to render and 80 ms to flush
the full screen (D-051's rates), more for a blend, so opening or closing an overlay or changing
tab could not be answered within about 150 ms. The host proxy measured 1,046 kpx redrawn to
open the overlay and 1,047 kpx to close it. **Default:** (1) the scrim is only the card's size
(card plus its "tap outside" hint) and draws nothing; its click area reaches past every screen
edge, so a tap anywhere outside the card still closes the overlay (R12 unchanged, the tap-routing
tests pass unchanged); the hint gets an opaque pill so it reads on the map. Opening or closing
now redraws about 420 kpx. (2) The heat image is 16 strip images over slices of the embedder's
buffer; while it is behind its layer every strip is hidden, so the map shows the background
under walls, labels and pins (a fill, not a blend of the image), and when it catches up the
strips come back one per 30 ms, so the new image is revealed in bands instead of one long
refresh. Swapping the buffer behind the descriptor still invalidates nothing; the strips follow
the descriptor's pointer at the next update or `invalidate_heat()`. **Trade:** the overlay no
longer darkens the screen around the card, and during a layer change (about a second) the map
shows empty rooms rather than the previous layer's colours at 40 %. Neither shows a claim the
data does not back; both look less like the approved mockup. **Guard:**
`ui_lvgl/tests/screen_test.cpp` ("veiled, then revealed in bands", "a swapped heat buffer is drawn
from the new pixels", the cover test, and the unchanged tap-routing cases);
`host/tests/perf_proxy_test.cpp` prints what each tap costs (informative, no budget yet).
Goldens overlay-plant and overlay-climate change for (1) only. **Would change if:** the owner
prefers the darkened backdrop at the cost of a slower overlay, or the device shows the card's own
repaint is still too slow. **Superseded (D-083):** the card, its scrim and its hint pill are gone;
the detail is a sidebar beside the map or a takeover of the whole canvas.

### D-053 Pulses are pre-rendered opaque sprites; the drawing budget is a cost model (provisional)

**What happened:** 350b09a's stepped pulses fixed the temperature tab (LVGL 2 % of the time) but
the owner rejected them ("gave an impression of 3 fps"), and the soil tab with nine rings still
spent 45 % of its time in LVGL at about 32 ms per refresh for only 25 kpx: about 1 us per pixel
of anti-aliased arc, line and translucent drawing, against under 0.1 us for copying an opaque
RGB565 image and flushing it. **Default:** nothing that moves is drawn by LVGL; it is copied.
Each danger ring and each room-outline edge is an opaque RGB565 `lv_image` above the pins. What
lies under it is captured once through LVGL's own renderer (`render_area()`, following
`lv_snapshot`'s internals with an arbitrary area, twice: without the pins and with them); each
frame blends the pulse over the first capture from tables (ring alpha by distance in 1/16 px,
outline coverage per pixel), keeping pixels where the two captures differ (the pins). Rings: 20
frames over 1.6 s, radius 26 to 52 px, fading, as the spec; room outlines: 14 eased steps over
2.8 s; one LVGL timer at 16 ms shows the frame for LVGL's tick, so a slow loop drops frames
rather than queueing. Overlapping rings and outlines under a ring are composed into each tile; a
room step reaches a ring tile at that ring's next frame (at most 80 ms later), so it costs no
extra repaint. Captures happen in `Screen::prepare_step()`, one tile per call, from the
component's slices (before heat work); a change under a tile (a pin's look within its overflow,
a new heat image, the image hidden and revealed on a layer change) marks it, and until it is
recaptured it shows its old background (at most a few slices). **Budget by construction:** tile
memory is capped (`ScreenDeps::pulse_memory_bytes`, D-054; a tile needs 8 bytes per pixel, a ring
tile about 100 KB), pulses past it show only their badge or nothing; at most 4 outlines animate,
others hold a steady full-opacity outline; each ring frame repaints only the box of its old and
new radius. **The cost model** (`host/tests/perf_proxy_test.cpp`): a flushed area costs 0.85 ms,
a flushed pixel 0.077 us, a drawn pixel 0.03 us (opaque image), 0.02 (fill) or 0.55 (anti-aliased
shapes), fitted to the panel's logs; it predicts 485 ms/s for 350b09a's soil scene (measured 466)
and 434 for the first sprite version, which flushed 285 areas a second. The budget is 300 ms/s
and 33 ms per refresh; this version is 293 ms/s (200 areas a second) with refreshes of at most
11 ms. **Trades:** per ring 12.5 frames/s, not 30 (at 0.85 ms per flushed area, nine rings at 30
fps would cost 230 ms/s in fixed flush overhead alone; the screen as a whole updates about 60
times a second because rings are offset in phase); room outlines 5 steps/s; only 4 animate; a
ring is clipped at the map's edge; rings draw over room outlines (as before) but under pins. The
frame counts are constants of `PulseLayer` to raise when a cheaper flush path lands (the "hw"
work). **Guard:** the cost-model budget (350b09a fails it at 485 ms/s); screen tests that a ring
tile equals LVGL's own drawing everywhere outside the ring (removing the pin mask, or the
recapture after a heat change, each fails it), frame counts per cycle, no LVGL animation, strip
geometry, clearing. **Would change if:** the flush path gets cheaper (raise frames), or the owner
finds 12.5 frames/s per ring too slow.
**Amended after the first device run of sprites (7654a4b, real config).** The soil tab spent 55 % of
its time in LVGL at about 5 ms per repainted area, not the model's 1 ms, and the loop fell to 8
passes a second. Cause, reproduced on the host once the proxy mirrored ESPHome's rounder
(`rounder_cb` rounds every invalidated area out to its 2 px draw rounding): a rounded repaint
poked a pixel outside its opaque tile, so no object covered it and LVGL drew the background, the
heat strips, the walls, labels and pin discs under every frame. Room-outline containers also
clipped their aligned edge tiles, hiding them from LVGL's cover search. Now tiles and every
repaint inside them are aligned out to `theme::kTileAlign` (8 px, a multiple of any power-of-two
draw rounding up to 8), tiles stay inside the aligned part of the map, and containers hold their
tiles whole; the proxy's draw tasks during animation are images only. Ring tiles are the topmost
objects in the map and already carry the pins, badges and pills under them (captured with the
pins), so nothing LVGL draws sits on top of a ring tile: the condition for presenting a tile
directly to the display without an LVGL refresh (the acceleration work); where two ring tiles
overlap they hold identical pixels in the overlap. **Contrast (owner's note: a red ring on a red
room vanished):** every ring and outline now carries a dark keyline (`theme::kBackground`, 4 px
wider than the stroke, at 200/255 of its opacity) under its colour, composed in the same pass, so
it reads on any fill; golden `pulse-ring-on-red` holds the case. Badges already have a dark rim.
The perf line gains the time spent composing frames (inside LVGL's timer handler, outside the
refresh count) and capturing tiles.
**Amended again after 4d50e76 on the panel:** composing each frame at animation time cost about
16 ms per frame (24 % of all time with only the outlines animating): every step recomposed a
room's whole set of edge tiles with up to eight blended layers and an integer division per layer
per pixel. Now every frame of every tile is composed once, in `prepare_step()` (one frame per
step, after two separate capture steps), and kept; animating is pointing the descriptor at the
next frame. The composer touches only each layer's box and looks alpha up in tables (no division).
After a change under a tile its frames are recomposed while the old set plays, and the new set
replaces it whole. Rings run 50 frames and room outlines 25 steps per 1.6 s cycle (room outlines
now breathe on the rings' 1.6 s cycle, not 2.8 s, so every tile's cycle is the same and a ring
tile's frames show the outline under it exactly; trade). Every phase is a whole number of the
coarsest frames, so overlapping tiles agree. Memory: all frames are kept, within
`ScreenDeps::pulse_memory_bytes` (the component now gives three quarters of the PSRAM left after
a 6 MiB reserve and the bake); frames per cycle are divided by 2 or 4 until every pulsing object
fits, then pulses are admitted in config order while they fit. Edges are cut into pieces of at most
96 px so every tile fits the 128 x 128 a presenter accepts. At most 20 tiles are invalidated per
tick (LVGL keeps 32 areas and repaints the whole screen past that); outline containers report
that their tiles together cover a joined repaint.
**Amended a third time, with the presenter (D-058, merged from the hardware work).** Pulse frames
reach the panel through `Screen::show_due_frames(presenter)`, which the component calls at the
start of every frame slice: from the main loop, outside LVGL callbacks. With a presenter in use
(`set_frames_deferred(true)`) the pulse timer only lists the tiles whose frame changed; each is
presented when `present_check()` allows and otherwise invalidated (at most 20 a call, the rest
wait for the next). Rings run 50 frames per 1.6 s cycle (31 frames/s), outlines 25 steps.
`present_check()` refuses a tile that anything drawn after it reaches into, and the first host
run refused nine frames in ten as `Covered`: edge pieces overlapped at their ends, at corners and
along shared walls, and each room's container overlapped its neighbours' tiles. So outline tiles
are now the cells of a 64 px grid (`PulseLayer::kCellPx`) that some room's stroke passes
through, one tile per cell however many rooms share it, each cut to the aligned box of the
pulsing rooms' strokes inside it, all in one container: no outline tile overlaps another. Where a
ring's tile covers a cell's tile along a whole side the cell is trimmed (the ring's tile already
draws the strokes under it), and a cell wholly under one has no tile; a ring crossing a cell only
at a corner leaves that cell refused, and it falls back. Each room keeps an empty zero-size marker
for its state and colour (`ScreenWidgets::room_pulse`); `outline_pulse` is the container. Rings
come first for memory, as this decision always said: a ring that does not fit takes the memory of
outlines, the last room first, when giving up all of them would make room; they wait and return
when memory frees. **Host:** the proxy runs the present path at the panel's present rate (0.06 ms
plus 0.027 us a pixel, fitted to `tools/bench`: 0.17 ms at 64 px, 0.31 at 96, 0.50 at 128) with
8 MiB for sprites (`host::kPanelPulseMemory`, an estimate below what the panel's boot line should
report). Panel-like soil scene (9 rings, 9 outlines, a quarter of the frames to fit): 100 ms/s,
346 frames a second presented and 31 fallen back; temperature scene 70 ms/s; the example flat
107 ms/s. Without a presenter the same soil scene costs 491 ms/s. The renderer now takes every
tile's frame for one instant (in its single tick at most 20 tiles used to move, so a still could
mix two instants) and uses the same budget; the four goldens with pulses changed for those two
reasons. **Trade:** nine rings at the full 31 frames/s need about 15 MiB; at 8 MiB they get a
quarter of the frames. The perf line shows the divisor (`rate /N`). **Guard:** the proxy fails
when more than one frame in eleven falls back (the edge pieces fell back 163 a second against
18 presented); screen tests that outline tiles never overlap and that deferred frames are
presented without an invalidation, or all invalidated when the presenter refuses.
**Amended after 2aec730 on the panel: corrupt frames.** The owner saw sprite tiles turn into
stripes, wrong colours and pieces of other images, worse the more sprites ran, with `present` on
and off alike, at `rate /2`. Cause: the frame for a moment is (time + phase) mod cycle / frame
time, and a divided frame time did not always divide the cycle: outlines at /2 had 128 ms frames,
12 of them, in a 1600 ms cycle, so the last 64 ms of every cycle asked for frame 12, one past the
end of the set, and the descriptor pointed into whatever memory followed it (rings at /4 the
same). LVGL and the presenter both read it, so it showed on both paths, and what followed a set
changed as sets came and went. Writes were never out of bounds: AddressSanitizer and
UndefinedBehaviorSanitizer over the UI tests, the host tests and the renderer found nothing. Fix:
the cycle is 1584 ms (the spec's 1.6 s, 1 % shorter), rings 48 frames of 33 ms (30 a second),
outlines 24 steps of 66 ms, and divisors 2, 4 and 8, all dividing the cycle (`static_assert`).
Guards, always on: a set is shown only once complete and only by an index inside it, else the
frame is held back and counted (`not ready` in the perf line); every set has 16 canary words at
each end, checked once a second (`canary`, and an ERROR log the first time). **Guard (test):**
every tile walked through 20 s at each divisor and under memory pressure, with heat rebuilds,
layer changes, rings starting and stopping mid-cycle, preparation sliced; after every step each
shown frame must lie inside its own complete set and equal that frame composed again from the
tile's captures, the canaries hold, no frame not yet composed (filled with a marker colour) is
handed over, and no frame is held back. On 2aec730's arithmetic it fails at 1536 ms with a frame
outside its set; a frame corrupted after composing, or one word written past a set, fail it too.
**Memory at the peak (CodeRabbit, same round):** a set is recomposed while the old one plays, so
admission and the rate divisor now use one estimate of the peak (captures, a table per pulse
reaching each tile, every set, and room for one replacement set), and when memory forces a
coarser rate the old, larger sets are given up first (the tiles step aside until recomposed). A
screen test recomposes at four budgets and checks the bytes held never pass the budget.
**Amended by D-082:** with a presenter in use, `show_due_frames()` admits a tile piece to a
present table once checked, and a frame player pushes its frames by the clock from then on
(from a presenter task on two cores); later frames only move the descriptor until the piece is
revoked. The pulse layer revokes a tile's pieces before it moves, re-cuts, hides, re-points or
frees them.

**Amended (D-082 follow-up, 2026-12-03): a 4/3 step.** On the panel (30 plants, 12-18 pulsing)
memory, not the present path, held the rings at `rate /2` (15 frames/s), below the owner's 20.
The ladder is now 1, 4/3, 2, 4, 8 (`PulseLayer::kRateLadder3`, in thirds: 3, 4, 6, 12, 24):
4/3 is 36 ring frames a cycle of 44 ms (22.7 frames/s) and 18 outline steps of 88 ms, at three
quarters of the full rate's frame memory. Both still divide the 1,584 ms cycle and the phase
steps (264 ms, 528 ms: 6 frames each), so overlapping tiles agree as before (`static_assert`
over every step). `choose_divisor()` walks the ladder against the same budget, which is still
set once at boot from measured free PSRAM (`kPsramReserve` and the three-quarter share
unchanged). Frames at 44 ms read the 30 frames/s ring tables at the nearest earlier entry, so the
ring's radius is up to 11 ms behind its exact time (about 0.2 px); outline opacity likewise.
`need_at()` counts each step's frames exactly (48 x 3 / step); the perf line shows the step as
`rate /1.33`, and a log line gives every step's need and the budget whenever the step changes.
**Guard:** `ui_lvgl/tests/screen_test.cpp` "the rate ladder takes 4/3 between /1 and /2" (a
budget between the two needs gives 4/3, 36 distinct whole frames a cycle, none not ready; red
with the old ladder: /2, 24 frames) and `host/tests/present_table_test.cpp` "rate ladder at the
panel's scale" (`plant_rows()`, 18 rings: needs 35,605 / 27,628 / 19,651 KiB at /1, 4/3, /2; a
budget between /1 and 4/3 gives 4/3 with every ring animated). Goldens unchanged.

**Amended (D-082 follow-up, 2026-12-03): tables are held only while their tile is composed.**
The need at every step was a fixed part C (captures at 4 bytes a pixel, a table per pulse
reaching each tile at 2 bytes a pixel, the two staging buffers) plus frames. On the panel C was
about 2.4 MB of a budget of about 11.5 MB, and it grows with every pulsing pin, which is why the
rate stepped down (15 frames/s to 7.5) as more pins pulsed. The tables (a ring's distance table,
a room's coverage and keyline) are read only while a tile's frames are composed: a playing set
never reads them, a kept set (D-071) needs only the list of which pulses reach the tile and in
what colour, and the next build allocates and fills them again anyway (`plan_ring()` cleared and
reallocated them at every build already). **Default:** when the job comes back from the worker,
built or discarded, `collect_job()` frees the tile's tables on the main loop and keeps the lists
(`free_tables()`); the next build allocates them in `submit_job()` as before. Who allocates and
who frees is unchanged (the main loop, never the worker or the presenter task), and nothing reads
a table outside a build: `verify_shown()`, a test check, fills a tile's tables again for its
reference frames and frees them before returning. The worker builds one job at a time, so at
most one tile holds tables: `need_at()` counts every tile's captures and frames, plus the largest
pair of one tile's replacement set and its tables (the old "largest set once more" term, now with
that tile's tables). Its table count now uses the test `plan_ring()` and `plan_cell()` use (some
stroke of the room reaches the tile, not just the room's bounding box), so the need is the exact
peak of a rebuild: before, a ring inside a pulsing room but away from its walls was counted a
table it never got. A table refused at a rebuild starves the tile exactly as a refused set does
(it gives its memory back, steps aside and waits for the next change); that path is unchanged,
since the tables were reallocated at every build before too. Peak memory during a rebuild is
lower than before: the other tiles hold no tables. **Captures stay:** D-071 keeps a set only when
a recapture equals, pixel for pixel, the captures it was built from, so each tile's two captures
are read after the build. Replacing them with a digest would make the keep a hash comparison,
which D-071 rejected (a kept set must be the set that would be built); not done. **Measured**
(`plant_rows()`, 30 plants, 18 pulsing, soil, host): C was 3,681 KiB (staging 60, captures
1,459, tables counted 2,162.5, of which 1,622.5 were allocated and 540 were the bounding-box
overcount); it is now 1,519 KiB held plus 90 KiB of tables for the tile in composition. The
needs at /1, 4/3, /2, /4, /8 went from 35,605 / 27,628 / 19,651 / 11,674 / 7,686 KiB to 33,533 /
25,556 / 17,579 / 9,602 / 5,613 KiB, and the sprites built at 4/3 hold 24,385 KiB instead of
26,008. Read against the panel's boot line at 33 plants (budget 11,765 KiB; /2 12,268 KiB, so
rings at /4), C there is about 2,351 KiB (from the needs at /1 and /2), of which roughly
1.4-1.5 MB would be tables: /2 should need about 10.9 MB and fit. **Not verified on the panel.**
**Guard:** `ui_lvgl/tests/screen_test.cpp` "a built pulse set holds no tables; the need counts
them for one tile in composition" (one ring: the sprites hold staging, two captures and frames,
and the memory port's held bytes agree; the need is that plus one set and one table, and a
rebuild peaks at exactly the need; frames rebuilt from refilled tables equal the first ones; red
before: one table more held), "the need is the exact peak of a rebuild with overlapping rings and
outlines" (red before: the need was 62 KiB over the peak; red with the old ring-room test alone),
"a table the port refuses at a rebuild fails safe as a refused set does", "a reference frame
whose tables the port refuses fails the check and holds nothing";
`host/tests/present_table_test.cpp` "tables held only while composed bring /2 into 18 MiB"
(`plant_rows()` at 18 MiB runs /2 with all 18 rings; red before: /4). Goldens unchanged. The
cell half of the new table count cannot change the need in practice (a cell's set, 24 steps of
at most 64 x 64, is never the largest pair while a ring tile exists); it is there to match
`plan_cell()`.

**Amended by D-085 (2026-12-13): ring frames are stored per piece of a fixed cut, not per
ring tile.** A ring's tile no longer holds a frame set of its own: every pin's tile is cut once,
at construction, into disjoint pieces, each inside or outside every tile, and each piece holds
the captures and frames of its own pixels, composed in the order the tile on top composed them
here. What this decision says of "a ring tile" (its captures, its frames, its recomposition, its
tables) now holds per piece; the tile remains the ring's reach and the unit of visibility (a
ring appears once every piece of its tile shows it). The 2026-08 amendment's "where two ring
tiles overlap they hold identical pixels in the overlap" was never exact (each tile composed its
own ring first, so where two rings cross the two tiles differed) and no longer applies: no pixel
is held twice.

### D-054 The renderer is built to port: one pixel interface, budgets from memory, regions from one table (provisional)

**Question:** a later follow-up ports the renderer to an ESP32-S3 with a 480 x 480 parallel-RGB
panel, about 8 MB of PSRAM, no PPA, no rotation (issue 27). What must hold now so that port is a
new table and an implementation, not a rewrite? **Default (owner's constraints, 2026-11-21):**
(1) every large pixel move (copies, fills, constant-alpha blends, 2x scales of the baked map
and its bands) goes through `hearthmap::ui::Blitter` (`blitter.h`, defined with the
hardware-acceleration work and copied unchanged; `SoftwareBlitter` by default, a PPA one on the
P4 later), and composing a sprite frame (a per-pixel blend from tables, which the Blitter's
operations do not express) goes through `SpriteComposer` (`sprite_composer.h`, plain C++ by
default); both are replaceable without touching callers; (2) memory budgets are parameters, not constants sized for 32 MB:
`ScreenDeps::pulse_memory_bytes` (the component passes an eighth of free PSRAM, 256 KiB to 4
MiB), with graceful degradation past them; later budgets (cached layer images, back buffers)
follow the same rule; (3) screen regions and pulse geometry come from `theme.h` (`kMapRegion*`,
`kPulseRing*`, `kRoomPulse*`), never literals in the sprite or bake code; (4) nothing in the
sprite or bake path assumes software rotation or the P4's orientation: tiles are in LVGL's
logical coordinates, and rotation stays the display driver's business; (5) the proxy's cost
model takes its rates from a table per target (`TargetRates`). **Would change if:** the port
shows a constraint missing here, in which case it is added to this list.

### D-055 Walls and labels are baked into the heat image; every layer's image is kept (provisional)

**Question:** after D-053 the map's remaining per-refresh cost was LVGL redrawing the walls (one
`lv_line` per room) and room labels over the heat image in every refreshed area, and a tab change
still meant a rebuild of about a second behind a hidden map. **Default:** (1) **bake**: at boot,
in `Screen::prepare_step()` slices of 32 rows, LVGL renders the wall and label objects alone into
memory twice, over black and over white (`render_area()` with the map given a white background
for the moment); the render over black is the drawing premultiplied by its coverage, and the
difference gives how much of the image beneath shows. `Screen::bake_rows()` lays that over rows
of a freshly rasterised heat image (one integer blend per pixel), which the device does in its
sliced heat work through `PanelPipeline`'s row hook; when the shown image carries it
(`SourceStatus::heat_baked`), the wall and label objects are hidden and LVGL never draws them
again. Rendering through LVGL was chosen over drawing glyphs and lines ourselves: it is the same
code that drew them before (fonts, kerning, ellipsis, anti-aliasing), so the baked map matches
pixel for pixel within a step of RGB565 rounding (a screen test holds every map pixel within one
step of LVGL's own drawing), and nothing about fonts is duplicated. Memory: 3 bytes per map pixel
(about 2 MB for 920 x 736), within `ScreenDeps::bake_memory_bytes`; without it the objects stay.
(2) **Kept layer images**: `PanelPipeline` takes any number of buffers; the component allocates
one per enabled layer plus one to draw into while 6 MiB of PSRAM stays free. The shown layer is
rebuilt as before; when nothing is pending, a layer not shown whose image is missing or behind
its samples is rebuilt in the background, at most once per `heat_refresh_interval`. A tab change
to a kept image shows it in the same `loop()` call as one repaint of the map (an opaque blit;
the cost model gives about 115 ms with the pins), with no hidden interval; a layer not yet kept
behaves as before (hidden, then revealed in bands). When the bake becomes ready, every kept image
is redrawn once. Pins, value pills and plant discs are not baked: their content follows every
reading, so a baked copy would force a map rebuild per reading; the pulse sprites already copy
them where pulses run. **Trades:** walls that lie on the map's edge lose their outer pixel (the
bake covers the map area only; the golden images differ there and nowhere else by more than a
rounding step); a refresh of the shown layer's image leaves pulse sprites on their old background
for the few slices until they are recaptured, while a layer change hides them until then.
**Guard:** `components/hearthmap/tests/test_cpp.py::test_layer_images_are_kept_and_shown_at_once`
(background builds, instant switches with no rebuild, the bake reaching every kept image;
removing the instant switch or the background build each fails it), the adapted heat-policy
test, and the bake fidelity screen test (skipping the blend fails it). Goldens all change for the
edge-wall pixels. **Would change if:** PSRAM gets tight (fewer kept layers is the first thing to
give), or the owner wants the edge walls whole (bake a 2 px margin).
**Amended after 4d50e76 on the panel:** a heat step of about 61 ms appeared in the perf lines; a
32-row band costs two LVGL renders of 32 x 864 px of walls and labels in one step, the likely
cause. Bands are 8 rows (`MapBake::kBandRows`). A band whose render fails is rendered again, and after three failures
in a row the bake gives up and the objects stay; before, the band was published transparent and
the objects hidden over it (`ui_lvgl/tests/map_bake_test.cpp`).

### D-056 A tap is acknowledged at once; the detail card is cheap to draw; heat slices yield (provisional)

**Question:** on the panel a tap on a pin took 204-408 ms to show anything, because the first
thing drawn was the whole overlay card, and the card's rounded corners and 2 px border are masked
shapes over its whole 660 x 600 area (the proxy's breakdown: the border alone about 220 ms of
the 425 ms modelled to open it). **Default:** (1) a press on a pin shows a ring around it in the
next refresh (core's `hit_test()` picks the pin, as the tap will), before the tap's event has
been applied; a pressed tab pill lightens (`LV_STATE_PRESSED`). Both are a few kpx. (2) The card
is square and opaque, its stroke four 2 px fills; the overlay disc's photo is cut round over the
card colour once per photo, so the disc needs no clipping mask. Modelled opening: 425 -> 193 ms;
what remains is the disc's moisture arc and the text. (3) Heat work runs 8 ms per `loop()` once
the first heat image is up (20 ms before it), so a pulse frame waits at most that long behind it.
The first image took 3.3 s on the panel (4d50e76) when the 8 ms budget started as soon as the
screen ran; the boot budget now lasts until that image is logged.
**Trades:** the card's 20 px rounded corners and the photo's circular clipping by LVGL (now a
pre-cut circle, the same look); a rebuild takes about twice as long in wall time. **Would change
if:** the owner wants the rounded card back (a pre-rendered card background would bring it at
little cost once the overlay is slow nowhere else), or the press ring is unwelcome.
**Amended (D-083):** (1) and (3) stand; the floating card of (2) is gone, and its recipe (square,
opaque, stroke as four fills, the photo pre-cut round) carries over to the sidebar's card.

### D-057 The P4's hardware is used through the Blitter, only where the bench shows it wins (provisional)

**Question:** can the ESP32-P4's PPA, 2D-DMA, GDMA and PIE SIMD speed up rendering, and how
should the code use them? **Measured** (tools/bench/README.md, four firmwares on the panel):
big copies are memory-bound at about 21 Mpx/s PSRAM to PSRAM whatever the CPU does (memcpy,
word loop and PIE alike; PIE is 3x memcpy only on cache-resident blocks); the PPA has 46-95 us of
fixed cost per call; its fill reaches 178 Mpx/s (CPU 25-31), its blend 44 (C 6.3, PIE 14), its
blend engine copies at 45-49 when used as a copy, but its scale-rotate engine manages only 22
(no better than the CPU) and its 2x scale interpolates rather than doubling pixels. **Default:**
`components/hearthmap/ppa_blitter.h` implements `hearthmap::ui::Blitter` (D-054) on the PPA with
thresholds from those numbers (fill from 16,384 px, blend from 4,096, copy from 65,536 through the
blend engine, scale never), destination checks (64-byte aligned buffer start and size, no flash
sources) and a software fallback for everything else. YAML `blitter: software | ppa`, default
`software`; `make_blitter()` gives the software one on any other target or if the driver refuses
its clients. PIE is not used: its blend wins (80 Mpx/s against the PPA's 21-28) only for
cache-resident blocks of 16-byte-aligned rows, and sprites sit at arbitrary x; an S3 port has
different SIMD anyway. **Why:** the gains are real for large fills (layer change background, 6x)
and translucent backdrops (7x), small for big copies (2x), and negative for anything sprite-sized,
so a per-operation threshold, not a blanket switch. **Would change if:** a second bench pass at
the real UI's sizes moves a threshold; or the UI starts blending large aligned blocks, where a
PIE path could be revisited.

### D-058 Small animated tiles may skip LVGL's refresh through a Presenter (provisional)

**Question:** pulses are pre-rendered opaque tiles (D-053), and an LVGL refresh of one small area
costs about 0.66 ms before any pixel (0.49 ms of LVGL's per-area work, 0.17 ms of flush set-up),
so nine rings at 30 fps would spend about a fifth of the loop on overhead. Can a tile frame reach
the panel without an LVGL refresh? **Measured:** rotating a 64 x 64 tile on the CPU into internal
RAM and handing it to `Display::draw_pixels_at` costs 0.17 ms in all (0.08 ms at 32 px, 0.50 ms
at 128), against 0.84-1.23 ms through LVGL. **Default:** `ui_lvgl/include/hearthmap/ui/present.h`:
a `Presenter` port (`NoPresenter` on the host and by default) and `show_tile_frame()`, which
points the tile image's descriptor at the new frame without invalidating, then presents it only
when `present_check()` passes and otherwise invalidates. `present_check()` enforces in code: an
lv_image whose source is that descriptor, RGB565 (tightly packed when written; since D-070 any
even stride of at least w * 2 bytes, because a tile's pieces read their rows out of the whole
tile's frame at its stride, and `show_tile_frame()` hands that stride to the presenter, whose
`View565` always carried one), not inside an LVGL refresh, on
the active screen with no screen-load animation running, nothing hidden, full opacity with no
recolour, and no layered opacity, blend mode or bitmap mask along its ancestry, no image or style
transform, object area exactly the image (no padding, border, other size), wholly inside the
display and every clipping ancestor, no rounded ancestor clipping its corners, no children, and no
object drawn after it reaching into its area (with its extra draw size; any transformed later
object counts as reaching it; the top and system layers count by their children, and by
themselves when styled to draw). Because the
descriptor always points at the current frame, any repaint LVGL does for other reasons draws the
same pixels, so a stale frame never returns. The component's `DisplayPresenter` (YAML
`present: true` + `display_id`, default off) also refuses calls from any task but the one that ran
`setup()` (ESPHome's main loop), tiles over 128 x 128, and a 180-degree rotation. **Tearing:** one
frame buffer, scanned continuously: a 64-px tile write overlaps the scan on about 6 % of updates,
showing one half-old half-new frame for one refresh; LVGL's own flushes carry the same risk.
**Not checked:** an ancestor's post-draw parts (scrollbars, outlines drawn after children).
**Amended by D-082:** `present_check()` walks the whole object tree, and running it before every
push was most of each present's cost on the panel. With a present table a piece is checked once
and admitted; a frame player pushes it by the clock (on a presenter task on two cores) until an
LVGL invalidation or the pulse layer revokes it. The presenter's own-task check now names its
owner task (the presenter task when there is one), and "a stale frame never returns" holds to
within one frame for one frame time (D-082, Trades).
**Rejected:** rotating straight into the DSI frame buffer (measured slower, 0.83 ms at 64 px,
because of per-row cache maintenance, and it needs the panel's private handle); one flush per
refresh for many areas (needs LVGL's direct mode and a different ESPHome flush). **Would change
if:** ESPHome exposes the frame buffer or a cheaper per-area flush.

### D-059 LVGL's draw buffer stays in PSRAM while the hosted Wi-Fi link runs (provisional, amended)

**Question:** does the draw buffer's placement matter? **Measured** (tools/bench/README.md,
Scenes; bench firmware with **no network**): a 256,000 B internal buffer against ESPHome's
default 2 MB PSRAM buffer: full screen 126 ms against 152, a 400 x 300 image 12.4 against 24.3, a
600 x 400 translucent card 42.6 against 64.5, a 100 x 100 ring 2.3 against 3.3; a PSRAM buffer of
the same small size is the worst of all (223 ms full screen). **First default (withdrawn):** the
example set `lvgl: buffer_size: 12%`, which ESPHome turns into a 1/8-screen buffer tried in
internal RAM first (`lvgl_esphome.cpp`, setup). **Found on the panel (2026-11-21):** with Wi-Fi
running, that one line broke the hosted ESP32-C6 link (`esp_wifi_get_mode failed: ESP_FAIL`,
scan timeouts, connect failures, the fallback access point); removing it on the same commit
restored Wi-Fi. The hosted transport's buffers need DMA-capable internal RAM, and the draw buffer
takes 256,000 B of the 576 KiB. **Default now:** the example leaves `buffer_size` unset (2 MB in
PSRAM). ESPHome's option offers only 100, 50, 25 and 12 % (1, 1/2, 1/4, 1/8 of the screen), so no
smaller internal buffer can be tried through YAML; raising `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`
(32,768 by default) is not expected to help, since it shapes `malloc()`'s choice and LVGL's buffer
is an explicit `heap_caps` allocation (read, not tested). **Would change if:** ESPHome lets a
smaller internal buffer be chosen, or the board runs without the hosted link.

### D-060 Neither LVGL's PPA unit nor ESP-IDF 6 is adopted now (provisional)

**Question:** should the project force LVGL 9.6's PPA draw unit on (`LV_USE_PPA`) under ESP-IDF
5.5.6, or move to ESP-IDF 6 where ESPHome enables it? **Found:** under 5.5.6 the only missing
piece is `esp_cache_get_line_size_by_addr()`, which a one-line macro in `lv_conf.h` supplies; it
builds and runs (tools/bench, `lvgl_ppa_unit: true`, which also has to monkeypatch the lvgl
component's define). ESPHome 2026.11.0 accepts `framework: version: 6.0.1`; the full example
(Wi-Fi co-processor, API, display, touch, PSRAM, hearthmap) compiled on it unchanged, and the
bench ran on it. **Measured:** the unit doubles large opaque fills and image blits (fills 31 to
177 Mpx/s, PSRAM images 21 to 49) and cuts the scene repaints by a third, but makes small fills
and images 3-5 times slower (the PPA's fixed cost), draws flash images (the plant photos) at
4 Mpx/s instead of 160, and draws **nothing** for any buffer that is not cache-line aligned, with
no software fallback. Under IDF 6 stock (`LV_USE_PPA_IMG` 0) only fills are accelerated, and with
an internal draw buffer the scenes gained nothing. **Default:** neither. The gains it offers are
had more safely by D-057 (the Blitter where it wins) and D-058 (present). **Risks recorded:** the shim depends on a monkeypatch of ESPHome internals; IDF 6
under the Wi-Fi co-processor path has never run with a network (the bench had none). **Would
change if:** LVGL's PPA unit gains a size threshold, a flash check and a software fallback, and
ESPHome makes IDF 6 its recommended version.

### D-061 The task watchdog outlasts the Wi-Fi co-processor's calls (provisional)

**Question:** the panel reset three times in an hour, each time by the task watchdog, with the
main loop blocked and both cores idle. What must the watchdog's relation to the Wi-Fi link be?
**Found** (the panel's sdkconfig, esp-hosted 3.1.0, ESPHome 2026.11.0): every `esp_wifi_*` call
ESPHome makes from the main loop is a remote call to the ESP32-C6 over SDIO, waiting up to
`CONFIG_ESP_HOSTED_HOST_RPC_TIMEOUT_MS` (5000), and the task watchdog was ESPHome's default 5 s.
One call to a co-processor that stops answering is therefore enough to reset the panel; the first
recorded reset followed three `esp_wifi_get_mode failed: ESP_FAIL` warnings, which is what a
timed-out call returns. A failed call makes ESPHome's wifi code return (`wifi_component_esp_idf.cpp`,
`wifi_mode_` and its callers) and retry on later passes, then fall back to its access point, so a
pass meets a few such waits at most. **Default:** with `esp32_hosted` in the configuration, the
hearthmap component refuses (at `esphome config`) an `esp32: watchdog_timeout` shorter than three
RPC timeouts plus a second, 16 s with esp-hosted's default (`hosted_watchdog_floor_ms()`, reading
a `CONFIG_ESP_HOSTED_HOST_RPC_TIMEOUT_MS` override from `sdkconfig_options` if one is set); the
example sets 16 s. A silent co-processor then costs a stall of up to 15 s, which the stall
monitor (D-062) logs and which ends when the call times out, instead of a reset. The watchdog
still resets a loop stuck for good. **Rejected:** shortening the RPC timeout (calls such as starting Wi-Fi or writing a co-processor
image may legitimately take longer than usual, and nothing found documents their worst case); letting the component set the watchdog itself (it would silently override ESPHome's own
option; a refusal with the fix in the message keeps the setting where the owner sees it).
**Co-processor version:** the panel reports `C6 2.1.10 / host 3.1.0` and logs a major version
mismatch at boot. esp-hosted 3.1.0's migration notes (`docs/migration.md`, Compatibility) list a
3.x host with a 2.x co-processor as back-compatible, with upgrading the co-processor recommended;
nothing found ties the mismatch to the timeouts. Upgrading is an action on the owner's hardware:
ESPHome 2026.11.0's `update: - platform: esp32_hosted` (`type: embedded` with the C6 image's
`path` and `sha256`, or `type: http` with a manifest `source`) exposes an update entity that sends
a co-processor image over the same SDIO link when installed. Risk: an interrupted or wrong image
can leave the C6 unbootable, with Wi-Fi gone until it is flashed over its own serial pins.
**Would change if:** the stall monitor shows the resets are not Wi-Fi calls, or esp-hosted
documents a worst case for its calls.
**Correction (2026-11-21, D-064):** this rule removed the resets; it did not mend the link, and
the text above should not be read as saying it did. The resets were the visible end of a link
that was already dead: the pulse sprites had exhausted internal RAM, so the hosted driver could
not allocate its DMA frames (measured with the D-063 diagnostics). With the reset gone the panel
ran on, quietly, with a dead link. No reset is not a live link. The fix is D-064 and D-065; this
rule stays, because a co-processor call can still time out for other reasons.

### D-062 A stall monitor names the main loop's wait (provisional)

**Question:** a reset with the main loop blocked leaves no trace of what it waited on: the
watchdog's register dump is of the idle task on the other core. **Default:** an always-on
breadcrumb (`loop_breadcrumb.h`): one relaxed atomic store marks where the loop task is
(hearthmap's loop, LVGL rendering, LVGL's flush, a present, each blocking PPA call, or elsewhere:
another component), and hearthmap's `loop()` stamps the time it last started. A small task
(`stall_monitor.h`, 3 KiB stack, wakes every 250 ms) logs at WARN when the loop has not turned for
2 s, at ERROR 0.5 s before the task watchdog is due, and at WARN when it turns again, each time
naming the breadcrumb and how long it has been held. It writes with `esp_rom_printf` straight to
the UART console, because ESPHome prints other tasks' log lines from the main loop, the thing that
is stuck; the WARN lines also go through ESPHome's logger for API subscribers once the loop runs.
The judging is pure and host-tested (`StallJudge`). **Why:** the next hang names its wait, whether
it is a Wi-Fi call (D-061), ESPHome's flush (docs/upstream/mipi-dsi-unbounded-wait.md) or a PPA
call. **Would change if:** ESPHome prints other tasks' logs directly, or gains such a monitor.
**Correction (2026-11-21, D-064):** the hang this was built for was not a blocked call at all.
After D-061 the main loop never stopped turning, so this monitor stayed silent while the Wi-Fi
link was dead from internal-RAM exhaustion (D-063, D-064). It names a wait when there is one;
silence from it says the loop turns, not that the network works.

### D-063 The hosted Wi-Fi link gets a diagnostic build and bisecting switches (provisional)

**Question:** since the sprite builds, the panel's Wi-Fi link through the ESP32-C6 dies a few
minutes after boot and never comes back, with nothing in the log: the main loop keeps running, no
watchdog fires, ESPHome still believes it is connected, and later Wi-Fi calls time out (D-061).
What can say why? **Found** (esp-hosted 3.1.0 host source, ESPHome 2026.11.0): with
`esp32_hosted`'s defaults (`use_psram: false`, `CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL` off) every
SDIO frame the P4 sends, and every frame it reads back out of an RX aggregate, is a fresh
`heap_caps_malloc(1536, MALLOC_CAP_DMA)` (`sdio_buffer_alloc`); when that fails the frame is
dropped and a WARN (DEBUG on one RX path) is logged once per episode. Remote Wi-Fi calls ride the
same TX path, so they time out too. ESPHome compiles ESP-IDF's log at ERROR, so none of it is
printed. `use_psram: true` moves only the staging and aggregate buffers, not those per-frame ones
(`eh_host_port_dma_alloc` ignores `CONFIG_EH_HOST_PORT_DMA_PREFER_SPIRAM`). On our side,
`CONFIG_SPIRAM_USE_MALLOC` (since the first component build) sends every allocation under 16 KiB
to internal RAM first, and the sprite code holds many such `std::vector`s (captures, coverage and
keyline tables of 64 px outline cells, 4-12 KiB each), recomposed whenever a heat image changes;
the present buffer (32 KiB) is internal and DMA-capable by design. ESP-IDF 5.5.6 registers the
P4's PSRAM heap without `MALLOC_CAP_DMA` (`esp_psram.c`), so those frames can only come from
internal RAM, the same RAM the small vectors fill (which is also why `use_psram`'s
`MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA` request cannot succeed here and falls back to internal:
read, not tested). That exhaustion is reachable is shown; that it happens is not.
**Default:** two switches, both off, for flashing one change at a time. `diagnostics: true`
(`hosted_diag.h`) prints every 10 s: internal, DMA-capable and PSRAM heap with the lowest internal
ever, every failed allocation (ESP-IDF's hook), esp-hosted's SDIO packet counters
(`CONFIG_ESP_HOSTED_HOST_PKT_STATS`) and how long each has stood still, one timed Wi-Fi call, a
gateway ping through lwIP, and every 60 s each task's CPU share and stack headroom; it also opens
ESP-IDF's warnings. `pulse_sprites: still | off` keeps the sprites' memory without their
animation, or removes them. **Reading it:** failed DMA allocations and `tx drop` rising with
internal free near its floor is heap exhaustion; `rx in` frozen with no failures is the
co-processor or the SDIO bus; `rx in` moving while `rx out` is frozen is the P4 dropping frames;
pings answered while the Wi-Fi call times out is the RPC path alone. **Not chosen yet:** a fix.
The candidates are esp-hosted's preallocated packet pool (`CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL`,
about 47 KiB taken once at boot), keeping sprite vectors out of internal RAM, and a link watchdog
that reinitialises the transport; each waits on what the report shows. **Would change if:** the
report points elsewhere, or a co-processor firmware update changes the transport's behaviour.
**Found (2026-11-21, `diagnostics: true` on the panel):** heap exhaustion. Internal free fell
from 236 KiB at 44 s to 186 KiB at 54 s, 3 KiB at 64 s and 1 KiB from then on, with the largest
DMA-capable block at 0, just as the sprite build began (374 KiB of sprites in the perf line);
PSRAM had 14 MB free throughout. Failed allocations rose from 72 at 64 s to 2457 at 144 s,
nearly all 1536 B with caps 0x8 (`MALLOC_CAP_DMA`); esp-hosted logged `mempool OOM start (RX)`;
SDIO `rx in` kept counting while `rx out` froze; gateway pings were lost; a Wi-Fi call returned
`ESP_FAIL`. The fix chosen: D-064 (the UI's bulk storage leaves internal RAM, and a guard) and
D-065 (esp-hosted's packet pool). The switches here stay as supported options.

### D-064 The UI's bulk storage goes through one memory port, PSRAM on the panel; below an internal-RAM floor a guard warns and pauses sprite builds (provisional)

**Question:** the pulse sprites exhausted the panel's internal RAM and killed the hosted Wi-Fi
link (D-063, found). How should the UI hold memory so that cannot recur, on this target or the
next? **Mechanism:** with `CONFIG_SPIRAM_USE_MALLOC` (D-037) every `malloc` and `new` of 16 KiB
or less is tried in internal RAM first. The sprite code made its captures, coverage, keyline and
distance tables and frame sets as `std::vector`s, most of them 4-12 KiB for the 64 px outline
cells, and many of them, re-made whenever a heat image changed; they filled internal RAM, and the
P4's PSRAM heap is registered without `MALLOC_CAP_DMA` (ESP-IDF 5.5.6, D-063), so the driver's
1536 B frames had nowhere else to come from. **Measured on the host** (`host/tests/memory_budget_test.cpp`, the
panel-shaped house through every tab, pulses starting and stopping, heat images rebuilt and the
overlay opened, after a warm-up): before this change the default heap rose 8.4 MB above its
baseline, blocks of 16 KiB or less (internal RAM on the panel) rose 1.59 MB, and 4,548
allocations over 1 KiB were made (105.7 MB in all), nearly all from `PulseLayer::capture`,
`add_segment_coverage`, `distance_table` and the frame sets; after it, +2.6 KiB peak, +128 B at
the end, nothing over 224 B. **Default:** (1) `ui_lvgl/include/hearthmap/ui/memory.h`: a
`BulkMemory` port the embedder installs once (`set_bulk_memory()`, refused while memory is
held), process-wide like LVGL, counted (`bulk_stats()`); `BulkBuffer<T>` for pixel-sized plain
data, whose `resize()`/`assign()` return false when refused so the caller degrades;
`BulkVector<T>` (std::vector over a stateless `BulkAllocator`) and `make_bulk<T>()` for the
structures holding them, which report through a failure handler and abort, as `new` does with
exceptions off (D-002). Everything ui_lvgl sizes by pixels, cells or pulses uses them: the pulse
layer itself (its 64 KiB of opacity tables included) and every frame set, capture, table and
container in it; the map bake; the rasterizer's per-pixel room index and bilinear tables; the
leaf images and the overlay's round photo cuts; cell colours (the rasterizer takes a
`CellColours` view, so a std::vector or BulkVector both work). The component installs
`PsramMemory` (`heap_caps_aligned_alloc(..., MALLOC_CAP_SPIRAM)`, never internal) first thing in
`setup()`, and takes its heat images from it too (ESPHome's `RAMAllocator` falls back to internal
RAM; the port never does). The host's port is malloc, and the host App allocates through it as
the panel does. A sprite buffer the port refuses releases that tile (it stops showing rather than
show frames older than its captures) and the tile waits for the next change under it
(`PulseCounters::alloc_failures`). (2) A guard (`internal_ram_guard.h`, pure, host-tested):
once a second the component samples internal free; below `internal_ram_floor` (YAML, default
64 kB, 0 off) it logs a warning at once and then at most once a minute, with internal free, what
it fell from, the lowest ever, the largest DMA-capable block, the failed-allocation tally and
last size and caps, what hearthmap holds in PSRAM and how many sprites it captured meanwhile,
and pauses sprite builds (`Screen::set_sprite_builds_paused()`: sets already built keep playing,
a half-built set is dropped); it resumes above the floor plus a margin (a quarter of the floor,
at least 8 KiB). ESP-IDF has no per-owner account of internal RAM without heap tracing, so the
warning names the victim (the failed request) and hearthmap's own activity, not a culprit. The
boot line and a second line per perf window (`perf mem:`) carry internal free, lowest, largest
DMA block, the port's bytes and refusals and whether builds are paused. (3) The presenter's 32 KiB rotation buffer (D-058,
only with `present: true`) stays internal and DMA-capable on purpose (the panel copy is fastest
from there); it is taken once in `setup()` and never freed or resized, and is the only bulk
block hearthmap keeps in internal RAM. **Left on the default heap,
deliberately:** core's containers (core depends on nothing, AGENTS.md section 4): the config,
readings, view model, heat field and room mask, sized at boot and reused (on the host 71.5 KiB
in blocks of 16 KiB or less at the baseline, most of it config and view-model strings; the heat
field, 110 KiB, and mask, 27.5 KiB, go to PSRAM under D-037's threshold); per-object pointer
lists (a pointer per pin, room or wall) that `ScreenWidgets` hands out as `std::vector`; the
Screen's own `Impl`, maps of photo descriptors and the looks' strings. LVGL's own allocations
on the panel are ESPHome's: `lv_malloc` and draw buffers go to PSRAM first
(`lvgl_esphome.cpp`, `cap_bits`), but after one failed PSRAM allocation ESPHome switches to
internal RAM for good, a trap the floor's warning would show. **Guards:**
`host/tests/memory_budget_test.cpp` (its own executable: it replaces global `operator new`/
`delete` with counting ones; budgets: +16 KiB in use, +16 KiB in blocks of 16 KiB or less, no
allocation over 1 KiB; the port must carry over 1 MiB more than at the baseline; a 64 KiB probe
allocation must be seen). It failed on the code before this change with the figures above.
`ui_lvgl/tests/memory_test.cpp` (the port's contract), screen tests for refusals (every tile
steps aside, no broken frame, back on the next change; removing the release fails it) and for
the pause (removing it fails it), and `test_cpp.py::test_internal_ram_guard` (removing the
margin fails it). **Portability:** nothing in ui_lvgl names a heap; an ESP32-S3 port installs
its own `BulkMemory` (PSRAM if it has some, a bounded pool if not). **Not verified on the
panel:** everything here; the device soak is next. **Would change if:** core's working set takes
an allocator (D-037 could then go), or ESP-IDF registers the P4's PSRAM as DMA-capable.

**Amended by D-085 (2026-12-13):** a refused unit is freed as before, and while a pulse needs it
it is asked again 5 s later as well as at the next change under it; a ring piece is shared, so
its refusal hides every ring whose tile holds it. D-085, "A refused buffer frees the unit", has
the rule and why the kept set of the first round was withdrawn.

### D-065 The component turns on esp-hosted's SDIO packet pool (provisional)

**Question:** should the hosted link take its frames from a pool reserved at start-up rather
than from the DMA heap per frame, and who sets it? **Found** (esp-hosted 3.1.0 host source,
`eh_host_bus_sdio.c`, `Kconfig.host.sdio`, `eh_mempool.c`): `CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL`
reserves, when the transport starts, the RX queue size (20) plus 11 blocks (3 Bluetooth, 3
serial, 5 network) of 1536 B: 47,616 B of DMA-capable (on the P4, internal) RAM, from one
contiguous allocation that asserts if it fails. TX frames and each de-aggregated RX frame then
come from it; when it is empty a frame is dropped until one is freed (it never falls back to the
heap). It is off by default; ESPHome 2026.11.0's `esp32_hosted` does not set it. **Default:** when
`esp32_hosted` uses SDIO (its default transport), the hearthmap component sets it with
`set_idf_sdkconfig_default()`, so a user's own `sdkconfig_options` value still wins;
`dump_config` says whether the build has it. **Why:** it makes the link independent of what
everything else does to internal RAM, which D-064 alone cannot promise (other components, a
future regression), at a fixed and visible cost taken at boot when RAM is plentiful. The
component setting it, rather than asking each owner to, keeps the protection on by default for
anyone using hearthmap with a hosted link; it is still a setting of another component's
library, so it is a default, not a forced value. **Rejected:** `use_psram: true` (moves only
staging and aggregate buffers, and the P4's PSRAM heap has no `MALLOC_CAP_DMA`); raising
`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` (a reserve shared by every DMA user, not the link's
own). **Risks:** a boot where 47 KiB of contiguous DMA-capable RAM is not free when the link
starts aborts at start-up (untested on the panel); a burst
larger than the pool drops frames that the heap might have served. **Would change if:** the soak
shows pool drops, or esp-hosted sizes or defaults the pool differently.

### D-066 The example compiles ESP-IDF's warnings in (provisional)

**Question:** ESPHome compiles ESP-IDF's log at ERROR, which removes esp-hosted's out-of-memory
warnings, so a link dying for want of DMA memory logs nothing (D-063). Should the component force
a level, or recommend one? **Default:** the example's board file sets `esp32: framework:
log_level: WARN`, with the reason beside it, and the component logs a config-time warning when a
device with `esp32_hosted` compiles ESP-IDF's log below WARN (not with `diagnostics: true`,
which opens them itself). It does not set the level: that is the esp32 component's option and
affects every library's output and the firmware's size, so, as with the watchdog (D-061), the
setting stays where the owner sees it. **Trades:** a larger firmware (WARN strings for every
ESP-IDF component) and ESP-IDF warnings in the runtime log that were hidden before. **Would
change if:** ESPHome raises its default, or the warnings prove too noisy to read.

### D-067 Periodic heap checks read counters only; the panel's underruns are counted (provisional)

**Symptom:** after D-064..D-066 the whole screen flashed a uniform light blue for an instant, a
few times about a second apart, then nothing for 30-60 s, on every screen including the boot
"Waiting for time" status, with LVGL idle (0 refreshes, 0 presents) and nothing failing.
**Found** (ESP-IDF 5.5.6 source): `esp_lcd_panel_dpi.c` restarts the frame DMA from its
interrupt at the end of every frame (`mipi_dsi_dma_trans_done_cb`), and its bridge ISR says of
an underrun "the LCD display may already becomes blue"; the bridge's `dpi_rsv_data` (default
0x3FFF, nearly all blue in 10-bit RGB) is what it sends while its FIFO is empty. The message goes
out with `ESP_DRAM_LOGE`, `esp_rom_printf` to the console, so ESPHome's log never shows it.
`heap_caps_get_largest_free_block` calls `heap_caps_get_info`, which for each matching heap takes
the heap's spinlock (`portENTER_CRITICAL_SAFE`: interrupts off on this core) and walks every
block (`tlsf_walk_pool`). D-064's guard did four such walks once a second from the main loop
(internal, DMA-capable internal, DMA-capable, PSRAM), and D-064 itself moved many small UI
buffers into PSRAM, lengthening the PSRAM walk. **Inferred** (not measured on the panel yet): a
walk that overlaps the end of a frame by more than the vertical blanking delays the DMA restart
and blanks that frame. The rhythm is the beat between a once-a-second sampler driven by loop
ticks and the panel's frame clock: while their phase drifts through the danger window
consecutive samples hit, a second apart; then they drift out. **Default:** the once-a-second
check reads `heap_caps_get_free_size` and `heap_caps_get_minimum_free_size` only (per-heap
counters, no lock), which is all the internal-RAM floor needs; the perf mem line reuses that
sample and says "largest DMA block not probed"; walks remain at boot, in the rare low-RAM warning
with `heap_probe: walk`, in `diagnostics: true`'s 10 s report, and on the PSRAM-exhausted abort
path. The perf mem line adds the longest heap sample of the window (`heap probe max N us`) and
the DSI underruns counted in it, by a tap on the ROM console's second channel that matches the
driver's message (`dsi_underrun_tap.h`; off when a secondary console owns the channel).
**Bisecting switches** (one flash each; defaults as shipped): `heap_probe: walk` (the old walks,
should bring the flash back), `heap_probe: off`, `hosted_packet_pool: false` (D-065 not applied),
`ui_storage: system` (D-064's port not installed; the UI back on malloc). **Rejected:** keeping
the walks at a lower rate (still a dice roll per sample); a second interrupt on the DSI bridge
to count underruns (the driver's is not shared). **Would change if:** the panel shows underruns
with `heap_probe: counters` (then the cause is elsewhere: PSRAM bandwidth, another
interrupts-off section), or `heap_probe: walk` does not bring them back.
**Correction (2026-11-22, D-068):** the underrun count described above never worked on the
panel (boot said "DSI underrun counter: unavailable", every perf line "not counted") and has
been removed. The perf mem line keeps `heap probe max`; underruns are not counted.

### D-068 DSI underruns are not counted; the console tap is removed (provisional)

**Question:** the D-067 tap (a putc hook on the ROM console's second channel, matching the DPI
driver's "underrun happens") did not install on the panel. Make it work, or remove it?
**Found** (ESP-IDF 5.5.6 and ESPHome 2026.11.0 source): the driver's line is
`ESP_DRAM_LOGE`, which under log v1 (the example's `CONFIG_LOG_VERSION_1`) is `esp_rom_printf`,
gated at run time by `esp_log_get_default_level()`. On the ESP32-P4 `esp_rom_printf` is the ROM's
`ets_printf` (`esp32p4.rom.api.ld`); `ESP_ROM_HAS_OUTPUT_TO_CHANNELS_FUNC` is not set, so the
characters go through the ROM's own channel pointers, and whether the ROM's `ets_printf` calls
channel 2 is stated only in a header comment (`rom/ets_sys.h`), with no source to check. Which
port channel 1 writes to follows the primary console: ESPHome sets
`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` when `logger: hardware_uart` is USB_SERIAL_JTAG (the P4's
default), and otherwise leaves ESP-IDF's UART0 and turns on the USB-Serial-JTAG *secondary*
console (`require_usb_serial_jtag_secondary()`), which compiled the tap out altogether
(`CONFIG_ESP_CONSOLE_SECONDARY_NONE` unset). The example's build has the USB-Serial-JTAG primary
console and no secondary, so its tap would at least have tried; on the panel the install-time
self-check saw no characters pass, and nothing in the source says why. **Default:** removed,
with its option (`dsi_underrun_counter`, never released), the phrase matcher and their tests.
The perf mem line no longer has an underrun field; `heap probe max` stays. To see underruns,
watch ESP-IDF's primary console, where the driver's own line appears (components/hearthmap
README). **Why:** making it work rests on undocumented ROM behaviour and on the owner's logger
port, and would add an interrupt-context hook on every console character; a field that says
"not counted" on every panel it has run on is a claim with nothing behind it (AGENTS.md
principle 1). The flash itself is answered by D-067's counters-only probing (gone on the panel,
2026-11-22, by eye). **Rejected:** a second interrupt on the DSI bridge (the driver's is not
shared, D-067); polling the bridge's raw interrupt status from a task (the driver's ISR clears
it first). **Would change if:** ESP-IDF's DPI driver gains an underrun callback or counter.

### D-069 Pure computation may run on a worker, behind a port with one hand-off rule (provisional)

**Question:** on the busiest tab (main, 3bcd667, 64 min soak) the main loop ran 39-45 times a
second against 62 idle, heat slices took up to 28 ms each, and sprite preparation ran one unit
per loop pass, so after a heat image every tile took about 43 s to recompose: longer than the
15 s heat interval, so the tab never settled. The ESP32-P4 has a second core the loop does not
use. How may work move there without making the UI depend on two cores or on ESP-IDF?
**Default:** `ui_lvgl/include/hearthmap/ui/worker.h`, a `Worker` port with a fixed number of
lanes (sprites, heat), each holding one `WorkJob` that runs in bounded `step()`s. The lane logic
(submit, cancel, poll) is portable C++17 atomics in ui_lvgl; a platform supplies only a thread
and its wake-up. `InlineWorker` runs one step per `poll()` on the caller: the host's worker, a
single-core target's (an ESP32-S3 port must not need a second core), and the panel's with the
worker turned off. **The hand-off, the one rule every client follows:** while a lane is queued,
the job and everything its caller lent it belong to the worker, and the main loop neither reads
nor writes them (sizes set before submitting, which the worker never changes, excepted); the
worker touches nothing else. `submit()` publishes with a release store, the worker's last step
with a release store of Done, `poll()` reads both with acquire loads, so a job's writes are
visible once `poll()` says Finished. `cancel()` only asks: the job is stopped between two steps
and still comes back through `poll()` before anything lent is freed or reused, and a client
whose inputs changed meanwhile discards the result by its own generation counter. A job never
touches LVGL (not thread-safe) and never allocates through the memory port (D-064's port
allocates from one task): its caller sizes and allocates every buffer before submitting. No lock
is held while a step runs, and no interrupts are disabled: lane states are atomics (and there is
no atomic read-modify-write in the worker at all: every counter has one writer, the worker
thread when threaded and the main loop when inline, so it advances by a relaxed load and store;
an inline worker living in PSRAM inside a PulseLayer raises no question about atomic RMW on
external memory), and the
thread's wake-up is its only blocking primitive. **Guard:** `ui_lvgl/tests/worker_test.cpp` on
a real `std::thread` (`worker_thread.h`, header-only, never in the library): every write
visible after 200 hand-offs, a job cancelled while building returned before its buffer is
rewritten, two lanes side by side; a mutant `poll()` that reports Finished while the job is
still queued fails three of its four threaded cases. CI's `tsan` job runs every `worker:*` case
under ThreadSanitizer; with the lane's release/acquire weakened to relaxed it reports 14 races.
**Would change if:** a client needs more than one job in flight per lane.
**Client: pulse sprites** (`PulseLayer::Job`, `ScreenDeps::worker`). Captures stay in
`prepare_step()` on the main loop (they render through LVGL); everything after them, the
distance and coverage tables and every frame of the set, is the job. At submit the tile's two
captures and its lists of tables are swapped into the job (their reserved capacity travels with
them, D-064), every table and the new set are allocated, and what the main loop may change
meanwhile is copied in (room colours into each table's entry, the frame rate, the tile's size
and place). Every opacity table is now filled at construction instead of lazily, since the job
reads them. Everything that used to drop the set being built (a change under the tile, a
release, a pause, a coarser rate) bumps the tile's generation and cancels the lane; back from
the worker, the captures and lists return to the tile and the set is adopted only when it ran
to the end for the generation the tile still has, else freed. Without a worker the job runs a
step per `prepare_step()`, as before (the goldens and every earlier sprite test run that way,
unchanged). **Guard:** `ui_lvgl/tests/screen_test.cpp`, "a set whose tile changes while it is
out is discarded, never adopted" (a test-driven worker: cancelled while out; finished and then
made stale before it is polled back, which adopting regardless of generation fails; a pause),
and "worker: every shown pulse frame is whole when sets are built on a second thread" (the
20 s walk of D-053's guard with a real thread, every frame checked after every step, under
ThreadSanitizer in CI: clean); `host/tests/memory_budget_test.cpp` runs its walk again with a
thread worker, with the same default-heap budget (jobs allocate nothing).
**Client: heat images** (`PanelPipeline::HeatJob`, `PanelPipeline::set_worker()`). A rebuild's
units (field rows, cell colours and the rasterizer's preparation, image rows with the row
hook) are the job; `heat_step()` hands rebuilds over and adopts them, and with a threaded worker
returns at once, so the main loop never runs or waits on a heat unit. While the job is out its
working state (the samples it draws, the field, the cell colours, the row counters and the
target buffer, which is never the one shown) is the worker's, and the main loop starts no other
rebuild: a layer change restarts by cancelling the one in flight and starting the new one once
it is back; giving way cancels; a rebuild that comes back cancelled, or no longer wanted, is
discarded. No generation counter is needed on this side (one was written and removed in review):
since no rebuild can start while another is out, the one that comes back is always the one in
flight, and whether it is still wanted decides. The sprite side keeps its per-tile generation,
because there a tile's inputs change while its set is out. The cell colours are sized when a rebuild starts, on the main loop, so nothing in
the job allocates. The row hook (the map bake, D-055) runs on the worker: `set_row_hook()` takes
a `ready` check asked on the main loop at hand-over, and the hook is used for that rebuild only
if it said yes; the bake's buffers never change once it is ready, so the hook reads nothing
being written. Without a worker the units run inline as before, and every earlier pipeline test
passes unchanged. **Guard:** `components/hearthmap/tests/test_cpp.py::
test_heat_rebuilds_on_a_worker_thread_match_inline_and_cancel_cleanly`: the same images, pixel
for pixel, as the inline path; every band drawn off the main thread with the worker and on it
without; a soil tab chosen while humidity's first image is on the worker cancels it (counted)
and publishes soil's image. Built with `HEARTHMAP_TSAN=1` it runs under ThreadSanitizer (CI's
`tsan` job): clean; with the restart not waiting for the cancelled job it reports a race in
`begin_heat_field`.
**On the panel** (`components/hearthmap/task_worker.cpp`, YAML `worker`, default `true`): a
FreeRTOS task, priority 1, pinned to the core `setup()` is not running on, with a 16 KiB
internal-RAM stack (the one internal allocation the worker makes; never PSRAM, since flash and
OTA writes disable the cache). Sized at about four times the largest step frame read from the
code (a frame's two layer arrays, about 2 KiB; a heat unit's `Prepared` temporary, about 1 KiB;
the saved FPU and PIE context), not measured: `stack free` on the perf line is the measurement.
It was 8 KiB until review asked for more margin, since an overflow panics on every boot. The
task is created only if free internal RAM stays at or above the internal-RAM floor plus its
margin afterwards (`InternalRamGuard::affords()`, a counter read); otherwise the worker runs
inline and the boot log says why. At the last soak's figures (350-357 KiB internal free, floor
64 KiB plus 16 KiB margin) it has about 260 KiB to spare. It
waits on its task notification, runs queued lanes a step at a time, and gives its core away for
a tick after every 10 ms of continuous work so that core's idle task still runs. `worker:
false`, a single-core chip, a stack the floor cannot afford, or a failed task creation run the
same jobs inline; nothing requires a second core (the ESP32-S3 port, D-054). `worker: false`
bisects the threading only: inline is not the pre-D-069 code. Kept sets (D-071), tile pieces
(D-070), the jobs' step structure (the uncomposed fill and each table are steps of their own)
and the heat row hook decided at hand-over are the same with or without it; to compare against
the code before them, flash 3bcd667. A third perf line, `perf work:`, says where
jobs run, the worker's busy time, jobs completed and cancelled, its stack never touched, and the
window's sprite sets built, kept (D-071) and discarded. **Not verified on the panel:** all of
it; the task code has not been compiled here (the firmware build is the owner's). What would
show it working: `perf work: worker core N` with busy time rising after a heat refresh, `hm
heat` and `prepare` in the first perf line falling to the cost of hand-overs and captures, and
the loop rate rising towards its idle 62/s; `stack free` well above 0. What would refute it: the
loop rate unchanged (the cost was elsewhere), `cancelled` close to `jobs` (work thrown away
faster than it lands), or blue flashes or Wi-Fi drops appearing with `worker: true` and not
with `false` (PSRAM bandwidth taken by the second core).
**Since D-082** the worker's core also runs the presenter task (priority 2, above the worker),
which pushes pulse frames; the worker's own rule is unchanged.

### D-070 A pulse tile overlapped by a later one shows through pieces of itself (provisional)

**What happened:** D-058's `present_check()` refuses a tile that anything drawn after it reaches
into, and D-053's outline cells avoid each other but not the rings: a ring's tile drawn after an
outline cell, or after an earlier ring, crossing it at a corner (where trimming cannot make it a
rectangle) left that tile refused, so every one of its frames fell back to an LVGL refresh. On
main the soak showed none, but after the owner's floor plan changed (rooms sharing long walls,
more adjacent rooms pulsing, pins near room edges) the panel showed `present 3529 / fallback 228
(covered)` in a 5 s window, the loop at 22/s and LVGL at 16 % (one observation about 70 s after
boot, not a soak). The host reproduced it: `edge_heavy()` (panel-like with its plants 14-26 px
from walls) fell back 22.8 frames a second, every one `Covered`, from four tiles: two rings
cornered by a later ring, two cells cornered by a ring; panel-like itself fell back 26.6/s and
the example flat 7.6/s, all `Covered`. **Default:** a tile shows through up to four pieces, each
an lv_image whose descriptor points into the tile's own frame at its offset, with the tile's
stride (`PulseLayer::Piece`). Whenever visibility changes, each shown tile is cut to its area
less the areas of the shown tiles drawn after it (later rings for a ring, any ring for a cell):
no two shown pieces overlap, so none is ever covered by another, and nothing is lost, because
the later tile composes the earlier one's pulse where they overlap (D-053). Without a presenter each shown piece is one invalidated area, so the
pulse clock's limit of 20 areas a tick counts pieces, not tiles (review: a tick asked for 21 in
a test scene); a tile whose pieces do not fit waits a tick with its frame unchanged. Cutting moves
objects and descriptors only: frames are composed for the whole tile as before, so a cut costs
no recompose and no memory. A cut that would need more than four pieces keeps the tile whole, and
it then falls back as `Covered`, as before: correct pixels (LVGL repaints it), the old perf cost.
Only tiles a later tile can overlap get the extra images, made
at construction. `present_check()` now accepts a stride of at least w * 2, and
`show_tile_frame()` passes it to the presenter (whose `View565` always had a stride). **Trades:**
more, smaller presents where tiles meet (four in the worst case instead of one plus a fallback);
a piece's descriptor claims `stride * h` bytes, as LVGL requires, which for a piece on the
bottom row of the last frame runs up to its x offset past the frames. That claim is kept true
(review): every frame set is allocated one tile row longer, after its trailing guard words
(`FrameSet::pad`, counted in the memory estimate), and `verify_pulse_frames()` recomposes every distinct
frame its pieces point at (they can differ for a moment when one piece waits on LVGL's area limit),
and checks each shown piece's claimed span, from the set's last frame, against the allocation (screen test "a piece
low in its tile claims no memory past its frame set" failed before the padding). **Found while building it:** an lv_image reads its source's size
when the source is set, not when it draws, so a piece re-cut while showing drew its old size,
centred (three goldens showed it); the source is set again after every re-cut, and
`verify_pulse_frames()` checks each shown piece's image size against its descriptor. **Guard:**
`host/tests/perf_proxy_test.cpp`, "pins next to walls of pulsing neighbours present without
covered tiles" (0 covered; 228 in 10 s with the cut switched off), and every proxy scene now
falls back 0 times; `ui_lvgl/tests/screen_test.cpp`, "a tile overlapped by a later one shows
through pieces" (shown pieces disjoint, the earlier tile's area wholly drawn, 3 s of frames all
presented, the tile whole again when the later ring stops; with the cut off it fails on overlap
and 90 covered frames, with the source not set again after a re-cut it fails on size). Goldens
unchanged. **Would change if:** the device still shows covered fallbacks (then name the object
drawn after the tile: `present_block` in the perf line says only the reason).

**Amended by D-085 (2026-12-13):** ring tiles still overlap one another (that overlap is where a
piece has several covering rings), but no ring tile is an image any more: the rings are drawn by
the pieces of a fixed cut of the tiles, disjoint by construction, so a ring piece is one image
and never cut. The pieces of this decision (views into one frame at an offset, with the unit's stride,
`FrameSet::pad`) remain for outline cells, which are cut against the tiles of the rings shown;
a cell's views can still be partly covered by a ring crossing it at a corner, as before.

### D-071 A recaptured sprite whose scene did not change keeps its frames (provisional)

**What happened:** every heat image (at most every 15 s on the shown layer, `heat_refresh_interval`)
marks every sprite for recapture and, until now, for a whole new set of frames: on the busiest tab
about 43 s of one-unit-per-pass preparation on the panel (3bcd667), so the tab never settled,
and `prepare` cost 84-230 ms of main loop per 5 s window (372 ms in the 2026-11-22 observation
of the new floor plan). Interpolation is room-local (core's heat field, D-005), so a changed
reading changes the heat only in its own room, and a pin's pill only the tiles it reaches: most
sprites' backgrounds are pixel for pixel what they were. **Default:** captures go to two staging
buffers (the largest tile's size, taken once); after the second, if the tile's playing set was
built from captures equal to them, with the same pulses reaching the tile in the same order and
colours and at the same rate (exactly what `plan_ring()` / `plan_cell()` would list), the set
stays: nothing is allocated or composed, and the tile steps back in at once. Otherwise the
staged captures are copied to the tile and the set is built as before (D-069). A tile whose last
build was discarded holds captures newer than its playing set and never keeps on that basis
(`captures_match`). The comparison is exact (every pixel, every input), not a hash, so a kept set
is the set that would have been built (principle 1). **Cost:** 2 x (largest tile) x 2 bytes of
staging (64 KiB at 128 x 128), counted in the sprite budget (`need_at()`, `bytes_in_use()`) from
construction, and asked for again at the next capture if the port refused it then (review), two compares of the tile per recapture, and a copy of the captures
when they differ. **Guard:** `host/tests/perf_proxy_test.cpp`, "a heat refresh that changes
nothing under the sprites settles at once": panel-like, soil, 78 tiles: 155 preparation steps
(two captures each), 78 sets kept, 0 built; with the keep switched off, 877 steps and 78 sets
built. Its positive control moves every reading and sees all 78 rebuilt. Screen tests whose
point is "everything under the sprites changed" now really change the heat image (`Rig::new_heat()`);
they had relied on any invalidation recomposing. **Would change if:** the device shows most
recaptures differing anyway (then compare per row band and recompose only the changed rows).

**Amended by D-085 (2026-12-13):** captures, staging and the keep are per unit, and the ring units
are now the pieces of D-085's fixed cut (staging is the largest piece or cell, never larger than
the largest tile was). The keep compares exactly as before: a piece's set stays when its staged
captures equal those its set was built from and plan_piece() would list the same pulses, in the
same order and colours. D-085 adds the same comparison, without a capture, when a ring starts or
stops: a piece whose list would not change is kept and marked current.

### D-072 Delta frames and a per-tile rate are not built now; the perf line's own cost is measured (provisional)

**Question:** a proposal for "sprite engine v2" (2026-11-22) also listed delta frames (each
frame stored as changed spans against one base tile), a rate divisor per tile instead of one
for all, and a cheaper or rarer perf line (suspected of an 80 ms loop gap once a window). Do the
code and the numbers still justify them? **Found:** (1) *Delta frames.* The host measured them
(panel-like, soil, every frame diffed against its tile's capture with the pins, spans with gaps
under 4 px merged and 6 bytes of header each): at the full rate a ring's set is 1.28 MB as full
frames against 310 KB as deltas (9 rings: 11.5 MB against 2.8 MB), an outline cell's 71 KB
against 28 KB; each delta-framed tile would also need a live frame (one more tile of memory) to
point LVGL and the presenter at. But on the panel memory is not what binds: the 64-minute soak
of 3bcd667 ran at `rate /1` with 2.9-5.9 MiB of sprites, inside a budget of three quarters of
the PSRAM left (D-053). And showing a delta frame is a copy (restore the last frame's spans from
the base, write the next frame's) of a few thousand pixels per frame on the main loop, at about
21 Mpx/s for PSRAM copies (D-057), against today's pointer move: about 0.2 ms per ring frame,
tens of milliseconds a second at 300-600 frames a second, spent on the loop the owner wants
faster. Moving that copy to the worker means a second live frame per tile and a frame-by-frame
hand-off, for a memory saving the P4 does not need. The owner trades memory for speed. (2) *A
divisor per tile.* The soak showed `rate /1` throughout: no ring was halving any other, so there
is nothing for it to fix on this panel. (3) *The perf line.* No host measurement can show a loop
gap from ESPHome's logger, so the line is not made rarer on a suspicion. **Default:** none of the
three is built. The perf work line (D-069) adds `perf log <us> us`: how long the previous
window's three lines took to format and log, timed in the main loop, so a gap that matches it can
be read off the panel. **Would change if:** the ESP32-S3 port (about 8 MB of PSRAM, issue 27)
needs the memory (then deltas, with the copy on that target's main loop or in its inline worker,
and these numbers); the panel shows `rate /2` or coarser on a real tab (then a per-tile rate);
`perf log` shows a cost near the gap (then log less often, or only with `diagnostics`).

### D-080 The map is turned once, by core, as the config is loaded (provisional)

**Question:** the owner's panel hangs so that the floor plan, drawn in its own frame, looks
turned relative to the house, and the panel may move later. Where does a rotation of the whole
map live? (Numbered from D-080 to avoid colliding with other PRs written the same night.)
**Default:** one optional field, `canvas.map_rotation`: `0`, `90`, `180` or `270` degrees
clockwise as seen on the panel, default `0` (schema, `config.h`). Rooms and pins stay stored in
the plan's own frame; `canvas.map_area` stays canvas space, the on-screen rectangle, so at 90 or
270 it carries the plan's proportions swapped. Core's `validate()` refuses any other value
(D-017) and judges rooms and pins in the stored frame, the frame the editor checks too, so the
two give the same verdicts at any rotation (D-040, D-048). Core's `apply_map_rotation()` turns
every vertex and pin position ((x, y) -> (1 - y, x) per quarter turn, `rotate_map_point()`) and
sets the field to 0; every `ConfigSource` calls it once after `validate()` accepts the config
(the host's JSON source, the generated tables' `load()`, and the device's stepped boot, which
validates with `ConfigValidator` and never calls `load()`). Everything downstream (heat field,
room mask, view model, hit-testing, ui_lvgl, sprites, the baked walls and labels) sees the
panel's frame and was not changed; text is never turned, because ui_lvgl draws labels and pin
icons upright wherever they land. The ESPHome codegen emits the field as written and turns
nothing: rotating at build time would put a second implementation of the turn in Python and
leave core unable to check the value, which is the D-017 split this repo avoids. The editor
turns only what it draws (`editor/src/lib/rotation.ts`: the same arithmetic as core, checked
against core's cases), turns pointer positions back before any edit writes them, and turns its
preview's config like core does; "Rotate plan" is one undo step that also refits `map_area` to
the turned proportions. Like the editor's other copies of core rules (D-040) this is display,
not enforcement. **Why:**
the property asked for is that rotation is how the map is viewed, changed in one place: one
field, never baked into coordinates. Applying it at the source boundary, in core, keeps one
implementation and one enforcement point and leaves every consumer untouched. **Rejected:**
a rotation inside `to_canvas()`/`to_map()` (the heat grid, the room mask and the rasterizer all
walk map space in canvas-aligned rows and columns, so each would need its own turn); rotating
in the editor's export (bakes the turn into every coordinate, the opposite of the ask);
arbitrary angles (labels, the heat grid and the rectangular map area are axis-aligned).
**Costs:** each turn rounds 1 - v once (four turns are exact on dyadic values and within 4e-16
otherwise), so a pin or vertex exactly on an edge can land a rounding error to its other side,
and the half-open edge rule assigns left/top and right/bottom edges differently once turned;
validate()'s plan-frame verdict is the one that counts. **Would change if:** the panel gains
free rotation or zoom/pan (then a view transform replaces the map area, D-001).

### D-081 Plant history: the panel remembers a week, seeded from Home Assistant at connect (provisional)

**Question:** the overlay's sparkline had no source (D-031). Where does a plant's recent
moisture come from, and what does the panel hold? (Numbered after D-080; PR 36 holds
D-069..D-072.) **Default (the owner's choice: "panel remembers, seeded from Home Assistant"):**
(1) **Core** (`history.h`): a `HistoryRing` per plant and soil pin over storage the embedder
owns: 336 buckets of 30 minutes (7 days) plus the bucket in progress, one byte each, the
moisture fraction (1 - thirst, against the pin's own calibration) in steps of 1/250, 255 for no
data; both sizes are constructor parameters (an ESP32-S3 port can pass fewer buckets or longer
ones). **Bucket rule: the mean**, of observations made at a fixed cadence (the panel observes
every plant once a minute from its current readings), which makes it the mean of once-a-minute
samples, close to the time-weighted mean of the reading as it stood: the quantity Home
Assistant's statistics record, so seeded and observed buckets mean nearly the same thing.
**Corrected (PR 37 review):** "the same thing" overstated it. The panel converts each sample
(calibration, clamped to the span) before averaging; the Recorder's mean is of raw states,
converted after. They agree while readings stay inside the calibrated span and differ when
readings cross its ends; and once-a-minute samples only approximate a time-weighted mean. "Last value" was rejected: it depends on when a bucket happened to
close and does not match the seed. Observing on every state update was rejected: Home Assistant
pushes a state only when it changes, so a steady plant would leave every bucket a gap. Only
Fresh readings are observed (`assess()`), and on the panel only while Home Assistant is
connected: a reading inside its `stale_after` would otherwise stay Fresh through an outage and
be recorded as a flat line the seed cannot repair (it fills only empty buckets), so while
disconnected the rings only advance. **Limit (PR 37 review):** "connected" is ESPHome's "an API
client with a state subscription is connected", exact only when Home Assistant is the only such
client (D-046's known limit). With another native-API client subscribed to states, a Home
Assistant outage still reads as connected: re-stamped readings stay Fresh and are recorded as
flat lines, and the seed, which fills only empty buckets, cannot replace them when Home Assistant
returns. A bucket with no observation stays a gap; a clock stepping
back within the window rewrites nothing (observations wait until time reaches the present
again, at most that long); a step back of more than the window (a clock that was far ahead,
corrected) clears the ring so it works again at once; a forward jump or silence longer than the
window clears it. `build_view_model()` takes a
`HistorySource` and fills `ViewModel::overlay_history` for the open pin: the window completed by
`now` reduced to the UI's columns (the mean of a column's buckets, or the bucket under a
column's centre when there are more columns than buckets), a vertical scale holding the samples
and the band (at least 10 %, padded by a tenth), and the happy band the overlay's bar marks.
Fewer than two completed samples: "No history yet". Its columns live in `ViewModel`, reserved
once and kept, not in `OverlayView`, which closing the overlay frees (D-022; host.memory failed
on 1168 B blocks while they did). (2) **UI**: a 584 x 72 opaque RGB565 image drawn by integer
code into a buffer from the memory port (card colour, the band as the bar's green at 35 %
blended in advance, a two-row line broken at gaps), on the 8 px grid with a cover check (D-053),
redrawn only when the series changes: never animated. (3) **Seed**: at each native API
connection (15 s after it, so Home Assistant has subscribed to actions), the component sends one
`recorder.get_statistics` action per plant, one at a time (fields: `statistic_ids` the plant's
moisture entity, `start_time` the hour at or before now - 7 days in UTC, `end_time` an hour
more than the window after it, `period: hour`, `types: mean`; `build_seed_request()`, pinned by
a test), with `wants_response` and a constant `response_template` that turns the reply into
"hm1 <statistic id> <start epoch>:<mean> ..." keeping only the newest 170 rows, so the reply
stays under about 3 KiB whatever the panel's clock says (the API takes 32 KiB on the ESP32; an
unbounded reply over that would fail the connection on every reconnect). No round starts without
a valid clock. A reply naming another statistic, and rows outside the window, seed nothing.
Statistics are assumed to be in the sensor's current unit, the same as its readings (Home
Assistant converts them to the statistic's unit, which follows the sensor's; a unit changed
since would mix scales until the old hours age out).
Each hourly mean seeds the hour's two buckets where they are still empty: observed data always
wins, and a reconnect fills the gap an outage left. Each request waits at most 20 s. **Failure
behaviour:** a refused action (an error from Home Assistant, such as a field its schema rejects) or a reply with
no rows (the sensor has no `state_class`, so no statistics) leaves that plant unseeded and logs
one warning naming it; an unreadable reply delivers nothing (the parser checks every token
before it hands over any; tokens are separated by single spaces exactly). No reply in time
ends the round with one warning listing the causes: the device option "Allow the device to
perform Home Assistant actions" is off (Home Assistant then raises a repair issue and replies
nothing, `esphome/manager.py`), the action was sent before Home Assistant subscribed to actions
(ESPHome drops it with its own warning), or the action failed in Home Assistant with an error
its handler does not catch (no reply either). Asking for the other plants would likely wait as
long again for each. A request that cannot be built (a clock beyond year 9999) is not sent and
not waited for. Without the option the panel works as before:
each ring fills from live readings, a sparkline appears within about an hour of boot, and a
reflash starts empty. `history_seed: false` compiles the request out. Nothing blocks the loop: the request is a
handful of constant strings, and the reply's one string is parsed in place. **Memory:** samples
337 B per plant in one PSRAM block from the component's port (`psram_memory()`, never internal
RAM, whatever `ui_storage` says): 5,392 B for 16 plants. Internal RAM: each pin's ring header
(about 48 B on the ESP32) and the overlay's 584 columns (1,168 B, once). The reply's JSON is
parsed by ESPHome into PSRAM (its json allocator and receive buffer both try PSRAM first).
**Rejected:** panel-only memory (empty after every reflash or power cut, and a week to fill);
Home Assistant template sensors or a statistics helper per plant (configuration on the Home
Assistant box for every plant, outside this repo and the config file); 5-minute statistics
(13 times the reply for a week); Home Assistant's state history (its `history` integration
registers no action in 2026.11.3, only websocket and REST APIs, and the device can only call
actions). **Verified:** the
ESPHome 2026.11.0 API source (request fields, the response callback, the defines a C++ caller
needs: `USE_API_HOMEASSISTANT_SERVICES`, `..._ACTION_RESPONSES`, `..._ACTION_RESPONSES_JSON`,
plus the `json` component); Home Assistant 2026.11.3's source for the action (schema, response
shape, admin service with no user on the device's call) and for the integration's handling
(the template rendered in strict mode with the response as `response`, the result wrapped as
`{"response": ...}`); the template rendered by Jinja2 3.1.6 in a sandbox like Home Assistant's
(`test_cpp.py`). **Not verified:** any of it against a live Home Assistant, or on the panel.
**Costs:** ESPHome's API server drops a reply callback only when a reply with its call id
arrives (`api_server.cpp`, `handle_action_response`): not on a timeout, a disconnect, or an
action it dropped before Home Assistant subscribed. **Corrected (PR 37 review):** this said the
seeder reused an unanswered request's call id for the next round's first request, "when a reply
to the old request can no longer arrive". That was wrong: Home Assistant's ESPHome client object
survives a reconnect (`manager.py` keeps one `cli` and sends replies through it), so a slow
request's reply can arrive on the new connection and was taken for the newer request, which then
lost its own reply. Now every request gets a fresh call id, and the seeder bounds the callbacks
left registered: at most four unanswered at once (`HistorySeeder::kMaxOutstanding`); with four
waiting, a round asks nothing and logs why, and any late reply frees one. Each is one entry in
ESPHome's vector, a call id and a `std::function` (about 20 B of internal RAM on the ESP32; the
8 B capture fits the function's in-place storage, by the C++ library's rules, not measured):
at most about 80 B for the life of the firmware.
**Risk:** the device option lets the firmware call any action, not just this one (R-005).
**Would change if:** Home Assistant offers a per-action grant or a history action; the panel
wants finer seeded data; or the owner wants the history to survive a reboot without Home
Assistant (then persist the rings in flash).
**Amended (round 2, the owner's first look on the panel: the graph was too flat to read, and
climate sensors had none).** (1) **Climate series.** Temperature and humidity pins keep a series
for temperature and for humidity where they bind them, in the same ring shape (7 days of 30-minute
buckets, one byte each, 255 for no data). Each quantity has a fixed range of 251 steps
(`history_encoding()`): moisture 0..1 of the calibrated span in steps of 0.004; temperature
-10 to 52.5 °C in 0.25 °C steps (a Fahrenheit config stores the same physical range, 14 to
126.5 °F in 0.45 °F steps; core does not convert units, D-011, so the range follows
`temperature_unit`); humidity 0 to 100 % in 0.4 % steps. Core had no range that fits: the layer
bands' scales are comfort-centred and narrower than an outdoor sensor's week. Values beyond a
range are clamped to its end. `history_series()` lists every series, plants first, then climate
pins in pin order, temperature before humidity; the panel stores and seeds them in that order.
`History` is now a list of (pin, role, ring), found by `find(pin, role)`. Climate graphs
auto-range to the window's samples with a minimum span (4 °C or 7.2 °F; 20 %) and shade the
layer's comfort band where it falls in range, not pulling it into the scale (moisture still
always shows the happy band); a pin in an outdoor room gets no band (D-006).
(2) **Two graphs.** `ViewModel::overlay_history` holds two graphs. A climate pin's main graph is
the quantity of the layer being looked at (or its primary role's on a layer it does not feed),
the second the other quantity, drawn smaller. Chosen over two equal stacked graphs: the tap came
from a layer, so its quantity deserves the size a plant's graph gets, and the other stays visible
without halving both. (3) Each graph also carries the window's low, high and newest samples and
the columns they fall in, and the local midnights inside the window with their weekdays (the
embedder passes the UTC offset: ESPHome's `ESPTime::timezone_offset()` on the panel). The gap
marker is now -32768 (temperatures have negative tenths). Columns are tenths of each quantity's
display unit (moisture in permille, as before). (4) **Drawing** (the owner: "very vertically
narrow and doesn't offer much visual information"). The main graph is 592 x 192 px (was
584 x 72), centred on the card at 34 px from each edge (the old one sat 2 px from the left and
10 px from the right); a climate pin with more than three stats gets 136 px, and its second
graph is 592 x 56. Room came from the card's text dropping one size step (title 34 to 30 px,
subtitle 22 to 20, verdict 26 to 24, stat values 30 to 26, the "Soil moisture" label 22 to 20;
20 px stays the floor) and tighter rows (header from 24 px down, stat rows 58 px apart); the
card stays 660 x 600. The plant disc stays 128 px, because the device's photos are pre-sized for
it and the panel never scales an RGB565 image (D-039). Each graph draws the band with its dry and
wet edges stronger than the band, a faint line and a foot tick at every local midnight, the
line 3 px (2 in the small graph), dots on the window's low and high, and the newest sample as a
ringed dot; labels give the low and high, "-7d", the weekday letters that clear the ends and
"now". Still opaque RGB565 from the memory port, drawn only when the graph changes, on the 8 px
grid with a cover check (D-053). Rejected: growing the card (it would reach the top bar or past
the map's bottom), two equal stacked climate graphs (above). (5) **Budget for the owner's house**
(30 plants, 8 climate pins binding temperature and humidity: 46 series). PSRAM: 46 x 337 B =
15,502 B of samples in one block (`host.memory` checks the port carries exactly that), plus the
two graph images (227,328 B and 66,304 B, taken when first shown). Internal RAM, once at boot:
the series records, one block of exactly one record per series (72 B each on the ESP32-P4,
measured with the toolchain's headers: 3,312 B; `host.memory` checks one record per series and
no growth slack), the two graphs' 576 columns (2 x 1,152 B), and the seed targets (12 B each,
552 B): about 6.3 KiB. Seed duration: 46 requests one at a time, each a round trip to Home
Assistant (a week of hourly statistics for one entity; tens to a few hundred milliseconds,
estimated, not measured) plus 250 ms spacing, after the 15 s start delay: about 30 to 40 s per
connection in the usual case, 46 x 20 s at worst if every reply took the full timeout without
one ever being missed (a missed reply ends the round). An entity with no statistics (unknown to
the recorder, or no `state_class`) gets an empty answer, counted as answered, and the round goes
on to the next: only silence ends a round.
**Amended (round 3, the owner's rulings).** (1) **Two bytes per bucket, every series**
(supersedes "one byte" above, and the 251-step ranges in (1) of round 2): at 192 px the
one-byte steps drew visible stairs (0.25 °C was 12 px on a 4 °C scale), and one shape for every
series is simpler than two. Missing is 0xFFFF. Ranges, in steps finer than any sensor reports:
moisture 0..1 of the calibrated span in 0.001 (0.1 %); humidity 0..100 % in 0.1 %; temperature
-40 to 85 °C in 0.01 °C (12,500 codes), and with a Fahrenheit config -40 to 185 °F in 0.01 °F
(22,500 codes). Graph values are now hundredths of the display unit (moisture 0..10000), so the
drawing keeps the stored resolution. Home Assistant's hourly means still fill two buckets each
and are drawn as they are, not interpolated. Memory for 46 series: 46 x 337 x 2 = 31,004 B of
PSRAM; a series record is 80 B on the ESP32-P4 (3,680 B internal). (2) **Moisture graphs
auto-range like climate:** the scale fits the window's samples with a minimum span of 20 % and a
tenth of headroom each side, within 0..100 %; the happy band is shaded only where it falls in
range, its dry and wet edges drawn only when in range. Before, the band was always kept in view,
so a plant sitting inside it showed its slope squeezed into the middle; now drying slopes and
watering jumps use the full height. Because the scale moves, each graph's top and bottom values
are labelled at its left (20 px), in a gutter that takes the plot from 576 to 520 columns: the
images are 536 px wide (main 536 x 192, second 536 x 56), 34 px from the card's right edge.
Internal RAM once at boot for 46 series is then about 6.2 KiB (records 3,680 B, the two graphs'
columns 2 x 1,040 B, seed targets 552 B); the images are 205,824 B and 60,032 B of PSRAM when
first shown.

### D-082 Pulse frames are checked once, pushed by the clock from a presenter task, under one bus lock (provisional)

(Numbered past D-081, which the plant-history work uses.)
**What happened:** with 30 plant pins on the panel, 12-18 of them pulsing, the main loop turned
18-20 times a second (31-33 with fewer pulses) while the perf line accounted for under 100 ms
of work per 5 s window, and `present` ran at 547-728 pushes a second. The loop period divided
by the pushes per loop came to about 1.3-1.8 ms a push, against the 0.17 ms the bench measured
for rotating and drawing a 64 px tile (tools/bench/README.md, "Tiles"). Read from the code:
before every push, `present_check()` (D-058) walked every LVGL object on the screen (765 in the
host's panel-like scene, more on the panel; the objects live in PSRAM there) to find anything
drawn after the tile; 14 us a push even on the host. And none of `show_due_frames()` was timed.
Stage A of this work (the `perf present:` line, components/hearthmap/README.md) times every
push in its parts, every check, and the main loop's unaccounted time, so this reading can be
checked on the panel. **Default:** three roles. (1) The worker (D-069) computes heat images and
sprite frame sets, as before. (2) A **frame player** (`ui_lvgl/include/hearthmap/ui/frame_player.h`,
portable) pushes animation frames: each admitted tile piece's frame is chosen from the clock
(the pulse layer's own formula), so a late tick skips frames and never slows the animation. On
the panel it runs on a FreeRTOS task (`components/hearthmap/presenter_task.h`, `presenter_task:
true`, the default with `present: true`): pinned to the core the main loop does not use
(ESPHome 2026.11.0 pins its loop task to core 1, so the presenter and the worker run on core 0),
priority 2 (above the worker's 1, so a heat job delays a frame by at most a scheduler tick;
below the Wi-Fi co-processor's tasks), ticking every 8 ms, sleeping between ticks so that core's
idle task runs, with an 8 KiB internal-RAM stack taken only above the RAM floor plus margin
(`stack free` on the perf line is its measurement; 8 KiB is read from the call chain, not
measured). (3) The main loop keeps ESPHome, the Home Assistant API, touch and LVGL; it never
waits on a push. **Checked once:** a piece's first deferred frame runs `present_check()` and
the presenter's `accepts()`; if both pass the piece is admitted to a `PresentTable` and its later
frames only move LVGL's descriptor. It stays admitted until something could change what the
check saw: any LVGL invalidation touching it (a display event callback, registered after the
embedder's rounder), or the pulse layer moving, re-cutting, hiding, re-pointing or freeing it
(`PulseLayer::unpublish()`, called before each of those). A revoked piece is checked again at
its next frame. **The bus lock:** exactly one writer on the display bus. Every table write and
every push take one `BusLock` (a FreeRTOS mutex on the panel); the component takes it in LVGL's
`FLUSH_START` display event and gives it back in `FLUSH_FINISH` (LVGL 9.6 sends both around each
synchronous `flush_cb`). **The lock covers LVGL's flushes and the player's pushes, nothing
else.** Other code that can draw to the display from the main loop, and why none is live: the
display's own `update()` (the panel's display has `update_interval: never`, and the build checks
that, and looks for `component.update` actions naming it, `component.resume` naming it with an
interval, which starts its timer, and LVGL's `update_when_display_idle`, which calls `update()`
after each refresh; `display.page.show` only sets the page and `lvgl.resume` repaints through the
flush, both read in ESPHome 2026.11.0's source), `fill()`/`clear()` (reached only from
`update()`, with `auto_clear_enabled`, or from a display lambda), ESPHome's test card (from
`update()`), and LVGL's snow while paused (`lvgl.pause` with `show_snow`: `write_random_()` from
LVGL's `loop()`, with no flush events). The build looks for each of these
(`hearthmap_codegen.display_writers_outside_lvgl()`); if it finds one it turns `presenter_task`
off with a warning, so every writer is on the main loop. **Limit, stated rather than enforced:**
the build reads YAML keys only, so a lambda that pauses LVGL with snow, or calls the display's
`update()`, gets past it; and the run-time gate below is polled once per `loop()` and does not
stop a push already in flight. A panel running the presenter task must have no other display
writers, including from lambdas. Hardening it would need ESPHome's pause path to take the bus
lock before LVGL draws snow, which ESPHome 2026.11.0 offers no hook for (its pause trigger is a
single YAML slot), so it is not built. While LVGL is paused at all, every piece
is revoked and none admitted until it resumes (`present_gate.h`): from the first `loop()` pass
that sees the pause, nothing is pushed over a paused screen (before that pass, and for a push in
flight, the limit above applies). The player holds it for one push (one piece or one batch, at most a
128 x 128 block: about 0.5 ms on the panel), never for a tick, so a tap's redraw waits at most
one push. **Hand-over:** the player copies the table under the lock at a tick's start and checks
under the lock, before each push, that the table's generation is unchanged; so once a write
returns nothing it replaced is read again, and the writer may free it (a frame set is revoked,
then freed). A tick that finds the table changed copies it again (at most three times; then the
next tick). **Batches (stage B):** pieces that change frame together (same frame time), whose
union is exactly their bounding box, go out as one push (`plan_batches()`, `present_parts()`;
the panel's presenter rotates each part into its place in one buffer and draws once), within
the presenter's block (128 x 128) and at most `kMaxBatchWasteNum` (2) times their own pixels;
a row of same-height neighbours (ring pieces cut against each other, D-070; outline cells along
a wall) is the case. **Single core:** the same player runs from `loop()` right after each pass's
admissions, with a lock that does nothing (`presenter_task: false`, a single-core chip, or a task
that could not start); the host tests drive both. **Trades:** a repaint LVGL does for reasons of
its own (an area it joined past what was invalidated) draws the frame the pulse clock chose at
its last tick, at most one frame from the player's: so every area a refresh is about to render
revokes the pieces it covers, at `LV_EVENT_RENDER_START`, after LVGL joins its areas and before
it draws (which also stops a push landing between a render and its flush), and the piece is
admitted again at its next frame (found in review; screen test "an admitted piece inside an area
LVGL joined for its refresh is revoked before it draws", red without it); pieces covered
by an open overlay were checked every frame while it stayed open, as before (refused, so never
admitted), and each fell back to an invalidation that made LVGL repaint the card there: amended
below ("Covered pieces"); the first frame of a newly admitted piece reaches the panel at the player's next
tick (within 8 ms) rather than in the same pass. If the Screen cannot finish setting the table up
(the port refuses a planning buffer after the table was sized) it releases the table, and the
component starts no player: the main loop keeps the presenter and frames are checked one by one,
as before (review finding; screen test "a present table the Screen cannot finish setting up is
released", red before). A player already running over the table (kept from an earlier Screen,
D-084) copies nothing from a released one: each copy rewrites every slot the player holds, those
past the table's end as empty, and after `reserve()`, `release()` or `revoke_all()` it forgets
which frame it last pushed in each slot (review of PR 54: before, a copy took only the slots both
had, so after a release with no tick since the revoke the player kept pushing the destroyed
Screen's pieces from their freed frames; `frame_player_test.cpp` "after release() the player
pushes nothing it copied before, ticked between or not", "a table set up smaller...", "a piece
published after revoke_all() is new to the player...", and "worker: a table revoked and released
between two of the player's locks pushes nothing", red before: 20 poisoned pushes). Turning deferral off sends frames already listed to LVGL rather than
leaving them for `show_due_frames()` to admit again (review round 3; screen test "frames listed
before deferral is turned off are invalidated, never admitted again", red before; nothing in the
component turns it off after the first frame). Pieces carry display positions taken when the
pulse layer was built, so the Screen's parent must not move afterwards (no part of this library
moves it); if the map is found elsewhere, `show_due_frames()` revokes everything and admits
nothing (screen test "a Screen moved after it was built admits no piece at its old position").
**Rejected:** LVGL off the main loop (ESPHome
runs LVGL there and LVGL is not thread-safe: every widget update would need the lock);
pushing from the worker (frames would wait behind heat jobs, and the worker's hand-off rule
gives it nothing the main loop changes meanwhile, which the table is); batches with holes filled
from what lies between the pieces (the only correct source is an LVGL render of the gap, which
can hold pins and labels: a software render on the main loop at every re-admission, to save one
call on the other core: the opposite of the aim; `plan_batches()` can plan them, and the Screen
keeps none); a larger push buffer for longer batches (the buffer is internal RAM, the Wi-Fi
link's, D-064; a PSRAM buffer was estimated slower than separate pushes at 50k px, from the
bench's rotate and draw rates). **Guard:** `ui_lvgl/tests/frame_player_test.cpp` (the clock's
choice, skipped frames, revocation, batches as one push, a table change between copy and push
stopping that push: removing the generation re-check fails it; on a real second thread with a
mutex, every push reads a live whole frame while the main loop republishes and poisons old
sets, under ThreadSanitizer in CI as a `worker:*` case: clean; a gate on the bus lock forces
1,500 replacements between two pushes of one tick and the test asserts 1,500 restarts: without
the generation re-check, 0 restarts and 3,570 poisoned pixels pushed); `host/tests/present_table_test.cpp`
on `plant_rows()` (30 plants, 18 pulsing, two rows of 8): 90 checks for 1188 piece frames in
6 s; 54 pushes per tick alone, 24.5 batched; the panel (the display's framebuffer, written by
LVGL's refreshes and the presenters in order) equals LVGL's own full render at the end, alone,
batched, and with a tap's overlay opened over the top row (without the invalidation revoke:
141,846 px of ring frames on the overlay; with the frame clock one frame off: 68,004 px);
`ui_lvgl/tests/screen_test.cpp`: "an admitted piece's frames are never freed while it is
admitted" (a memory port that checks every free against the table, through rebuilt sets, toggled
pulses and memory pressure: without the revoke before a set swap, 38 violations; without the
revoke before a release and the invalidation hook together, 546; either alone is covered by the
other) and "worker: pulse frames pushed from a presenter thread while sets are built and freed"
(three threads: worker, main loop, player; ThreadSanitizer and AddressSanitizer clean);
`test_cpp.py` (batch rotation equals the block rotated whole at 0, 90 and 270; the perf line).
Since the merge with D-081's history: `present_table_test.cpp`, "a pulsing pin under the open
overlay, its graph redrawn, is never pushed over" (the overlay's opaque sparkline image redrawn
by a new reading while rings pulse under the card: no admitted piece under the card at any step,
the panel equal to LVGL's render; without the invalidation revoke, 3,906 piece-steps under the
card), and `memory_budget_test.cpp`'s long walk with the table and player (the same default-heap
budget as without them).
**Measured on the panel (2026-12-03, 4cf4ac1, real config, 30 plants, soil layer, first 120 s):**
the loop at 48-59 passes a second (13-19 before); `perf present: by presenter core 0`, about
1,444 pushes per 5 s at 380-450 us each (rotate about 270, draw about 120; longest 2.6-7.6 ms),
`checks` 0-59 per window taking 0-90 ms, `frames on main` 11-166 ms, `player ... 2736 frames, 0
skipped, 0 refused, 0-12 restarts`, `admitted 0-35, batches 13, stack free 7264 B`; sprites still
`rate /2` with 0 dropped; internal RAM 306 KiB free (lowest 239); PSRAM 10,382 KiB free (lowest
9,878). At a54ed7b (15:24 AEDT) the loop held 59/s with `checks 0` at steady state, pushes 0.39 ms
mean, and the boot line read `rate step 6/3 (24 ring frames a cycle), budget 10381 KiB; need /1
16550 KiB, 4/3 12852 KiB, /2 9153 KiB, /4 5455 KiB, /8 3606 KiB`: 4/3 needs 2,471 KiB more than
the budget, so at 30 plants and this pulsing count the panel stays at /2 (15 frames/s). That is
the owner's choice of margin (2026-12-03): the three-quarter share and the 6 MiB reserve stay.
**Amended the same day: the share is a YAML option.** With 33 plants the boot line read `rate
step 12/3 (12 ring frames a cycle), budget 10381 KiB; need /1 19807, 4/3 15384, /2 10960, /4 6537
KiB`: /2 was 579 KiB over the budget, so rings fell to /4 (7.5 frames/s), visibly. The sprites'
share of the PSRAM left past the 6 MiB reserve and the bake is now `sprite_memory_share`
(percent, 50..90, default 75: the fixed three quarters it replaces, computed in 4-byte words so
75 gives exactly the old budget; `sprite_budget.h`, `test_cpp.py` checks both). `kPsramReserve`
is unchanged. The top bound keeps a tenth of the spare for what allocates PSRAM after boot
(LVGL's objects, the history graphs, ESPHome): one failed PSRAM allocation moves ESPHome's LVGL
allocator to internal RAM for good, and the panel's lowest free has run 1-3 MiB under its steady
figure. That tenth holds only above the budget's floor: `sprite_budget_bytes()` never returns
less than 256 KiB (since 3bcd667), so with less than about 284 KiB spare at 90 (341 KiB at 75)
the budget is the floor, more than the share, and below 256 KiB spare more than the spare
itself: the difference comes out of the 6 MiB reserve. No panel is near it (spare there is
about 13.8 MB); a budget that small admits no ring of the panel's size anyway (one 128 px ring
at /8 needs more), so the floor buys outlines at most. Whether the layer should rather get no
budget below it is left open (an issue), since the staging buffers (64 KiB) are held whatever
the budget. The panel runs 85: a budget of about 11,765 KiB, so /2 fits at 33 plants (10,960 KiB),
with about 8.2 MB free expected at steady state. The boot line and `dump_config` print the share.
It would change with a larger budget share or reserve ruling, fewer kept heat-layer images
(D-055, 1.35 MB each), fewer pulsing pins, or cheaper frames (D-082's stage D variants). Later
the same day the sprites stopped holding composition tables between builds (D-053, "tables are
held only while their tile is composed"), which lowers every step's need by roughly the tables'
share of C. This bears out the reading above: the walk was the cost, and a push is about 0.4 ms
(more than the bench's 0.17 ms for one 64 px tile: pushes here are pieces and batches up to
128 x 128).
**Not verified on the panel (as first written):** all of it; the device code (presenter task, bus mutex, flush
hooks, batch push) has not run on hardware. What would show it working: `perf present: by
presenter core 0`, `checks` in the tens per window rather than per frame, `frames on main` and
the loop rate back near idle (60/s), `refused 0`, `stack free` well above 0. What would refute
it: `checks` still near `pushes` (pieces revoked every frame: then name the invalidation), the
loop rate unchanged with `frames on main` small (the cost was elsewhere: read `unaccounted`), or
tearing or stripes appearing with `presenter_task: true` and not with `false`. **Would change
if:** LVGL becomes thread-safe in ESPHome (then LVGL itself could flush from the task), or the
panel shows the lock held long (then smaller batches).
**Amended (2026-12-03, rewritten 2026-12-13): covered pieces are frozen.** An open overlay (the
plant or room card, opaque and square, with its rounded "Tap outside to close" hint pill) lies over
some pulse pieces and beside others. **Default (the freeze rule):** while the overlay is open,
every pulse piece its tree touches at all is *frozen*: anything under the scrim that draws (the
card, the hint pill, everything in them) reaching into the piece at its area grown by its extra
draw size, or transformed, by `reaches_into()` (`present.h`, the same walk as `present_check()`;
the scrim itself draws nothing and counts by its children). A frozen piece stays on the frame it
shows: the Screen points its descriptor at the current frame once and has LVGL draw it once (so
the panel shows exactly what the descriptor holds, whatever frame the player last pushed), then
`PresentTable::freeze()` takes it out of the table, and from then on its frames cost nothing: no
push, no check, no invalidation, no repaint, no admission, and the descriptor is not moved. Only
pieces wholly clear of the overlay keep animating through the player. A frozen piece thaws when
anything revokes over it (an LVGL invalidation meeting it, the pulse layer moving, re-cutting or
freeing it, `revoke_all()`) and when the overlay closes (`thaw_frozen()`); its next frame is
checked and it rejoins at the frame the clock says, with no catch-up. Its picture is a valid one
at every step: the panel and LVGL's own render of the descriptor are the same frame, including the
step the card closes. LVGL's renders (`revoke_rendered()`) revoke admitted pieces only: a frozen or
refused piece is not pushed, so a render over it overwrites nothing and must not thaw it. The
Screen follows the overlay's opening and closing in `show_due_frames()`: opening revokes every
piece the overlay's tree reaches (its own invalidation covers the scrim's box only, and a draw
margin may reach past it); closing thaws every frozen piece (the closing invalidation covers the
same box only). Pieces wholly under the card are frozen like the rest: parking (below) is gone,
one mechanism instead of two. A piece covered by anything else (the press marker, a label) is
*refused*: drawn by LVGL with each frame, its check run once and again only after a change over
it (`PresentTable::refuse()`, kept from 99b33d5; LVGL now draws the whole piece).
**Why, from the panel (a8c7663, 2026-12-13, a card held open about 75 s, sprites at /1, 30
frames a second, every 5 s window alike):** `loop 8-10/s, gap max 166-220 ms | lvgl 41-51 refr,
2134-2407 ms (42-48%), max 93 ms, flush 546 ms in 425, 18 kpx/s flushed, 27 kpx/s invalidated |
refresh max by cause: anim 93 ms | sprites 66-80 frames/s (rate /1), 1667-3306 dropped | present
~1900 / fallback 0` and `perf present: ... 2195 pushes ... | checks 225-281, 445-507 ms | frames on
main 1552-1580 ms | ... | player 627 ticks, 3134 frames, 0 skipped, 0 refused, 136 restarts |
admitted 250, batches 9`; idle on the same build, `loop 58-59/s, lvgl 0 refr, checks 0`. So with a
card open the loop ran at a sixth of idle. Only 27 kpx/s was invalidated, but every refresh that
touches the card's region pays a large fixed cost (the card's text and graph are drawn again for
any area inside it, about 50 ms each), and each render revoked pieces that were then checked
(about 1.9 ms each) and admitted again: about 250 checks and admissions per window. `frames on
main` (all of `show_due_frames()`) was the checks (445-507 ms, timed) plus, untimed in `checks`,
`visible_rects()` for each re-admission of a covered piece (one walk of the whole object tree to
list what lies over it, one more per rectangle left, up to 16, and LVGL's cover test per opaque
part) and the sliver invalidations with every frame: about 1 s. **Tried and rejected, in order:**
(1) b8f0fba: covered pieces checked and invalidated with every frame (`fallback 780 (covered)`,
loop 8/s); (2) 36e18ac: pieces wholly under the card *parked* (never pushed, descriptor still
moved) and pieces hidden along one edge pushed *cropped*; the panel then showed 228 checks and 228
fallbacks per window at the card's corners and hint pill (loop 31-32/s at rate /4); (3) 99b33d5:
partly covered pieces split into up to eight visible rectangles pushed directly, with the
"slivers" some drawn object touches (the hint pill's rounded corners and its label's 5 px draw
margin) left to LVGL to repaint with each frame (`visible_rects()`, `publish_parts()`,
`repaint()`), a refused piece checked once. Each fixed the per-frame checks and fallbacks the
host test counted, and none bounded LVGL's refreshes, the pixels it was asked to repaint,
admissions or restarts: the third's slivers kept LVGL refreshing with every frame (55 refreshes
in 1.8 s on the host at /1, 44 kpx invalidated), which on the panel is the 10 refreshes a second
above. The earlier build's better loop (32/s) was the ladder at /4, not the mechanism. Freezing
makes the split and the slivers dead code, so they are removed, not kept beside it. **Measured on
the host** (`plant_rows()`, soil, sprites at /1, the card open 1.8 s over the top row, pushed
alone): steady, 0 refreshes, 0 px invalidated, 0 checks, 0 admissions, 0 restarts, 0 fallbacks,
1,555 frozen frames, and the 47 pieces clear of the card pushed at 802 pushes a second for 788
frames a second due; before (a8c7663, the same test), 55 refreshes, 44.3 kpx invalidated, and 226
piece-steps admitted where the overlay reaches (the host did not reproduce the panel's admissions
churn; which of the panel's renders met admitted pieces was not established, and with nothing
invalidated there are no such renders). Opening cost 4 refreshes and 9 checks
(pieces in the overlay's box that it does not touch, admitted again), closing 1 refresh and 46
checks (one per thawed piece). **Guard:** `host/tests/present_table_test.cpp` "an open card over
pulsing rings costs no work per frame, at /1" (steady: refreshes, invalidated pixels, checks,
admissions, restarts and fallbacks all 0; nothing the overlay reaches admitted or pushed; frozen
exactly the pieces it touches; the rest pushed at their full rate; the opening at most 4
refreshes and the closing one round of checks; after the close nothing frozen and pushes back
where the card was): red at a8c7663 (55 refreshes), red with the freeze removed (85 refreshes,
8.3 Mpx invalidated), red with every piece frozen while the overlay is open (9 frozen clear of
it). "with a card open over pulsing rings, and as it closes, the panel equals LVGL's render at
every step, at /1 and /4, alone and batched" compares the panel after every step with LVGL's own
render of the whole screen into a buffer of its own (`lvgl_render()`, which invalidates nothing,
so the comparing run plays exactly as the counting one; its positive control equals a full
refresh): red with the one LVGL draw at freezing removed (448,384 px at /1). Pixel equality cannot
catch a piece never thawed (both sides read its held descriptor), so the same test asserts that
after the close nothing is frozen and pieces are pushed where the card was: red with thawing
removed (43 frozen, 0 pushes). "pieces only an overlay's draw margin reaches, past its box, are
frozen while it is open and thawed when it closes" (the hint given a 16 px outline and the overlay
moved to just above the second row): red without the opening's revocation (226 piece-steps
admitted where the overlay reaches) and without `thaw_frozen()` (2 frozen after the close).
`present_test.cpp` covers `reaches_into()`; `frame_player_test.cpp` freezing, thawing, refusal
and `revoke_rendered()`; `screen_test.cpp` "a piece refused as partly covered is not checked again
until something changes there" (24 checks without the own-invalidation guard). **Limit, stated:**
a re-cut while a piece is frozen (a neighbour's ring turning on or off with the card open) points
its descriptor at the tile's latest frame without a repaint where its rectangle is unchanged; it
is thawed by the same re-cut and frozen again, with its one repaint, at its next frame, so the
panel can lag LVGL's descriptor for at most one frame time (the bound D-082's Trades already
allow an admitted piece). **On the panel with a card open** expect, once it is steady: the loop
near its idle rate, `lvgl` refreshes only for the card's own changes (0 from pulses), `checks 0`,
`admitted 0`, `restarts 0`, `fallback 0`, `frozen` (appended to the `perf present:` line) about
30 a second per piece the card touches at /1, and pushes down by those pieces' share. `dropped`
will fall with the loop's gaps but not to 0 at /1: the counter counts a frame shown half a frame
or more late as dropped even when none was skipped (`PulseLayer::tick()` compares the time since
the last frame change with 1.5 frame times; a host run at /2 counted 26 drops in 100 main-loop
passes of 60 ms, none of which could skip a 66 ms frame). Not verified on the panel.
**Amended (D-083, issue 49): nothing in normal operation triggers the freeze rule any more.** The
floating card is gone: the detail is a sidebar beside the map (it reaches no pulse piece: the
pieces are clipped to the map area, and the card keeps any draw margin inside its own padding)
or a takeover, under which the map is hidden, the table emptied and the pulse layer suspended
(nothing to freeze). The rule stays as the generic safety net, with `w.detail` in place of the
scrim: `present_table_test.cpp`'s safety-net cases move the sidebar's card over the top row
themselves and still pass the assertions above (one change: the "past its box" case uses the
back pill's outline, the card forced just right of the fourth plant's ring). That nothing
normal triggers it is asserted: `frozen` is 0 in every phase of "sidebar: open beside pulsing
rings..." and of "takeover: while it covers the map...". On the panel, `frozen` on the
`perf present:` line should now read 0 always; anything else is a bug.
**Amended (review of issue 49's PR): LVGL's FULL render mode.** With ESPHome's `lvgl:
full_refresh: true` LVGL 9.6 runs in `LV_DISPLAY_RENDER_MODE_FULL`, where `lv_inv_area()` sends
no `LV_EVENT_INVALIDATE_AREA` at all: it queues the whole screen and sends only
`LV_EVENT_REFR_REQUEST` (`lv_refr.c`). Every rule above that hangs on an invalidation then did
nothing: an admitted piece stayed admitted until `LV_EVENT_RENDER_START` (correct on the panel,
since the render revokes before it draws, but later than stated), and a refused piece was never
checked again, so with the press marker gone it stayed refused and repainted the whole screen
with each frame. The Screen now also listens for `LV_EVENT_REFR_REQUEST` and, in FULL mode
only, takes it as an invalidation of the whole screen (which it is there). LVGL also sends it
when a layout is marked dirty with nothing invalidated; revoking then costs checks only. The
example does not set `full_refresh` (PARTIAL mode). **Guard:** `screen_test.cpp` "in LVGL's
full-refresh mode an invalidation still revokes, and clears refusals" (the host display switched
to FULL; red without the listener: the piece is never checked again).

**Ring strips (stage D), measured and not built.** The proposal: store and push only what changes
between a pulsing pin's frames (the ring band, as four strips around the pin's static centre),
with the centre pushed once. Measured on the host at the panel's scale (`present_table_test.cpp`,
"what ring strips would save", `plant_rows()`, every ring at the full rate, 33,625 KiB of
sprites): of 273,152 px per frame over the 90 admitted pieces, 127,092 (47 %) ever change, the
changing pixels' bounding boxes cover 193,866 (71 %), and the static centres (the largest still
square around each box's centre) only 9,014 (3 %). The ring sweeps from radius 26 px to 52 px,
so the still middle under a pin is small, and in a row of neighbours each tile also carries its
neighbours' rings. So the strips as proposed would save about 3 % of sprite memory and of
pixels pushed, for four pushes per frame instead of one. **Not built.** Two variants the numbers
leave open, recorded for later: trimming each piece to its changing box (up to 29 %, one push
per frame, the rest of the piece shown from the tile's `full` capture, which should equal every
still pixel: not checked), and exact spans (up to 53 %, but every frame then needs either a
live frame for LVGL, D-072's argument, or a push per span). **Declined: one ring set shared
across pins.** Every frame is composed over its own pin's background (the heat under it, its
photo, neighbours' rings and room outlines, D-053); a shared set would change the edges or need
blending at run time, which is what the sprites exist to avoid. **What the measurement says
about the frame rate:** on the panel the animation rate is set by memory, not by the push path:
the panel's capture of 2026-12-03 (`rate /2`, 8,403 KiB) means 15 frames a second per ring.
`/1` needs about twice the frame memory; only exact spans (up to 53 % less) come near that,
and they cost what D-072 describes. 30 frames a second for 18 rings needs about twice the sprite
memory the panel gives them now (D-053's budget, three quarters of the PSRAM left past the
reserve and the bake), or frames that cost less to store.

### D-083 The detail never covers the visible map: a sidebar beside it, or a takeover of the whole canvas (provisional)

**Question (issue 49):** a tapped pin opened a card floating over the middle of the map. Anything
LVGL draws over the map fights the pulse sprites, which are pushed straight to the display
(D-082): on the panel the card cost the main loop dearly, and the fix (freezing every pulse piece
the card touches, D-082's amendment) is fast but leaves stills well past the card. **Default (the
owner's decision): no floating card.** One detail panel with two placements, and the visible map
is never covered. (1) **Config:** `detail.presentation` (`auto`, `sidebar` or `takeover`, default
`auto`; schema, `config.h` `DetailConfig`). `sidebar` puts the panel in the HUD column, the
rightmost 360 px of the canvas below the top bar, in place of the thirsty-plant list while it is
open; `takeover` gives it the whole canvas. `auto` resolves to `sidebar` when the column fits
(`sidebar_fits()`: at least `kDetailSidebarWidth`, 360 px, of canvas right of `map_area`, and a
canvas at least `kDetailSidebarMinHeight`, 692 px, tall: see the height rule below), else
`takeover` (`detail_placement()`). The number is the mock-up's: a 344 px card 8 px inside a 360
px slot, every row of its layout drawn for that width. The UI spec's map region (ending at x 920
on the 1280 px panel, the editor's default for a new project) leaves exactly 360; the example's
map area (ending at 904) leaves 376. An explicit `sidebar` without the room is refused by
`validate()` (the panel would cover the map); the editor repeats that check as politeness
(D-040). (2) **Tap routing** (D-013, amended): core's `route_touch(placement, detail_open,
touch)` turns what LVGL says was touched (the map, a layer tab, a HUD row, the detail's close
control, the rest of the detail) into an event or nothing. Sidebar: not modal; a tap on another
pin switches the detail in place, on the selected pin, a room or empty map closes it (`apply()`
already did exactly this for `TapMap`), a HUD row selects, the back pill closes. **Layer tabs,
decided here:** selecting a layer keeps the selection in sidebar mode (the detail's graphs follow
the active layer where a climate pin keeps both series, D-081; closing it would lose the pin for
no gain). Takeover: modal; only its close control answers (the map, tabs and HUD are not visible
under it). Every branch is a test in `core/tests/detail_routing_test.cpp`. **Rejected:** a
floating card with less freezing (D-082's ladder already showed that anything over the map costs
refreshes or stills); a sidebar that narrows the map (the map area is the config's, D-001, and a
heat image of another width is another bake, D-055); `auto` judged on height too (on width alone; the
first version judged width only and its card overflowed canvases 600 to 680 px tall, so height is
judged too, below). **Would change if:** the panel gains a portrait
layout with a HUD row below the map (then `auto` needs a second rule), or the owner wants the
detail and the thirsty list side by side.
**The panel (issue 49, step 2).** One content builder in the Screen, laid out by
`layout_detail()` (`ui_lvgl/include/hearthmap/ui/detail_layout.h`, pure numbers: placement,
canvas size and the pin's shape in, boxes out), so every size can be tested without LVGL.
**Proposal, no convention existed:** a layout of a panel is a pure function returning boxes,
applied to widgets built once; the widgets never compute a position. The sidebar is the mock-up's
(a 344 x 720 card at 928, 72 on the 1280 x 800 panel): back pill with the HUD's count, a 96 px
disc, readings one to a row (three side by side do not fit 312 px), the main graph 328 px wide
(312 columns) and as tall as the rows leave (a plant's 232 px; a climate pin's 192 and 128), its
scale values inside the plot, none on the second graph. While it is open the thirsty list is
hidden; it is rewritten when the panel closes. **Departures from the mock-up, each for a stated
reason:** the card is square with its stroke as four fills (D-056's cost, not its rounded 12 px
corner); "Soil moisture" shortens to "Moisture" when the verdict beside it is long ("40%  water
soon" and the label do not both fit 312 px at the approved sizes); a range sharing its title's
line shortens to "19.6° to 22.8°" when both would not fit ("Temperature" with "low 19.6°   high
22.8°" in 312 px). **Icons:** "‹" and "×" are drawn lines (a draw callback), not glyphs: the
component uses `builtin_fonts()`, the same Montserrat as the host's, and its glyph set is ASCII
plus the degree sign (`ui_lvgl/README.md`), which has neither character, so a glyph would draw a
missing-character box on both; drawn, both draw the same pixels, which the goldens compare. (An
earlier version of this entry said the panel's fonts are made by ESPHome from named glyphs:
wrong, the component takes no ESPHome fonts.) **Photos:** the 96 px disc is an area-averaged copy of the 128 px photo the build
already generates, cut round once per photo (the panel cannot scale RGB565, D-039), so the
codegen's photo sizes are unchanged. **Graph buffers:** each graph's image buffer is as large as the tallest shape needs: the
sidebar's 328 x (392 + 128) x 2 = 341,120 B (the main graph's 392 is a one-reading pin on 1280 x
800, the second graph's 128 its cap); the wide takeover's (504 + 136) x 744 x 2 = 952,320 B
(computed from `layout_detail()` at 1280 x 800, every shape). Both are PSRAM bulk memory
(`BulkBuffer`, `ui/memory.h`), allocated when a graph is first drawn, kept for the Screen's
lifetime (a redraw reuses it), and released only when an allocation for a graph fails (the
graph then reads "History not shown: out of memory"). A smaller canvas needs less.
**Graph columns:** `Screen::history_columns()` (an instance
method now: it depends on the placement) is the plot's width capped at a week's 336 buckets; a
wider plot (the takeover's) spreads the 336 columns and joins them straight (`graph_column_x()`),
where asking core for 728 columns would repeat buckets into stairs. **Measured on the host**
(`host/tests/present_table_test.cpp` "sidebar: open beside pulsing rings...", `plant_rows()`,
soil, sprites at /1, 18 rings in 90 pieces): steady with the sidebar open, 0 refreshes, 0 px
invalidated, 0 checks, 0 admissions, 0 restarts, 0 frozen, pushes at the rate due (1,733 and
1,642 a second for 1,636 frames due); opening it from a HUD row 1 refresh of 248 kpx, switching
pins 1 refresh of 103 kpx, a reading for the selected plant 1 refresh of 6.7 kpx, closing 1 of
260 kpx, none of it on the map, no check or admission in any of them. Not measured on the panel.
**The sidebar's minimum height (review fix).** `sidebar_fits()` also requires the canvas to be
`kDetailSidebarMinHeight` = 692 px tall, so `auto` falls back to the takeover and an explicit
`sidebar` is refused by `validate()` (the editor and `schema/README.md` repeat it). Derivation, the
layout's worst case: the card is canvas height - 80 tall; a climate pin with six readings and a
second graph reaches the divider at y 382, the main graph's title and range lines put its image at
y 440, and both images at their 48 px minimum (`kDetailMinGraphH`) with the axis and the second
title between them end at y 600; the layout keeps a 12 px margin: 80 + 600 + 12 = 692. A plant
(moisture block, three readings, one graph) needs 616. The first version's claim that the layout
"fits any landscape canvas wide enough" was false: 1280 x 640 ran a second graph to y 600 on a 560
px card, 1280 x 600 ended a plant's axis at 524 on a 520 px card. Held by
`detail_layout_test.cpp` (every height from the minimum to 900, every shape, every box inside the
card and above the margin; one pixel less overflows) and `detail_routing_test.cpp`.
**What a finger's tap on another pin costs (review fix).** The figures above inject the tap, so
they leave out D-056's press ring, which a real press on a pin draws on the map at once and the
release clears: with the sidebar open that now happens on every switch or close tap on a pin. It
is not free, and it is not one ring box: the ring's own box is 3.1 kpx (56 px square), but every
pulse piece under it is revoked by the invalidation and checked and admitted again. Measured
(`present_table_test.cpp` "sidebar: a real press and release on another pin is bounded", soil,
/1, 18 rings in 90 pieces, the press held for four ticks): 79.1 kpx of the map invalidated, 3
refreshes, 10 checks, 8 admissions, 4 fallbacks, no restart, nothing frozen, and the pulses push
at their rate again afterwards (the next 600 ms: no check, no map invalidation, pushes within
10% of the injected run's). The run is deterministic (five runs alike); the test holds those numbers plus 1 kpx and one of each count, with the injected run's 0 px on the map as its control. The press ring's
behaviour is unchanged; the cost is accepted, one burst per tap. Not measured on the panel.
**The takeover (issue 49, step 3).** The panel takes the whole canvas, laid out by the same
function: two columns from 960 x 560 up (the mock-up's: facts in 360 px on the left, the graphs
from x 496 with their scale values in a gutter, a 64 px round close control top right), one
column below that (readings three to a row, the graphs full width with the scale inside), tested
directly down to 480 x 480 (`detail_layout_test.cpp`), which is not yet a valid config. A plot
wider than a week's 336 buckets (728 px here) is given 336 columns, spread and joined straight.
**While it is open the map is not visible, so nothing about it may cost anything:** the
Screen's top bar, map and HUD are one container (`ScreenWidgets::base`), hidden while the
takeover is open, so LVGL invalidates and draws none of it whatever changes there (a reading, a
heat rebuild); every piece in the present table is revoked when the takeover opens
(`set_map_suspended()` calls `PresentTable::revoke_all()`), so the player pushes nothing from
that moment. (An earlier version left this to the card's invalidation through D-082's
`on_invalidate()`; LVGL sends no invalidation event in its FULL render mode, ESPHome's
`full_refresh: true`, so there the player could push until the next render started. The
explicit revocation holds whatever events LVGL sends: screen test "opening a takeover revokes
every admitted piece itself, without LVGL's events", red without it. The card's invalidation
revokes too, in every mode since D-082's FULL-mode amendment; the takeover does not rely on
it.) The pulse
layer is suspended (`PulseLayer::set_suspended()`: no frame chosen, nothing captured, composed
or adopted, frames already listed dropped; a set already out on the worker is asked to stop, as
a pause does, and is discarded after the close: screen test "a sprite job out on the worker when
a takeover opens is cancelled, not finished", red without it, when the job ran to its end under
the takeover); `Screen::prepare_step()` and `show_due_frames()`
return at once. Closing shows the container again and resumes the pulses at the frame the clock
says; each piece is checked and admitted afresh (one round of checks, as after any full
repaint). **Measured on the host** (`present_table_test.cpp` "takeover: while it covers the map
the player is paused...", `plant_rows()` as a takeover config, soil, /1, a reading changing
under it): open for 75 steps, 0 pushes, 0 checks, 0 admissions, 0 restarts, 0 refreshes, 0 px
invalidated, no capture, no set built, sprite and memory-port bytes unchanged; after the close
90 checks and admissions once and every push (over 100) the clock's frame. The golden
`takeover-closed` (opened and closed) equals `thirsty-many` pixel for pixel. Not measured on the
panel.
**Amended by D-085 (2026-12-13): the press's cost and the close's checks with ring pieces.** With
ring frames held per piece of D-085's fixed cut (finer where the 12 watered plants' tiles cross
the dry ones' in `plant_rows()`), the press-and-release on another pin measures 77.1 kpx of the
map invalidated, 3 refreshes, 12 checks, 9 admissions and 6 fallbacks (the test holds those plus
1 kpx and one of each count), and the takeover's close checks and admits 111 pieces once instead
of 90. Everything else above is unchanged; the steady state with the sidebar open is still 0
refreshes, 0 checks, 0 frozen, every due frame pushed.

### D-084 The theme is chosen at runtime, and a change rebuilds the Screen (provisional)

**Question (issue 45):** the owner approved the light theme on the panel and wants it by day, the
dark one by night. The trial chose the colour set at build time (`HEARTHMAP_THEME_LIGHT`).
**Default:** `theme.h`'s colours are fields of one `Theme` struct with two constant instances,
`kDark` (the approved set, unchanged: every dark golden is byte for byte the same) and `kLight`;
`theme::current()` is what `ui_lvgl` draws with, `theme::select()` changes it. YAML `theme: dark
| light | auto`, default `dark` (existing panels unchanged); `auto` follows a Home Assistant
entity, `theme_entity` (default `sun.sun`), through the same native-API state subscription as the
sensors: `above_horizon` is light, `below_horizon` dark (`components/hearthmap/theme_follow.h`).
**A change is a teardown and a rebuild, not a restyle.** The component, on the main loop and
outside any LVGL callback (`HearthmapComponent::apply_theme_()`, through `rebuild_in_theme()` in
`components/hearthmap/theme_switch.h`): (1) revokes every piece in the
present table, so the presenter task pushes nothing from there on (the order `frame_slice_()` uses
when LVGL pauses; a push in flight finishes under the bus lock first); (2) takes the heat rebuild
back from the worker (`PanelPipeline::quiesce()`: cancel, then wait at most one unit), since its
row hook reads the Screen's bake and the rasteriser reads the theme; (3) destroys the Screen,
whose destructor already cancels and collects its sprite job, revokes its pieces, deletes its
LVGL timers, display callbacks and tree, and frees every sprite, the bake, the graphs and the
round photo copies; (4) selects the theme and rebuilds the heat colour tables from its palette,
forgetting every kept heat image (`PanelPipeline::set_palette()`); (5) builds a new Screen
against the sprite budget set at boot. UiState (layer, selected pin), readings and history are
the component's and the pipeline's, so they carry over: an open detail stays open on the same
pin. Meanwhile the panel shows what it shows at boot: the new background and widgets at once,
the heat image hidden until the shown layer is drawn again (D-052's reveal), walls and labels as
objects until the new bake is ready, pulses as their sprites are built. `theme::select()` is
refused while any Screen exists (Screens count themselves), so no Screen can ever hold colours
from two themes. Should a switch's `select()` ever be refused (no path reaches that: the steps
destroy the Screen first), the Screen is rebuilt in the old colours, the refusal is logged once,
and no switch is tried again until the wanted theme changes (`ThemeSwitchPolicy`), rather than a
rebuild on every pass. **Why a rebuild:** everything the Screen pre-renders is in theme colours: widget
styles (about a hundred `lv_obj_set_style_*` calls), the map bake, heat images, sprite captures and
every frame composed over them, round photo copies, graph rasters, keylines. Restyling in place
would need a second path through every one of them, kept in step with the build path forever,
and a missed one is a half-themed tile with no test able to name it; the rebuild reuses the boot
path, which every golden already checks. It happens twice a day, and costs about a boot's
screen-and-sprites time. **Before Home Assistant answers**, and so at every boot with `auto`, the
theme is dark; while it is unreachable, or the entity reads `unavailable` or `unknown`, the last
theme stays. An answer that arrives while the panel is still booting (no Screen yet) selects the
theme and sets the pipeline's heat colours there and then (`select_before_screen()`), so the
first Screen is built in it: a daytime boot no longer builds a dark Screen only to tear it down.
An answer after the first Screen runs the switch. Rebuilds are at most one per 10 s
(`kThemeRebuildIntervalMs`, theme_switch.h): a change inside that waits, and whatever theme is
wanted when it has passed is applied, so a flapping `theme_entity` cannot keep the panel
rebuilding (a change and its reversal inside it rebuild nothing). Each Screen sets the present
table up afresh (a table of the same size keeps its buffers; the Screen's own planner buffers are
new), so a switch can lose it or gain it (`present_plan.h`, after every Screen): lost while the
player's task owns the presenter, the frames are drawn by LVGL and the task idles over the empty
table, pushing nothing, the old Screen's pieces included, even with no tick between step 1's
revoke and the new Screen's release (the player's copy holds no slot past the table's end, D-082;
`test_cpp.py`'s present-plan case, its player holding a published piece before the switch, on its
task and inline, red before the fix); gained when the boot's Screen had none, the player and its
task start then. The player is sized from the table it was made over and kept; a later table
with more slots (not expected: `present_slots()` comes from the house, the same for every
Screen) is read only as far as the player holds, a batch naming a slot past that is never pushed
(`frame_player_test.cpp` "a table that grows past the player's copy...", a heap overflow under
AddressSanitizer before), and the component has LVGL draw the frames rather than admit pieces the
player would never push (`present_plan.h`). The last theme lives in RAM only: a reboot forgets it (no flash writes); computing
the sun from the time and a configured location was not built (one more thing to configure, for
the minutes before Home Assistant answers). **Memory:** one theme's Screen at a time, by
construction (destroyed before the next is built). Host, panel-shaped house, soil, pulses running
(`host/tests/memory_budget_test.cpp`): the memory port's peak across a dark-to-light switch is
10,017 KiB, no more than a fresh light build's 11,127 KiB; 10,015 KiB held before and after;
sprites 5,523 KiB of their 8,192 KiB budget either way; the switch itself took 104 ms on the
host (Screen teardown, build and every sprite prepared). **No pushes during a switch.** The five steps are
`rebuild_in_theme()`'s; `test_cpp.py` runs them with the real pipeline on a thread worker (a
rebuild held mid-way), a real present table and a frame player pushing from its own thread,
against a stand-in Screen that revokes nothing itself: nothing admitted or pushed once step 1
returns, the row hook back and the job collected before the Screen goes, `select()` taken, the
new Screen built in the new theme with the boot's budget. Removing or moving any step turns it
red, and CI runs it under ThreadSanitizer. The real Screen's teardown revokes too
(`host/tests/theme_switch_test.cpp`, the Screen's half only: `App::set_theme()` has no pipeline,
no presenter task and no step 1): with its tree visible, the deletion's invalidation alone
empties the table (the case passes with the pulse layer's revocations deleted); with the
display's invalidation off, the pulse layer's own revocations alone do. Afterwards the display
callbacks and LVGL timers are the new Screen's only. **Pixels:** dark to light to dark at runtime ends pixel-identical to a fresh build of each
(sidebar detail open on basil, soil layer, pulses), and `test_cpp.py` holds the pipeline to a
fresh light pipeline's image after `set_palette()`, also when it lands mid-boot. Three light
goldens (`light-*`); every other golden stays dark. `hearthmap-render --theme dark|light`. The
build-time define, its CMake option, the second compile of `ui_lvgl` and
`hearthmap-render-light` are gone. **Logic placement:** the state-to-theme mapping is an HA
state string read in the component, beside `readings_ingest.h`, pure and host-tested; core knows
no Home Assistant. **Not verified on the panel:** the subscription to a non-sensor entity (the
API subscribes to any entity id; not seen on the device), the teardown with the real threaded
worker and presenter task (host-tested with a thread worker and a player on a std::thread against a
stand-in Screen, and the real Screen's teardown with an inline player only), the
switch's time and its PSRAM peak on the device. **Would change if:** the rebuild is too slow on
the panel, or its brief boot-like screen is unwelcome twice a day (then restyle in place, with a
test that every pre-rendered surface was redone); or a third theme or a dimmer appears (then the
mapping grows a state table).

### D-085 Ring frames are stored once per pixel: a fixed cut of the ring tiles into pieces, each with its own frames (provisional)

**What happened:** every pulsing ring owned a tile (its whole reach, about 120 px square) with a
full frame set, and neighbouring tiles each stored their overlap. On `plant_rows()` (the host
tests' fictional 30-plant house) with every plant thirsty the tiles hold 450,240 ring pixels for
a union of 284,352, so 37 % of ring frame memory was duplicate, and /1 needed 50,068 KiB
against 33,034 once stored per piece (table below; a real house is measured locally with
`hearthmap_pulse_measure <config>`, and nothing of one is recorded here). The display path already cut overlapping tiles into disjoint pieces for pushing (D-070), but each
piece read its pixels out of its tile's set. This is step 1 of four (step 2 stores only the
changing pixels per piece; 3, phases as a wave; 4, alternating groups); none of 2 to 4 is built.
**Default:** frame sets are owned by disjoint pieces of the union of the ring tiles.
- **The cut is fixed by geometry at construction, one per layer** (every layer of the config, so
  an enabled layer no pin feeds has an empty cut and switching to it lays no pieces out; the
  first version made cuts only up to the highest layer some pin fed, and `set_layer()` to a
  higher one kept the previous layer's cut, review of PR 55) (`PulseLayer::cut_ring_pieces()`):
  the ring tile of every pin that can pulse on the layer (a binding feeding it, as the view model
  decides `on_active_layer`: the Screen passes a layer mask per pin), in config order, splits the
  rectangles already cut into the part inside it and the parts outside, and adds what nothing
  covered yet; neighbours inside the same tiles are merged into rectangles. Each piece is then
  inside or outside every such tile (its `cover`), aligned, and never larger than a tile (inside
  the presenter's 128 x 128). Pins never move, so a plant turning dry or wet never re-cuts
  anything: it changes which pieces need frames and what they show, never where they are. A
  layer change (`set_layer()`, called by `Screen::update()` before any ring of the new layer
  starts) gives every piece up and lays the images out as the new layer's cut; the pieces, their
  images and their present slots are made once for the largest cut, and every list a piece or
  ring keeps is reserved then for the most any layer puts in it, so nothing grows at run time
  (D-064). A ring left on that cannot pulse on the shown layer (only between the switch and the
  Screen turning it off) is in no piece, draws nothing and never shows. The first version cut
  every layer by every pin, so climate pins cut the soil layer's rings into more, smaller pieces;
  a review asked for this.
- **A piece needs frames while a pulsing ring's tile holds it** (`piece_live()`), so the pieces
  holding frames are exactly the union of the pulsing rings' tiles, at any N: the fixed cut costs
  no pixels at small N (only a piece's 32 guard words and padding row per set, and more, smaller
  pushes, below). A piece no pulsing ring holds is freed.
- **Composition is the per-tile layer's, pixel for pixel, while at most 16 pulsing rings and
  at most 16 pulsing rooms reach the tile on top there** (`kMaxComposed`: compose takes 32
  layers, a keyline and a stroke each, and the same for rooms). The per-tile layer applied both
  caps to its whole tile: it allocated a table for every ring and room reaching the tile and
  drew the first 16 of each of its own lists. A piece applies them to itself: it draws its top
  ring and the next ones in config order up to 16, and the first 16 rooms reaching it, and holds
  tables for no more (`planned()` lists none past the limit, and `need_at()` counts the same).
  So the two can differ where a tile is reached by more than 16 of either even though no piece
  is: with 17 pulsing room outlines reaching one tile, 16 of them only its left part and the
  17th only its right, the tile dropped the 17th everywhere, and the piece on the right draws
  it (review of PR 55). It takes 17 pins within one ring's reach (about 58 px) of a piece, or 17
  outlines through one ring's tile; `PulseStats::crowded_pieces` counts, per config, the pieces
  more than 16 rings or rooms can reach (none on the example or `plant_rows()`), which is a lower
  bound for the tile-wide case. A piece composes from captures of its
  own area (D-053's two renders, through the same `render_area()`), with the rings whose reach
  meets it in the order the tile on top there composed them: the last pulsing ring whose tile
  holds the piece first, then the others in config order, the pulsing rooms reaching it under
  them. Every piece plays at phase 0 (any whole number of frames shows the same moment, D-053),
  so its frame k is the per-tile layer's frame for the same moment. **Captures moved to the
  pieces:** a piece's capture is exactly the crop of its tile's (LVGL renders each pixel from
  absolute coordinates; pins whose extent misses the piece draw nothing in it), and that is
  checked, not assumed (below); keeping them per tile would have meant capturing whole tiles to
  build pieces, more pixels for nothing.
- **A ring starting or stopping** (`mark_ring_neighbours()`) rechecks only the pieces its tile
  holds or its reach meets: a piece whose planned pulses (`plan_matches()`) would change is
  rebuilt, one no pulsing ring holds is freed, and the rest are kept and marked current
  (`RingPiece::current`, per ring of its cover); a ring that is left waiting for memory changes
  no list, so nothing is captured. Rooms the same way (`mark_room_pieces()`), their cells as
  before. D-071's keep is unchanged and per piece.
- **A ring appears whole**: it shows once every piece of its tile plays a set built or kept while
  it pulsed (`ring_ready()`); a piece shows while a shown ring's tile holds it. Outline cells
  are cut against the shown rings' tiles, which their pieces fill exactly, as before. **Its arc
  too (review of PR 55):** a piece another ring already shows that the starting ring reaches is
  on screen, so rebuilding it first drew part of the new arc before the ring's own pieces had
  frames, and left it there if one of them was refused. Such a piece's rebuild can wait
  (`waits_for_ring()`) until every piece of the starting ring that nothing shows plays a set
  built while it pulsed; it keeps its old set meanwhile. The rule, in priority order (review of
  PR 55, round 3: the first version waited unconditionally, so a set still drawing a ring that
  stopped in the same change stayed on screen until the starting ring showed, and for good when
  the starting ring's own piece was refused): (i) a piece whose playing set draws a pulse that
  has stopped (a ring off or left without memory, a room off or in another colour) is rebuilt at
  once and never waits, so a stopped pulse leaves the screen with that piece's own rebuild;
  (ii) it never waits on a piece that is not on its way (refused and waiting for its retry, or
  not asked for, as after a capture that failed); (iii) only otherwise does it wait. So the arc
  appears in a shared piece with the ring, in the same adoption, only where nothing in that
  piece stopped and the ring's own pieces are being built (two rings side by side, the first
  review's case). Where (i) applies the starting ring's arc can show in that piece before the
  ring does, one rebuild ahead of it (the reviewer's probe: rings 0 and 1 showing, then ring 1
  off and ring 2 on in one change: ring 2's arc in the pieces ring 0 shared with ring 1); where
  (ii) applies it shows there, its ring hidden, until the refused piece's retry succeeds (5 s,
  or longer under steady pressure). Both are accepted: a stopped pulse on screen says something
  false about the house, a starting one early says something true a moment soon. **Not
  covered:** where two or more of the ring's pieces are already shown (the middle of a
  dense row, every piece of whose tile a neighbour shows), its arc appears in them one rebuild
  apart, as the per-tile layer showed it in its neighbours' tiles; adopting them together would
  hold a second set for each until the last is built, which `need_at()` does not count (issue
  57, which tracks (i)'s and (ii)'s early arcs too). Guards: `pulse_pieces_test.cpp` "a starting
  ring's arc shows nowhere on screen before the ring does" (nothing stopped: the whole screen at
  a still clock against the screen before it started, every unit step until its marker shows,
  then the per-tile composition, red without the wait, 52 steps differing; with its own piece
  refused, nothing until the refusal, then the shared piece rebuilt and ring 1 whole after the
  retry, red without (ii)), and "a stopped ring's arc leaves the screen with its pieces' own
  rebuild" (the probe: at every unit step every pixel is what ring 0 alone or rings 0 and 2
  draw; ring 1's arc gone before any piece of ring 2's alone has frames; with ring 2's own piece
  refused, gone too, ring 2 hidden, `starved_units` 1, ring 0 shown throughout, and every shown
  piece back on the layer's own frame time after the retry; red without (i): 1,368 px of ring
  1's arc still on screen when ring 2's own piece had frames, and left for good with it refused;
  a control, ring 1 stopping alone, leaves ring 0's screen exactly).
- **Undeferred, a ring moves whole** (`tick()`, `find_groups()`): without a presenter (the
  host's default, and the panel's fallback with no frame player) the layer invalidates what it
  shows, at most `PulseBudget::max_invalidations` (20) areas a tick, as before. Per piece that cap
  bound at once (every piece changes frame at the same moment, all at phase 0) and was walked from
  piece 0: pieces of one ring showed two moments for a tick, and the last pieces always waited.
  Now the shown pieces are kept in groups (the pieces of shown rings joined through shared
  pieces, found whenever visibility changes); a group whose frame changed is pointed at it whole
  and its box invalidated as one area, groups that do not fit wait whole, and the next tick
  starts with the first of them. A group's box repaints the pixels between its pieces too (map,
  outlines under rings that do not pulse), which LVGL renders from the scene. Guard:
  `pulse_pieces_test.cpp`, the dense row and ten rings apart, undeferred: no ring's pieces show
  two frames at any tick (2,610 splits before), every piece shows the clock's frame at once with
  room for every group and within two ticks at a cap of 4 areas (32 ticks when every tick starts
  at the first group). `PulseStats::frames` counts a ring's frame when its pieces move to it,
  from the moment its first shown piece shows, not from the clock: a group that waited its turn
  was counted on the tick it did not move, and moved the baseline for dropped frames (review of
  PR 55); dropped frames are the frames between two counted ones on the grid the ring's
  group plays (its frame time, an older set's coarser one, or both on their least common
  multiple across a rate step; counted at the clock's rate, a coarser grid's every move looked
  like a skip: 36 a cycle on a 132 ms grid against 33, review of PR 55). Guards: "undeferred, a
  ring's frame is counted when its pieces move, not before" (two groups, one area a tick: each
  tick adds exactly the rings whose pieces moved, nothing dropped), and "frames dropped are
  counted on the grid the group plays" (a step to a finer rate, ticked every 16 ms: none dropped
  on the old coarser sets or on the grid of both, 36 a cycle each before; a jump of five grid
  frames counts four).
- **A ring plays one moment across a rate change** (`find_groups()`, `Tile::play_ms`): a step
  to a finer rate keeps the old sets playing while every piece is rebuilt one at a time, so for
  that window a ring's pieces held sets of two frame times (say 44 and 66 ms) and showed
  different moments (at 44 ms, one piece the 44 ms sample, its neighbour the 0 ms one; review of
  PR 55). Per tile a ring was one set and could not. A group whose shown sets differ in frame
  time now plays on their least common multiple (44 and 66 give 132 ms, /4; every such multiple
  is on the ladder and divides the cycle): `frame_index()` and `anim_piece()` (every step-th
  frame, held for the grid's time) pick the same moment for every piece, and a piece whose grid
  changes is revoked from the present table and admitted again at its next frame. Once every
  piece has its new set the group plays its own frame time again. The wait for a starting ring
  (`waits_for_ring()`, above) no longer holds a piece on its old set while a piece it waited on
  is refused (round 3 of the review), and a refused piece holds no set, so a refusal does not
  keep a group on the coarser grid. The price is the coarser grid
  for the rebuild's duration. A step to a coarser rate frees every set first, so a ring shows
  only once all its pieces have the new one. Guard: `pulse_pieces_test.cpp` "across a step to a
  finer rate a ring's pieces show one moment" (a ring cut by an idle pin, the budget at its own
  need so a second ring stopping steps the rate finer; at every unit step and 43 clock times,
  every shown piece's moment as LVGL is pointed and as a presenter would push it; red without
  the grid, 1,664 pieces at another moment).
- **A ring stops whole** (`freeze_group()`): D-082's freeze rule (a piece the open detail
  reaches stays on its frame) now stops every piece of every shown ring whose tile holds that
  piece, and so on through those rings' pieces (a shared piece cannot animate one ring and hold
  another), all on the same moment; a piece of such a ring whose frame comes due while the
  detail is open stops too. Per tile a ring was usually one view and froze whole; per piece the
  card's edge froze only the pieces it touched. Since D-083 nothing in normal operation puts the
  detail over the map, so this is the safety net's behaviour. A change over one frozen piece
  still thaws only it (D-082); its next frame, the detail still open, stops it again, at the
  moment the rest of its group already shows (`freeze_group()` takes the moment from a member
  frozen in the present table and leaves frozen members' descriptors alone). The first version
  pointed the whole group at the thawed piece's new frame: the other pieces' descriptors moved
  but, frozen, they were never redrawn, so the panel kept the old moment there while the thawed
  piece showed the new one, and their descriptors no longer matched the panel (review). Guard:
  `present_table_test.cpp` "a piece thawed alone in a still ring freezes again at the ring's
  moment" (the panel against LVGL's render, and every piece's descriptor where it was; red
  before, 123,486 pixels differing over ten steps). **Not covered:** `freeze_group()` takes the
  first frozen member's moment, so two groups frozen apart (at different moments) that a ring
  starting between them joins keep their two moments: the joining pieces stop at the first
  one's, the other group's frozen pieces stay at theirs. Redrawing those at one moment would
  need a change to the Screen's freeze path (it never redraws a frozen piece) and a test of its
  own; left, since it takes the detail open over two rings' pieces while a third starts between
  them, and since D-083 nothing puts the detail over the map in normal operation (review of
  PR 55, round 3). Pieces
  refused as partly covered are not stopped: LVGL draws each of their frames, so they animate
  with their ring. Guard: `present_table_test.cpp`'s safety-net cases count frozen pieces of the
  rings the card reaches (`frozen_with_ring` > 0) and admitted pieces in a ring with a frozen
  piece (`moving_in_still` == 0; 11 and 15 with the group freeze removed).
- **A refused buffer frees the unit** (`starve()`): whatever it played is no longer what would
  be built (a ring started or stopped, a room's colour or the map under it changed), so nothing
  old is left on screen to say otherwise. Every ring whose tile holds a refused ring piece waits
  for it, hidden (a ring appears whole); a refused cell hides its room's outline (an outline
  appears whole). Per tile a refusal hid one ring; per piece it hides every ring sharing the
  piece, a wider blast radius accepted here because a refusal should not happen: `need_at()`
  fits the budget, so a refusal says the port holds less than the budget promised, which is the
  embedder's to see (`PulseStats::alloc_failures`, and `starved_units`, the `starved` count on
  the `perf work` line: units refused and waiting), and D-064's guard pauses builds. A refused
  unit is asked again `kStarveRetryMs` (5 s) after the refusal while a pulse needs it, or sooner
  if something changes under it, never at once (under steady pressure it would only be refused
  again). A refusal does not step the rate down, for the same reason. **Withdrawn (review of
  PR 55):** the first rounds kept a refused unit's old set playing so the rings sharing it stayed
  shown, then counted it as stale, retried it on a timer and freed it once a retry was refused
  while it drew a stopped pulse. Each round found another state the kept set showed wrongly: a
  stopped ring's arc animating indefinitely, a started ring marked current on frames that never
  drew it, and last a room outline cell keeping a Danger colour after its room turned Warn
  (the same keep applied to cells, which draws no stopped pulse, so it was never freed). The
  freeing rule has none of these by construction, and its cost falls only where the port breaks
  its promise. A build plans into the job's own lists (reserved at construction), and a unit's
  lists change only when a set is adopted with them, so a discarded build (its unit changed
  while it was composed) leaves the playing set described by its own plan (Codex, review of
  PR 55: the first version swapped the unit's lists into the job). Guard: `pulse_pieces_test.cpp`,
  a refused rebuild of a shared piece (both rings hidden, the piece freed and counted, nothing
  pending; rebuilt at the next change and equal to the per-tile composition), a refused rebuild
  for a starting ring (both hidden; rebuilt with it, equal), a refused rebuild after a ring stops
  (freed at once, so no stopped arc; not asked before 5 s; given memory then, rebuilt without it;
  refused again, still freed and asked again 5 s later), a room's colour change refused in every
  cell (no cell shown in the old colour, the cells counted; rebuilt at the retry), and a refused
  first build (only the starting ring waits). All but the last are red on the keep rule.
- **Memory:** `need_at()` counts every live piece's captures and frames, and the largest pair of
  one piece's replacement set and its tables (a table per pulsing ring whose reach meets it and
  per pulsing room reaching it, at most 16 of each): the peak of a rebuild, exactly, with one
  bounded exception. A rebuild out on a threaded worker for a piece that stops being live (the
  only ring holding it stops) is cancelled, but the worker holds its captures, tables and new set
  until the main loop polls it back (within one of the worker's steps): for that window
  `bytes_in_use()` can pass `need_at()` by at most that one job's bytes, and only on a threaded
  worker (inline, the cancel collects it at once). Not counted in the need: it would charge every
  step of the ladder for a window one step long. The same window opens when the layer changes
  (or a cell is refitted) with a job out: every piece is released and laid out again, the job
  is cancelled, and it holds the old size's captures, tables and set until polled back, within
  the same one job's bytes. A second case followed from it and is closed: the job's captures
  came back into the re-laid unit, still live at its new size, and stayed there until it was
  next captured, more than the need counts for it (64 KiB over for a 128 x 128 piece cut
  smaller). `collect_job()` now releases captures of another size (review of PR 55; guard:
  `pulse_pieces_test.cpp` "a threaded job out across a layer change returns no captures of the
  old size", red before: 131,072 bytes held against 65,536 of staging). Jobs, the worker hand-off,
  `verify_shown()` and the canaries are D-069's and D-053's, with the piece as the unit;
  `verify_shown()` also checks that a shown piece belongs to a shown ring's tile and that a shown
  ring's tile has no piece hidden.
- **Objects:** ring pieces are images in one container the map's size
  (`ScreenWidgets::ring_pulse`, with D-053's cover callback for joined repaints), as many as the
  largest layer's cut; each pin keeps an empty marker the size and place of its ring's tile
  (`pin_pulse`), shown while the ring is. Present table slots are one per ring piece of the
  largest cut, then four per cell; `present.cpp` and
  `frame_player.cpp` are unchanged (pieces were already their unit).
- **The hashes hold on any IEEE libm** (review of PR 55): composition uses only correctly
  rounded operations (`-ffp-contract=off`, `std::sqrt`), except the room outlines' opacity per
  step, which came from `std::cos`. At steps 4, 8, 16 and 20 that float expression lands on a
  whole number before truncation (131.0, 214.0, 214.0, 131.000015), and `cos` is not correctly
  rounded in every libm, so one ulp would turn 131 into 130 and change every hash with a room in
  it. `PulseLayer::kRoomOpa` now holds the values as numbers (those the hashes were made from);
  `pulse_pieces_test.cpp` recomputes the ease in long double with a margin. The ring alpha and
  keyline tables use only `+ - * /` and need no table. Elsewhere, outside composition, core's
  heat field uses `std::pow` (for a non-integer power) and hit-testing `std::hypot`: the same class of risk for the heat
  goldens, not addressed here.
- **Step 2 later** changes only `FrameSet` behind the piece (spans and a live buffer per piece);
  nothing outside `PulseLayer` reads a piece's frames but through `AnimPiece` and the descriptor.

**Measured (host).** `plant_rows()` (fictional, 30 plants; `hearthmap_pulse_measure rows`), soil,
need in KiB at /1, 4/3, /2, /4, /8, with N plants thirsty, densest first, per tile then per piece:

| N | per tile | per piece | ring px, tiles / pieces |
|---|---|---|---|
| 4 | 8,903 / 6,810 / 4,716 / 2,623 / 1,576 | 6,059 / 4,624 / 3,189 / 1,754 / 1,037 | 59,520 / 40,064 |
| 8 | 16,774 / 12,820 / 8,866 / 4,912 / 2,935 | 11,806 / 9,016 / 6,226 / 3,436 / 2,041 | 118,080 / 76,608 |
| 12 | 22,775 / 17,381 / 11,987 / 6,593 / 3,896 | 15,091 / 11,509 / 7,927 / 4,345 / 2,554 | 179,520 / 109,376 |
| 16 | 28,776 / 21,942 / 15,108 / 8,274 / 4,857 | 18,992 / 14,474 / 9,956 / 5,438 / 3,179 | 240,960 / 149,312 |
| 20 | 34,777 / 26,503 / 18,229 / 9,955 / 5,818 | 22,193 / 16,907 / 11,621 / 6,335 / 3,692 | 302,400 / 182,080 |
| 24 | 41,672 / 31,754 / 21,836 / 11,918 / 6,959 | 26,888 / 20,486 / 14,084 / 7,682 / 4,481 | 361,920 / 219,072 |
| 28 | 47,476 / 36,166 / 24,855 / 13,544 / 7,889 | 31,193 / 23,766 / 16,343 / 8,920 / 5,209 | 421,440 / 263,232 |
| 30 | 50,068 / 38,134 / 26,199 / 14,264 / 8,297 | 33,034 / 25,164 / 17,297 / 9,430 / 5,497 | 450,240 / 284,352 |

Spread evenly instead, N = 4 is 12,166 against 11,404 KiB at /1 (the four tiles barely overlap)
and the two orders meet at N = 30. The example flat (`examples/flat/`, 8 plants whose rings do
not overlap) is unchanged within a few KiB: at /2, 5,168 against 5,165 (N = 4) and 8,527 against
8,524 (N = 8), with 9 and 13 pieces for 4 and 8 tiles (its other pins' tiles cut them). With the
default `plant_rows()` readings (18 rings) /2 needs 12,045 KiB (17,579 before), and 18 MiB now
runs 4/3 where it ran /2. **Pixels:** the whole screen, hashed at 48 moments of a cycle at every
rate step, is identical before and after for the example (N = 1, 2, 4, 8), `plant_rows()` (N = 2,
3, 8, 16, 30); ctest holds 1,920 of these hashes (below). **Rebuild** (all 30 thirsty at /2, the densest plant watered, then thirsty again; this
includes the heat change in its room, not only the ring): 1.94 and 2.31 Mpx-frames composed
before (324 and 385 ms at the panel's assumed 6 Mpx/s), 1.39 and 1.47 now (231 and 246 ms), and
captures 1,044 and 1,075 kpx against 736 and 743. **Pushes** at /2, the panel's 128 x 128 batches:
623 a second before and after, 5.05 Mpx/s both, 134 pieces admitted against 106: neighbouring
pieces go out in one batch (D-082). **Trade:** where pins that are not pulsing sit among pulsing
ones, their tiles still cut the pulsing tiles (the cut is fixed for every pin), so there are more,
smaller pieces: a few more checks under a press (D-083's amendment) and, on a denser house than
`plant_rows()`, more pushes for the same pixels. The cut per layer removes that for pins of other
layers, not for watered plants among thirsty ones (they can pulse on the same layer).
`hearthmap_pulse_measure` at /2, all plants thirsty, soil, all-pins cut then per-layer cut:
`plant_rows()` (plants only) 59 and 59 pieces, 13 and 13 with a side of 8 px or less, 623 and 623
pushes a second (its press-ring bounds stay at 12 checks, 9 admissions, 6 fallbacks); the example
30 and 9 pieces, 1 and 0 slivers, 423 and 392 pushes a second (392 per tile: its plants' tiles
do not overlap). Need rises by 3 KiB (the capture staging is sized for the largest piece of any
layer). Merging a sliver into a neighbour was considered and not built: the merge pass already
joins every pair inside the same tiles whose union is a rectangle, so a sliver's neighbours sit
in other tiles, and a merged piece would be partly inside a tile, breaking the rule that a piece
needs frames exactly while a pulsing ring's tile holds it (it would hold frames for pixels no
pulsing tile covers). Room outline cells are unchanged (their storage
was not shared). **Guard:** `ui_lvgl/tests/pulse_pieces_test.cpp`: the cut is disjoint, each piece
inside or outside every tile, and the union of the tiles; every frame of every live piece, and
every pixel of every pulsing tile as LVGL draws the screen at seven moments, equals the per-tile
composition of the same moment (`PulseLayer::tile_reference()`, the old list built word for word)
of the tile the test itself puts on top there (the last pulsing ring in config order whose tile
holds it), at every rate step, for two and three overlapping rings, a dense row and rings over two
pulsing rooms; ctest's `pulse.frames.*` cases run the tool's `frames` mode on `plant_rows()` and
the example (soil, temperature, humidity, air) against 1,920 whole-screen hashes the per-tile
layer printed (`host/tests/pulse_frames/`, from d23597d's ui_lvgl): neither leans on the pieces'
planning code (a review found the first version picked its tile through it, so `top_ring()`
returning the first pulsing ring of a cover passed every test; both are red on that now); `need_at()` equals the peak the layer and the memory port measure through
a full rebuild, for 1 to 6 rings of the dense row at every step; the dense row's bytes at /2 are
pinned and equal the per-piece sum over the union; the threaded window above is measured with a
manual worker (held 3.81 MB against a need of 2.69, within the job's 1.57) and the layer is
within the need once it is polled back; 18 pins in a cluster are counted as crowded and the
need is still the measured peak (red when `planned()` lists past the limit); a ring stopping and starting rebuilds exactly
the pieces it reaches and frees exactly those only its tile held, with nothing else captured, and
stays hidden until every piece shows it (stepped a unit at a time, in two scenes: the last of
three rings, and a ring in the middle of the dense row whose every piece a neighbour already
shows; red when `ring_ready()` ignores `current`); a ring admitted from the waiting list is
captured exactly once per piece of its tile and nowhere else (`screen_test.cpp`); a ring left
waiting for memory captures nothing.
`host/tests/present_table_test.cpp` "plant rows: every ring pixel's frames are stored once"
(red on the per-tile code: ring units 276,480 px against a union of 176,128, need at /2
18,000,896 bytes against 12,334,224). Every test written for this was seen to fail on a mutation
of the code it guards (owner first dropped, tables left out of the need, every touched piece
rebuilt, a ring shown without its pieces current, every list taken as matching, the cut's cover
left out). **Not verified on the panel:** memory, push and compose times there, and whether
render_area() crops on the device's draw path exactly as on the host (the host's hashes say so
for the host). **Would change if:** the panel shows the finer cut's pushes costing more than the
memory buys (then cut per layer), or step 2 lands (the frame format changes behind the piece).

### D-086 A two-week pilot of a "really dry?" soil rule, with one feedback button (provisional)

**Question (issue 48):** probes in pots that
get sun read low every afternoon, when the topsoil round them dries, and recover overnight with
no water, so the panel calls them thirsty every sunny afternoon. **The owner's decision
(2026-12-13): a two-week pilot of one rule, plus one button to record when the panel's
recommendation for a plant was noticeably wrong; no heat guard, no prediction.** The rule and its
recommended constants come from an offline study over real history (not in this repo): far
fewer afternoon false-dry flags, at the cost of noticing a real dry-out up to a day late (up to about 30 hours when the latest
morning has fewer than four buckets and the rule falls back to the morning before, within its 30 h
limit).
(1) **Config:** `soil.rule: raw | plateau` (schema `$defs/soil`, `config.h` `SoilConfig`), default
`raw`, so every existing config is unchanged; `validate()`, the defaults check, the host parser,
the codegen, the editor (a select, round-tripped) and the example (`raw`, written out) move
together. (2) **The rule** (`core/include/hearthmap/soil_rule.h`, pure): P is the median of the
pot's history buckets starting 03:00 to 06:30 local time (at least 4 non-empty, completed
buckets, 2 h; the study's statement said 3, which at 30-minute buckets is only 1.5 h), valid
from 06:30, used up to 30 h after; the newer of the two latest nights, else the older one within
its 30 h. **E = max(live, P)** whenever a P is usable, and the live reading
otherwise: nothing else feeds it. Changed in review round 1 (PR 56): the first version used the
live reading whenever a watering had been detected after P's window began, and a review probe
showed how that misfires: a gap in history during the afternoon recovery (a Home Assistant
disconnect, or any reboot or OTA, since seeding leaves the current and last hour empty), or a
fast recovery after hours at the bottom, put the first bucket back 10 points above the bottom of
the dip, which read as a watering, and E fell back to the live reading: a pot whose P was 55 %
was called dry at 28 %. A real watering raises the live reading, so max(live, P) follows it at
once; the branch only ever mattered when the detection was false, and then it produced a false
"dry". **A watering is a display flag only** ("watered today" in the detail, `watered` in the
record): a bucket since local midnight (the one in progress included) at least 10 sensor points
above the highest of the 6 buckets (3 h) before it, all 6 holding a value (a reading returning
from a gap is not compared with what survived before it), and whose next bucket, once it exists and holds a
value, is still at least 5 points above that highest (a spike that falls back is not water). So
"watered today" can show during the rising bucket, before a following bucket exists; the check applies
only once that bucket holds a value, and the flag is withdrawn then if the rise did not persist. The
study's confirm-or-forget step (a watering the next P did not raise by 3 points was forgotten) is
gone: the review found it almost never applied, and with the flag for display only nothing
depends on it. A fast recovery with no water can still set the flag; it cannot make the pot read
dry. The version string stays `plateau-1`: it was never flashed or recorded outside tests.
**Constants and the study** (corrected in review round 1; the first version said "every constant
is the study's"): the study measured on hourly means; its recommended panel rule was stated on
30-minute buckets, and these constants are those recommended values translated to the panel's
30-minute buckets, not verified at that resolution: that is one of the things the pilot tests.
Every constant is named, and the version is `kSoilRuleVersion` = `plateau-1`. **Units:** history
buckets hold the calibrated fraction (1 - thirst, clamped to 0..1, D-081), not raw values; the
study's points are raw sensor points, the unit `dry` and `wet` are written in, so the rule works
in fractions and converts each threshold with the pin's span, points / |wet - dry|. A reading
beyond the calibrated span is clamped before storage, so a jump that starts below `dry` or ends
above `wet` counts only its part inside the span. **Time:** core takes no clock and no zone; the
embedder passes the two latest nights' windows and today's local midnight as UTC instants
(`mornings.h`, `MorningWindows`), computed by `morning_windows(now, offset_at)` from the
embedder's zone as a callable, so each night uses the offset in force that night: a
daylight-saving change inside the window makes it an hour longer or shorter, and the night
before keeps its own offset. On the panel the zone is ESPHome's (`ESPTime::from_epoch_local()`'s
fields turned into an offset, `components/hearthmap/local_offset.h`, host-tested); the host
uses a fixed offset. No windows (the panel's clock not valid yet): no P, the live reading is
judged. A stale reading stays stale (E is not computed). **After a reboot** (added in review
round 1): until a pot's history has arrived, every pot used to be judged on its live reading, so
a reboot at 15:00 had sunny pots show thirsty, fill the HUD and pulse, then clear one by one as
the seed came in, and a press in that minute recorded the live reading. Now, under the plateau
rule with seeding on, every moisture series starts *pending* (`HistorySeries::pending`, set by
the component, so core stays pure); while it is, a dry verdict reached on the live reading alone
is held (`SoilRuleResult::held`: severity Ok, no pulse, no HUD row; the reading is still shown,
in a neutral colour without "happy", with the note "history loading"; the record says
`verdict=held`; a held pot contributes no soil sample to its room's colour, so it does not itself colour the
room dry; another dry pot in the same room still can). The wet side is never held, and neither is a pot judged with a usable P (one
exists whether or not E came from it): a pot already dry at dawn shows dry. A series stops pending when its own seed reply
arrives (whatever it says), when the first seeding round is over, or 3 minutes after the API
first connected (`SeedHold`, `kSeedHoldMs`, host-tested), whichever is first; it never pends
again. **The hold also ends without history:** a refused or empty seed reply, the first round
ending with the pot still unanswered, and the 3-minute timeout each end it, and after that a dry
verdict comes from the live reading alone, as under the raw rule. The hold exists only when history seeding is on (`history_seed: true`, the default) under the
plateau rule: with `history_seed: false`, or with no moisture series, nothing is ever pending, and a
dry live reading is judged immediately after boot. (3) **Where it applies:**
`build_view_model()` re-judges each pot's primary assessment on E (`PinView::soil` carries the
rule's result), **on the dry side only** (`judge_on_effective()`): only when the live reading is
drier than the happy range, and then never wetter than the happy range's wet end. A pot whose
live reading is in range or too wet is judged, and shown, on that reading: the rule is about
afternoons that read falsely dry, and a too-wet night must not call a pot in range "too wet" all
afternoon (review round 1 found exactly that: last night 95 % above `happy_max` 90 %, live 80 %,
judged too wet, the room pulsing, the record `verdict=wet`). So the badge, the ring, the room's pulse, the HUD and its order, the detail's
moisture row and verdict all follow it; `heat_samples()` takes the same `HistorySource`, so the
room's soil colour does too; given the view model just built it reuses each pot's judgement
rather than running the rule again (review round 1), so the rule runs once per pot per refresh:
about 0.3 µs a pot on the host (Apple silicon, -O2, a full week's ring at 06:29, the longest
scan), 10 µs for 33 pots. Not measured on the panel. Rejected: changing `assess()` (it has no history, and every other
caller would need one), or a second "effective" field the UI would have to choose between (a
claim made twice can disagree). (4) **The detail** (`detail_layout.h`, `DetailShape::soil_note`):
with the rule on, a pot's moisture block gets a line under its legend: "now 18%, last night 55%"
when E came from the plateau, "watered today" after a watering, both "now N%, night M%,
watered" (to fit 312 px), "history loading" while a dry verdict is held after a boot; the main
value and verdict are E's (formatted into a fixed buffer, `SoilNote`, no allocation per update).
(5) **The button**
(`core/include/hearthmap/feedback.h`, `FeedbackButton`, pure, an injected millisecond clock):
"Wrong?"; a press shows "Noted, undo" for 5 s, a second tap undoes it; then the press is
committed: recorded and "Saved" when the embedder can record (Home Assistant connected), "Not
saved" otherwise, never pretending: also when connected but nothing was sent (the record did not
format, or an entity is missing; `FeedbackButton::not_recorded()`, review round 1), which also
leaves the plant out of the debounce. A press on a plant saved under 5 minutes ago is not recorded
again ("Saved"), while it is among the last 16 plants saved (`kFeedbackRemembered`; past that the
oldest is forgotten, review round 2); a press on another plant commits the pending one at once. The button is offered
under the raw rule too, on purpose: the record says `rule=raw`, so presses under the raw rule are
the pilot's baseline. Plant and soil pins only (`show_feedback()`; the view model carries `detail_feedback`, cleared by every build, so an
embedder that does not offer it shows no button). Touch routing: `Touch::detail_feedback` sends
`UiEvent::Feedback` while the detail is open, in either placement; `apply()` ignores it. Placed
beside the sidebar's back pill (the pill gives up 156 px and reads "Thirsty"), or left of the
takeover's close control (the title, and in the compact form the room line, give way); 20 px
text, a 48 px target. Layout tested for every shape with and without the note and the button,
down to the sidebar's 692 px and a 480 x 480 takeover. **Measured on the host** (the D-083
sidebar test, the button now pressed through LVGL and committed): 0 map refreshes, 0 px of the
map invalidated, 0 checks, admissions, restarts or frozen pieces; the press 1 refresh of 7.1 kpx,
the commit 1 of 4.4 kpx, all inside the card. Not measured on the panel. (6) **Recording**
(`feedback: true`, default false): the component creates through ESPHome 2026.11.0's own codegen
(`event.new_event(..., event_types=...)`, `text_sensor.new_text_sensor()`, both domains
auto-loaded) an event entity "Plant feedback" whose event types are the plant and soil pins' ids
(from the config at build time; the native API sends an event's type as a byte index with 255
meaning none, so indices 0 to 254: at most 255, refused at config time beyond that; corrected
in review round 2 from 254, one short) and a text sensor "Plant
feedback detail". On a committed press it sets the text sensor to a record of what the panel
showed at the press, then fires the event with the pin's id: `pin=...;seq=3;at=2026-12-14T15:04:05;
boot=5e1f02a7;rule=plateau-1;verdict=ok;e=55;now=18;p=55;happy_min=40;soon=30;dry=10;watered=0`
(`components/hearthmap/feedback_record.h`; moisture in percent of the calibrated span, "-" when
absent; under 220 characters with the schema's longest id, Home Assistant's limit being 255).
**Order and pairing** (corrected in review round 1; the first version's comment claimed the
record arrived first): in ESPHome 2026.11.0 the API sends an EventResponse at once
(`api_connection.h`, `should_send_immediately_()`) while a text sensor state waits in the
deferred batch (`batch_delay`, 100 ms by default), so Home Assistant usually sees the event
about 100 ms *before* the record (if the event cannot be written at once it is queued behind the
record instead). Forcing the order cheaply was considered and rejected: delaying the event past
`batch_delay` (a timeout, or a later loop pass) depends on the configured delay and on the socket
being writable, so it would be a timing hope, not a guarantee. Instead the record is built to be
paired: `seq` (presses that reached "Noted" since boot: a press that sends nothing keeps its number: undone,
Home Assistant disconnected when the 5 s ended, or its record could not be formed; the undo tap and a
debounced press take none, so a gap in `seq` is not always an undo), `at` (the panel's local time of the press, "-" before
its clock is valid) and `boot` (a random id drawn at boot) make every record unique, which also
matters because Home Assistant records a text state only when it changes (a repeat press with
unchanged readings would otherwise leave an event with no new row). The review pairs an event
with the text row of the same pin that arrives within a few seconds of it, either side. No Home Assistant configuration is
needed; `feedback_event:` and `feedback_detail:` override the entities like any ESPHome entity.
Chosen over YAML-declared entities referenced by id (more configuration on the owner's side, and
the event types would have to be typed by hand from the pin ids) because creating them from an
external component is what ESPHome's own platforms do. The event is the button's product event;
nothing else is logged but `feedback recorded (<pin id>)`. **Verified:** the ESPHome 2026.11.0
source of `event`, `text_sensor`, the entity helpers, the id pass and the API's event message;
everything above on the host. **Not verified:** any of it on the panel, `esphome config` and a
firmware compile with `feedback: true` (CI's esphome-config job validates the example, which now
turns it on; the glue in `hearthmap_component.cpp` is compiled only by a firmware build), the
event and text sensor reaching Home Assistant through the native API (and the order above, read
from the source, not observed), that the `boot` id, drawn from `random_uint32()` in `setup()`,
differs between two boots (to be checked on the panel), and the panel's time zone giving the right windows across a real daylight-saving
change. **Would change if:** the pilot's review (offline, from Home Assistant's history) prefers
another rule or constants (a new version string); the owner wants a heat guard or a prediction
(issue 48's later steps); or the records need to outlive the recorder's retention.
