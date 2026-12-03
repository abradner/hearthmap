# ui_lvgl/

Turns core's `ViewModel` (`core/include/hearthmap/view_model.h`) into an LVGL 9.6 object tree
for the 1280 x 800 landscape screen, and keeps it up to date by diffing. Depends on core and LVGL
only: no ESPHome, no Home Assistant, no SDL, no clock, no file I/O (`AGENTS.md` §4). It draws; it
decides nothing a test would want to check (principle 2).

Its visual contract is the approved UI spec (mockup A); the sample render in
[`docs/img/ui-thirsty-many-soil.png`](../docs/img/ui-thirsty-many-soil.png) shows the result.

## Interface

| Header | What |
|---|---|
| `hearthmap/ui/screen.h` | `Screen`: builds the tree once per config, `update(vm, header, now[, status])` diffs; `SourceStatus` carries what the view model does not (offline, re-stamped times, a heat image behind the layer, D-046) |
| `hearthmap/ui/ports.h` | `EventSink` (taps become core `UiEvent`s) and `ImageProvider` (plant photos) |
| `hearthmap/ui/heat_image.h` | `HeatRasterizer` (cells to pixels, room-clipped) and `colour_cells` (core's `ColourLut`) |
| `hearthmap/ui/fonts.h` | `Fonts`: the only place font choice lives |
| `hearthmap/ui/format.h` | Value text, moisture percent, ring length, verdicts, status colours, the house summary's words |
| `hearthmap/ui/theme.h` | The spec's colours and fixed geometry |
| `hearthmap/ui/blitter.h` | `Blitter` (RGB565 copy, fill, constant-alpha blend, 2x scale; clipped) and `SoftwareBlitter`, the portable default (D-054, D-057) |
| `hearthmap/ui/memory.h` | `BulkMemory`, the embedder's memory port: every buffer the UI sizes by pixels, cells or pulses comes from it (`BulkBuffer`, `BulkVector`, `make_bulk`), never from plain `new` (D-064). The host's is malloc; the panel's is PSRAM only |
| `hearthmap/ui/present.h` | `Presenter` (an opaque tile straight to the panel), `NoPresenter` (the host's), `present_check()` and `show_tile_frame()`: an animated tile's next frame without an LVGL refresh when that is safe, an invalidation when not (D-058) |

The embedder owns the memory port (installed with `set_bulk_memory()` before the first Screen or
rasterizer is made), the heat image buffer (`HeatRasterizer::pixel_count()` RGB565 pixels) and
its `lv_image_dsc_t`, the UI state (core's `UiState`), and the clock. A frame is:

```
build_view_model(config, readings, now, ui_state, vm)            // core, reuse form
heat_samples(...); compute_heat_field(...); colour_cells(...);   // only when the layer or data changed
rasterizer.render(field, cell_colours, heat_pixels); screen.invalidate_heat();
screen.update(vm, header_text, now);            // header_text.summary = summary_text(vm.summary)
```

`host/src/app.cpp` is the reference composition on the host. The device
(`components/hearthmap/`) splits the heat work from the view update so taps never wait for it,
and passes a `SourceStatus` (D-046, D-047).

## Behaviour worth knowing

- **Diffing.** Each widget's shown state (text, colours, flags, ring length) is computed and
  compared with the previous update; LVGL is touched only where it changed. `Screen::writes()`
  counts the touches and the tests pin it. A value change below display precision writes nothing.
- **Touch.** Pins are not click targets: a tap in the map area is `TapMap` with the tap point,
  and core's `hit_test()` decides what was hit. Tabs send `SelectLayer`, HUD cards
  `TapHudItem`. While the overlay is open its scrim takes every tap outside the card (it draws nothing and is
  only the card's size, but its click area reaches past every screen edge, D-052): a tap on it
  sends `CloseOverlay`, a tap on the card sends nothing (`docs/decisions.md` D-013, amended).
- **Heat image.** Colour is resolved per heat cell through core's `ColourLut`, never per pixel.
  The rasterizer blends neighbouring cells of the pixel's own room in integer arithmetic (so the
  image is bit-identical across compilers), draws outdoor rooms in the outdoor fill, and draws
  rooms with no data as stripes. It allocates only in its constructor.
- **Layout rules for real configs.** HUD names, HUD room names and the overlay title stay on
  one line and end in an ellipsis (a DOTS label with content height wraps, so the height is
  pinned to one line). Room labels are limited to their room's width, dropped when fewer than
  three characters fit, and placed in the first corner of the room's bounding box (top-left,
  top-right, bottom-left, bottom-right) that is inside the room and clear of every pin, badge and
  the widest value pill a plain pin may show; else top-left. This depends on the config only, so
  updates never move a label. The HUD gap shrinks from 10 px (never below 4) so `max_items`
  cards and the "+N more" line end 12 px above the bottom edge; the spec's cap of 7 fits.
- **Pulses are pre-rendered sprites** (D-053, `src/pulse_layer.h`). Every danger ring and room
  outline is an opaque RGB565 image above the pins. What lies under it is captured once through
  LVGL's own renderer (`render_area()`, twice: without and with the pins), and each frame is
  composed by `SpriteComposer::compose()` from look-up tables (ring alpha by distance, outline
  coverage), keeping the pins' pixels; LVGL only copies the tile. Rings run 20 frames over 1.6 s
  (radius 26 to 52 px, fading), room outlines 14 eased steps over 2.8 s; one LVGL timer (16 ms)
  shows the frame for LVGL's tick, so a slow loop drops frames. Captures run in
  `Screen::prepare_step()`, which the embedder calls from its sliced work (the host until done);
  a change under a sprite (a pin's look, a new heat image) marks it for recapture. Memory is
  bounded by `ScreenDeps::pulse_memory_bytes`; at most 4 outlines animate, others hold steady.
- **Walls and room labels are baked** into the heat image when memory allows (D-055):
  `prepare_step()` renders them through LVGL into memory (over black and white), and
  `Screen::bake_rows()` lays them over rows of each new heat image; with
  `SourceStatus::heat_baked` the objects are hidden and LVGL no longer draws them.
- **Large pixel moves go through `Blitter`** (`include/hearthmap/ui/blitter.h`: copy, fill,
  constant-alpha blend, 2x scale; `SoftwareBlitter` by default) and sprite frames through
  `SpriteComposer` (`sprite_composer.h`, per-pixel blends from tables); both replaceable through
  `ScreenDeps` (D-054).
- **The heat image is 16 strip images** over slices of the embedder's buffer (D-052). Each reports
  that it covers its area when opaque (LVGL 9.6's image widget never does without an opaque
  background of its own), so a refresh inside the map starts at the image instead of filling the
  background under it first. While the image is behind its layer every strip is hidden (the map
  shows the background under walls, labels and pins); when it catches up the strips come back
  one per 30 ms, so the new image is revealed in bands.
- **The overlay's history graphs** (D-081, `src/sparkline.h`). `ViewModel::overlay_history`
  holds two graphs; the overlay draws each as a 536 px wide opaque RGB565 image, 34 px from the
  card's right edge, with the scale's top and bottom values labelled in a gutter at its left
  (the scale auto-ranges, so it is labelled): the main graph up to 192 px tall (a plant's, or a
  climate pin's with up to three stats; 136 px with more), a climate pin's second quantity 56 px
  below it. Each shows the comfort band (the bar's green at 35 %) where it falls in range, with
  its dry and wet edges at 70 % where they are in range, a faint line and a foot tick at every
  local midnight, the line (3 px; 2 px in the small graph) broken at gaps, dots on the window's
  low and high, and the newest sample as a ringed dot at the right. Labels around it: the title,
  "low X  high Y" on its line, and under the main graph "-7d", weekday letters centred in each
  day that clear the ends, and "now Z". Each image is drawn by integer code into a buffer from the
  memory port the first time and again only when its graph changes, and placed on the 8 px grid
  with a cover check, so LVGL just copies it. Pass `Screen::sparkline_columns()` (520) to core as
  `HistorySource::columns`. A graph with too few samples says "No history yet" (or "History not
  shown: out of memory" when the port refuses the buffer). The rest of the card's text is one
  size step smaller than in round 1 (title 30 px, subtitle 20, verdict 24, stat values 26; 20 px
  is the floor) and its rows tighter.
- **LVGL 9.6 clipping.** `overflow_visible` alone no longer lets children draw outside their
  parent: they are clipped to the parent's extended draw area. Containers whose children stick
  out (pin value labels, badges) set one (`allow_overflow()` in `screen.cpp`); a render test
  catches a regression.

## Fonts

`builtin_fonts()` (`src/fonts_builtin.cpp`) uses LVGL's built-in **Montserrat Medium**, licensed
under the **SIL Open Font License 1.1**; LVGL's generated font files also embed glyphs from
**Font Awesome Free** (font licence SIL OFL 1.1). Built-in sizes are even only, so the spec's
21 px text uses 20 px. A device build that wants other fonts passes its own `Fonts` and builds
with `-DHEARTHMAP_UI_BUILTIN_FONTS=OFF`. The built-in glyph set is ASCII plus the degree sign, so
PM2.5 units read "ug/m3".

## Memory at 1280 x 800 (for the device's PSRAM budget)

| Buffer | Bytes | Notes |
|---|---|---|
| Heat image (example map area 864 x 720, RGB565) | 1,244,160 | Owned by the embedder |
| Rasterizer working set | 643,008 | Per-pixel room index (1 byte) plus small tables |
| Overlay graphs: main 536 x 192 RGB565 plus its 520 columns, second 536 x 56 plus 520 | 205,824 + 1,040 and 60,032 + 1,040 | Memory port; each taken the first time it is shown, then kept |
| LVGL draw buffer, full frame RGB565 | 2,048,000 | The host uses one; a device can use partial buffers (e.g. 1/10 screen = 204,800 each) |

Software rotation on the device (800 x 1280 panel shown as 1280 x 800) needs its own buffer on
top of these; that is the display driver's, not this library's.

## Tests

`ui_lvgl/tests/` (ctest `ui.unit`) draws hand-built view models on a headless display: no core
logic runs, so a failure is a drawing or diffing failure. Build with
`-DHEARTHMAP_BUILD_UI=ON`.
