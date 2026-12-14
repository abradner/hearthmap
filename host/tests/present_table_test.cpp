// The present table and frame player on the real Screen (docs/decisions.md D-082), at the
// panel's scale: plant_rows() is 30 plants, 18 of them pulsing, two rows of 8 neighbours.
//
// The "panel" is the headless display's own framebuffer, which LVGL's refreshes repaint area by
// area (it renders straight into it) and the presenters write into between refreshes, in the
// order a real panel receives both. After a run it must equal what LVGL draws of the whole
// screen at the same instant, whether the player pushed every piece alone or in batches, and
// whatever LVGL redrew meanwhile (a tap's overlay over admitted pieces).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "app.h"
#include "clock_text.h"
#include "headless.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/frame_player.h"
#include "json_config.h"
#include "lvgl_private.h"  // a layer of our own for lvgl_render()
#include "scenarios.h"

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;

namespace {

/// The ring pieces shown (their images, in ScreenWidgets::ring_pulse) that meet `a`.
std::size_t shown_ring_pieces_meeting(const ui::ScreenWidgets& w, const lv_area_t& a) {
  std::size_t n = 0;
  const std::uint32_t count = lv_obj_get_child_count(w.ring_pulse);
  for (std::uint32_t i = 0; i < count; ++i) {
    lv_obj_t* img = lv_obj_get_child(w.ring_pulse, static_cast<std::int32_t>(i));
    lv_area_t c;
    lv_obj_get_coords(img, &c);
    if (!lv_obj_is_hidden(img) && c.x1 <= a.x2 && a.x1 <= c.x2 && c.y1 <= a.y2 && a.y1 <= c.y2) {
      ++n;
    }
  }
  return n;
}

/// Writes what it is given into `panel` (screen RGB565, stride 1280): one push per call.
struct PanelPresenter final : ui::Presenter {
  std::uint16_t* panel = nullptr;
  std::size_t batch_px = 0;  ///< 0: does not batch
  std::uint32_t pushes = 0;
  std::uint64_t px = 0;
  void put(int x, int y, const ui::View565& v) {
    for (int r = 0; r < v.h; ++r) {
      for (int c = 0; c < v.w; ++c) {
        panel[static_cast<std::size_t>(y + r) * 1280U + static_cast<std::size_t>(x + c)] =
            v.px[r * v.stride + c];
      }
    }
  }
  bool present(int x, int y, const ui::View565& tile) override {
    put(x, y, tile);
    ++pushes;
    px += static_cast<std::uint64_t>(tile.w) * static_cast<std::uint64_t>(tile.h);
    return true;
  }
  bool present_parts(int x, int y, int w, int h, const ui::PresentPart* parts,
                     std::size_t n) override {
    if (batch_px == 0) return Presenter::present_parts(x, y, w, h, parts, n);
    std::uint64_t covered = 0;
    for (std::size_t i = 0; i < n; ++i) {
      put(parts[i].x, parts[i].y, parts[i].src);
      covered +=
          static_cast<std::uint64_t>(parts[i].src.w) * static_cast<std::uint64_t>(parts[i].src.h);
    }
    // The contract: the parts tile the block exactly.
    CHECK(covered == static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h));
    ++pushes;
    px += covered;
    return true;
  }
  std::size_t max_block_px() const override { return batch_px; }
};

struct RunResult {
  std::uint32_t ticks_with_pushes = 0;
  std::uint32_t pushes = 0;
  std::uint64_t px = 0;
  std::uint32_t frames = 0;
  std::uint32_t checks = 0;
  std::uint32_t admitted = 0;
  std::uint32_t batches = 0;
  std::size_t differing = 0;  ///< panel pixels that differ from LVGL's own drawing at the end
  ui::PulseCounters pulses;
};

constexpr std::uint32_t kTickMs = 16;

/// `tap_at_ms`: a tap on the first plant of the top row then (its overlay covers many tiles).
RunResult run(std::size_t batch_px, double seconds, std::uint32_t tap_at_ms = 0) {
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory, nullptr,
          &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  std::uint32_t t = 0;
  display.set_time_ms(t);
  display.render();
  PanelPresenter presenter;
  // LVGL renders straight into this buffer; the presenters write into it between refreshes.
  presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  presenter.batch_px = batch_px;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  RunResult r;
  ui::Screen::ShownFrames tally;
  const std::uint32_t end = static_cast<std::uint32_t>(seconds * 1000.0);
  for (; t <= end; t += kTickMs) {
    display.set_time_ms(t);
    if (tap_at_ms != 0 && t == tap_at_ms) {
      display.tap(180, 64 + 120);  // plant 0, top row
      app.process_events();
    }
    display.run_timers();  // the pulse clock, and LVGL's refresh of anything it repaints
    app.screen().show_due_frames(presenter, &tally);
    const std::uint32_t before = presenter.pushes;
    player.tick(t);
    if (presenter.pushes != before) ++r.ticks_with_pushes;
  }
  t -= kTickMs;
  r.pushes = presenter.pushes;
  r.px = presenter.px;
  r.frames = player.stats().frames;
  r.checks = tally.checks;
  r.admitted = tally.admitted;
  r.batches = tally.batches;
  r.pulses = app.screen().pulse_counters();
  // What the panel shows, then what LVGL draws of the whole screen at the same instant.
  const std::vector<std::uint16_t> panel = display.framebuffer();
  lv_obj_invalidate(display.screen());
  display.render();
  const std::vector<std::uint16_t>& lvgl = display.framebuffer();
  for (std::size_t i = 0; i < panel.size(); ++i) r.differing += panel[i] != lvgl[i] ? 1U : 0U;
  return r;
}

}  // namespace

TEST_CASE("present table: plant rows, 18 rings, checked once and pushed by the clock") {
  const RunResult separate = run(0, 6.0);
  const RunResult batched = run(128 * 128, 6.0);
  std::printf(
      "present table [plant rows, 30 plants, 18 pulsing, soil, 6 s]: %u rings animated, rate /%u, "
      "%.0f KiB of sprites\n",
      static_cast<unsigned>(separate.pulses.rings_shown), separate.pulses.frame_divisor,
      static_cast<double>(separate.pulses.tile_bytes) / 1024.0);
  for (const RunResult* r : {&separate, &batched}) {
    std::printf(
        "  %s: %u checks (%u admissions), %u piece frames in %u pushes, %.1f pushes per tick "
        "that pushed, %.1f kpx/s, %u batches\n",
        r == &separate ? "separate" : "batched ", r->checks, r->admitted, r->frames, r->pushes,
        static_cast<double>(r->pushes) / r->ticks_with_pushes,
        static_cast<double>(r->px) / 6.0 / 1000.0, r->batches);
  }
  // The scene pulses as intended: every dry plant, at a rate memory allows.
  REQUIRE(separate.pulses.rings_shown == 18);
  // Checked once per admission, not once per frame: about one check per piece over 6 s, where
  // D-058's path checked every one of the frames.
  CHECK(separate.frames > 500);
  CHECK(separate.checks * 10U < separate.frames);
  // Every pixel the presenters put on the "panel" is what LVGL draws there at the same instant,
  // pushed alone or in batches.
  CHECK(separate.differing == 0);
  CHECK(batched.differing == 0);
  // Batched: the same frames in fewer pushes; a row of neighbours goes out together.
  CHECK(batched.frames == separate.frames);
  CHECK(batched.batches >= 2);
  CHECK(batched.pushes * 3U < separate.pushes * 2U);
}

TEST_CASE("present table: a tap's overlay over admitted pieces is never pushed over") {
  // The detail opens (the sidebar, beside the map, D-083); whatever its opening invalidates
  // revokes every piece under it before LVGL's refresh, so no ring frame lands on it.
  for (std::size_t batch_px : {std::size_t{0}, std::size_t{128 * 128}}) {
    CAPTURE(batch_px);
    const RunResult r = run(batch_px, 3.0, 1504);
    MESSAGE("checks " << r.checks << ", admitted " << r.admitted << ", pushes " << r.pushes);
    CHECK(r.pushes > 100);
    CHECK(r.differing == 0);
  }
}

namespace {

/// What D-082's ring-strip proposal would save, read off the frames themselves: for each admitted
/// piece, the pixels that change between its frames (against frame 0), their bounding box, and
/// the largest all-static rectangle inside that box around its centre (the "static centre").
struct StripMeasure {
  std::uint64_t full_px = 0;    ///< every frame whole: what is stored and pushed today
  std::uint64_t bbox_px = 0;    ///< per frame, the changing pixels' bounding box
  std::uint64_t centre_px = 0;  ///< per frame, the static centre inside that box
  std::uint64_t changing = 0;   ///< per frame, pixels that differ from frame 0 in some frame
  std::uint64_t frames = 0;     ///< frames over all pieces
  std::uint64_t pieces = 0;
};

StripMeasure measure_strips(const ui::PresentTable& table) {
  StripMeasure m;
  for (std::size_t s = 0; s < table.slots(); ++s) {
    if (!table.published(s)) continue;
    const ui::AnimPiece& p = table.piece(s);
    const auto w = static_cast<std::size_t>(p.w), h = static_cast<std::size_t>(p.h);
    std::vector<std::uint8_t> moves(w * h, 0);
    for (std::uint32_t k = 1; k < p.count; ++k) {
      for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
          const std::size_t at = y * static_cast<std::size_t>(p.stride) + x;
          if (p.px[k * p.frame_px + at] != p.px[at]) moves[y * w + x] = 1;
        }
      }
    }
    std::size_t x1 = w, y1 = h, x2 = 0, y2 = 0, n = 0;
    for (std::size_t y = 0; y < h; ++y) {
      for (std::size_t x = 0; x < w; ++x) {
        if (moves[y * w + x] == 0) continue;
        ++n;
        x1 = std::min(x1, x);
        y1 = std::min(y1, y);
        x2 = std::max(x2, x);
        y2 = std::max(y2, y);
      }
    }
    m.full_px += w * h;
    m.frames += p.count;
    ++m.pieces;
    if (n == 0) continue;
    const std::size_t bw = x2 - x1 + 1, bh = y2 - y1 + 1;
    m.bbox_px += bw * bh;
    m.changing += n;
    // The largest static square centred on the box's centre (rings are round: a square fits
    // their still middle best), grown while every pixel in it is still.
    const std::size_t cx = x1 + bw / 2, cy = y1 + bh / 2;
    std::size_t r = 0;
    auto still = [&](std::size_t rr) {
      if (cx < rr || cy < rr || cx + rr >= w || cy + rr >= h) return false;
      for (std::size_t y = cy - rr; y <= cy + rr; ++y) {
        for (std::size_t x = cx - rr; x <= cx + rr; ++x) {
          if (moves[y * w + x] != 0) return false;
        }
      }
      return true;
    };
    if (moves[cy * w + cx] == 0) {
      while (still(r + 1)) ++r;
      m.centre_px += (2 * r + 1) * (2 * r + 1);
    }
  }
  return m;
}

}  // namespace

TEST_CASE("present table: what ring strips would save at the panel's scale (informative)") {
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  // A budget for the full rate, so every ring keeps all 48 frames: the proportions are what
  // matter, and they do not depend on the rate.
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, 64U * 1024U * 1024U, nullptr,
          &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.render();
  struct Accept final : ui::Presenter {
    bool present(int, int, const ui::View565&) override { return true; }
  } presenter;
  for (std::uint32_t t = 0; t <= 400; t += kTickMs) {
    display.set_time_ms(t);
    display.run_timers();
    app.screen().show_due_frames(presenter, nullptr);
  }
  const ui::PulseCounters c = app.screen().pulse_counters();
  const StripMeasure m = measure_strips(table);
  const double per_frame = static_cast<double>(m.full_px);
  std::printf(
      "ring strips [plant rows, 18 pulsing, rate /%u, %.0f KiB of sprites]: %llu pieces, per "
      "frame %.0f px whole, changing %.0f px (%.0f%%), their boxes %.0f px (%.0f%%), static "
      "centres %.0f px (%.0f%%)\n",
      c.frame_divisor, static_cast<double>(c.tile_bytes) / 1024.0,
      static_cast<unsigned long long>(m.pieces), per_frame, static_cast<double>(m.changing),
      100.0 * static_cast<double>(m.changing) / per_frame, static_cast<double>(m.bbox_px),
      100.0 * static_cast<double>(m.bbox_px) / per_frame, static_cast<double>(m.centre_px),
      100.0 * static_cast<double>(m.centre_px) / per_frame);
  CHECK(m.pieces >= 18);
  CHECK(m.changing <= m.bbox_px);
  CHECK(m.bbox_px <= m.full_px);
}

namespace {

std::uint64_t image_hash(lv_obj_t* img) {
  const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
  if (dsc == nullptr || dsc->data == nullptr) return 0;
  std::uint64_t h = 1469598103934665603ULL;
  for (std::uint32_t i = 0; i < dsc->data_size; ++i) h = (h ^ dsc->data[i]) * 1099511628211ULL;
  return h;
}

}  // namespace

TEST_CASE(
    "present table: a detail forced over pulsing pins, its graph redrawn, is never pushed over") {
  // The safety net (D-082's freeze rule, kept by D-083): nothing in normal operation puts the
  // detail over the map any more, so this test moves the sidebar's card over the top row itself.
  // The plant room's first plant pulses; its detail (with a week of history, so the card shows
  // its opaque graph image, D-081) opens over its own ring and its neighbours'. Then a new
  // reading an hour later redraws the graph inside the card while the rings keep pulsing. No
  // admitted piece may lie under the card while it is open, and the panel must equal LVGL's own
  // drawing at the end.
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory, nullptr,
          &table);
  FixtureHistory week;
  for (const Pin& pin : s.config.pins) {
    for (const EntityBinding& b : pin.entities) {
      std::vector<std::optional<double>>& v = week[b.entity_id];
      for (int k = 0; k < 336; ++k) v.emplace_back(10.0 + (k * 7) % 40);
    }
  }
  app.seed_history(week);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  PanelPresenter presenter;
  presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  presenter.batch_px = 128 * 128;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  const ui::ScreenWidgets& w = app.screen().widgets();
  lv_obj_set_pos(w.detail, 100, 100);  // over the top row: test-only
  std::uint64_t graph_before = 0, graph_after = 0;
  std::size_t under_card = 0, open_steps = 0, rings_under_card = 0;
  for (std::uint32_t t = 0; t <= 4000; t += kTickMs) {
    display.set_time_ms(t);
    if (t == 1008) {
      display.tap(180, 64 + 120);  // plant 0: its overlay opens
      app.process_events();
      graph_before = image_hash(w.overlay_sparkline);
    }
    if (t == 2512) {
      Readings r = s.readings;
      r.by_entity["sensor.example_rows_0"].value = 6.0;  // still bone dry: still pulsing
      r.by_entity["sensor.example_rows_0"].last_updated = s.now + 3600;
      app.set_readings(r, s.now + 3600);
      graph_after = image_hash(w.overlay_sparkline);
    }
    display.run_timers();
    app.screen().show_due_frames(presenter, nullptr);
    player.tick(t);
    if (t > 1008 && !lv_obj_is_hidden(w.overlay_card)) {
      ++open_steps;
      lv_area_t card;
      lv_obj_get_coords(w.overlay_card, &card);
      for (std::size_t slot = 0; slot < table.slots(); ++slot) {
        if (!table.published(slot)) continue;
        const ui::AnimPiece& p = table.piece(slot);
        if (p.x <= card.x2 && card.x1 < p.x + p.w && p.y <= card.y2 && card.y1 < p.y + p.h) {
          ++under_card;
        }
      }
      // Ring pieces drawn under it (shown images; a ring's marker draws nothing, D-085).
      rings_under_card += shown_ring_pieces_meeting(w, card);
    }
  }
  // The premises: the card was open with pulsing rings under it, and the graph was redrawn.
  REQUIRE(open_steps > 100);
  CHECK(rings_under_card > 0);
  CHECK(graph_before != 0);
  CHECK(graph_after != graph_before);
  CHECK(under_card == 0);
  const std::vector<std::uint16_t> panel = display.framebuffer();
  lv_obj_invalidate(display.screen());
  display.render();
  const std::vector<std::uint16_t>& lvgl = display.framebuffer();
  std::size_t differing = 0;
  for (std::size_t i = 0; i < panel.size(); ++i) differing += panel[i] != lvgl[i] ? 1U : 0U;
  CHECK(differing == 0);
  CHECK(player.stats().pushes > 50);
}

namespace {

std::uint64_t g_invalidated_px = 0;
std::uint32_t g_renders = 0;

void count_invalidation(lv_event_t* e) {
  const auto* a = static_cast<const lv_area_t*>(lv_event_get_param(e));
  if (a != nullptr) g_invalidated_px += static_cast<std::uint64_t>(lv_area_get_size(a));
}
void count_render(lv_event_t*) {
  ++g_renders;
}

/// What LVGL draws of the whole screen now, rendered into a buffer of its own: unlike a refresh,
/// it invalidates nothing and sends no display event, so it revokes, thaws or re-admits no piece,
/// and a run that compares at every step plays exactly as one that does not.
std::vector<std::uint16_t> lvgl_render(lv_display_t* disp) {
  lv_obj_t* scr = lv_display_get_screen_active(disp);
  lv_obj_update_layout(scr);
  const std::int32_t w = lv_display_get_horizontal_resolution(disp);
  const std::int32_t h = lv_display_get_vertical_resolution(disp);
  lv_draw_buf_t* buf = lv_draw_buf_create(static_cast<std::uint32_t>(w),
                                          static_cast<std::uint32_t>(h), LV_COLOR_FORMAT_RGB565, 0);
  REQUIRE(buf != nullptr);
  lv_layer_t layer;
  lv_layer_init(&layer);
  layer.draw_buf = buf;
  layer.display = disp;
  layer.buf_area = lv_area_t{0, 0, w - 1, h - 1};
  layer.color_format = LV_COLOR_FORMAT_RGB565;
  layer._clip_area = layer.buf_area;
  layer.phy_clip_area = layer.buf_area;
  lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_CREATED, &layer);
  lv_display_t* disp_old = lv_refr_get_disp_refreshing();
  lv_layer_t* head_old = disp->layer_head;
  disp->layer_head = &layer;
  lv_refr_set_disp_refreshing(disp);
  lv_obj_redraw(&layer, scr);
  for (lv_obj_t* l : {lv_display_get_layer_top(disp), lv_display_get_layer_sys(disp)}) {
    if (l != nullptr && lv_obj_get_child_count(l) > 0) lv_obj_redraw(&layer, l);
  }
  layer.all_tasks_added = true;
  while (layer.draw_task_head != nullptr) lv_draw_dispatch();
  disp->layer_head = head_old;
  lv_refr_set_disp_refreshing(disp_old);
  lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_DELETED, &layer);
  std::vector<std::uint16_t> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
  for (std::int32_t y = 0; y < h; ++y) {
    const auto* row = reinterpret_cast<const std::uint16_t*>(buf->data + y * buf->header.stride);
    std::copy(row, row + w, out.begin() + static_cast<std::ptrdiff_t>(y) * w);
  }
  lv_draw_buf_destroy(buf);
  return out;
}

/// The detail's tree reaches into `a`: the card or anything shown in it, at its area grown by
/// its extra draw size.
bool overlay_touches(lv_obj_t* o, const lv_area_t& a) {
  if (lv_obj_is_hidden(o)) return false;
  lv_area_t b;
  lv_obj_get_coords(o, &b);
  const std::int32_t ext = lv_obj_get_ext_draw_size(o);
  if (b.x1 - ext <= a.x2 && a.x1 <= b.x2 + ext && b.y1 - ext <= a.y2 && a.y1 <= b.y2 + ext) {
    return true;
  }
  const std::uint32_t n = lv_obj_get_child_count(o);
  for (std::uint32_t i = 0; i < n; ++i) {
    if (overlay_touches(lv_obj_get_child(o, static_cast<std::int32_t>(i)), a)) return true;
  }
  return false;
}

/// Records where each push landed, for telling pushes clear of the overlay from the rest.
struct WherePresenter final : ui::Presenter {
  PanelPresenter* inner = nullptr;
  std::vector<lv_area_t> landed;
  bool present(int x, int y, const ui::View565& tile) override {
    landed.push_back(lv_area_t{x, y, x + tile.w - 1, y + tile.h - 1});
    return inner->present(x, y, tile);
  }
  bool present_parts(int x, int y, int w, int h, const ui::PresentPart* parts,
                     std::size_t n) override {
    landed.push_back(lv_area_t{x, y, x + w - 1, y + h - 1});
    return inner->present_parts(x, y, w, h, parts, n);
  }
  std::size_t max_block_px() const override { return inner->max_block_px(); }
};

/// Counts for one phase of the run (all of them per run, not per step).
struct Phase {
  std::uint32_t steps = 0;
  std::uint32_t renders = 0;             ///< LVGL refreshes
  std::uint64_t invalidated_px = 0;      ///< pixels LVGL was asked to repaint
  std::uint32_t checks = 0;              ///< present_check() calls
  std::uint32_t admitted = 0;            ///< pieces admitted to the table
  std::uint32_t restarts = 0;            ///< the player's restarts (a table change mid-tick)
  std::uint32_t fallbacks = 0;           ///< frames shown by invalidating
  std::uint32_t frozen = 0;              ///< frames of frozen pieces (nothing done for them)
  std::uint32_t clear_pushes = 0;        ///< pushes clear of the overlay's tree
  std::uint32_t touching_pushes = 0;     ///< pushes the overlay's tree reaches
  std::uint32_t touching_published = 0;  ///< piece-steps admitted where the overlay reaches
};

struct CardRun {
  ui::PulseCounters pulses;
  Phase opening;  ///< 1008 ms (the tap) to 1200 ms
  Phase steady;   ///< 1200 ms to 3008 ms, the card open
  Phase closing;  ///< 3008 ms (the back pill) to 3600 ms
  std::size_t rings_under_card = 0;
  std::size_t clear_pieces = 0;     ///< pieces admitted (clear of the overlay) at the end of steady
  double clear_rate = 0;            ///< the frames a second those pieces animate at, all together
  std::size_t frozen_touching = 0;  ///< at the end of steady: frozen pieces the overlay reaches
  /// and frozen pieces it does not, nor any ring they stop with (none may be): a piece stops with
  /// every ring whose tile holds it, and so on through those rings' pieces (D-085)
  std::size_t frozen_clear = 0;
  std::size_t frozen_with_ring = 0;    ///< frozen pieces it does not reach, stopped with their ring
  std::size_t moving_in_still = 0;     ///< pieces admitted in a ring that has a frozen piece (none)
  std::size_t frozen_past_box = 0;     ///< frozen pieces it reaches wholly outside its box
  std::size_t frozen_after_close = 0;  ///< pieces still frozen at the end
  std::uint32_t pushes_where_card_was = 0;  ///< after 3200 ms, pushes meeting the card's area
  std::size_t differing = 0;  ///< pixels differing from LVGL's full render, summed over steps
  std::uint32_t compared = 0;
  std::uint32_t open_compared = 0;    ///< comparisons while the card was open
  std::uint32_t close_compared = 0;   ///< comparisons on or after the step the card closed
  std::size_t control_differing = 0;  ///< the positive control: before anything ran
};

/// The safety net (D-082's freeze rule, kept by D-083): plant_rows(), soil, with `memory` for
/// the sprites (which sets the rate), and the sidebar's card moved over the top row before
/// anything opens (test-only: nothing in normal operation puts the detail over the map). Plant 0
/// is tapped at 1008 ms and its detail opens over the row, stays open until 3008 ms, then its
/// back pill closes it; run to 3600 ms. The player pushes pieces alone (`batch_px` 0) or in
/// batches. With `compare`, after every step the panel is compared with LVGL's own render of the
/// whole screen (lvgl_render(), which disturbs nothing), once LVGL has drawn what it has pending.
/// With `past_box`, the card is placed instead just right of the fourth plant's ring and its back
/// pill given a 16 px outline: a draw margin past the card's box that only reaches that ring (the
/// card's own invalidations, of its box, never meet it).
CardRun card_over_rings(std::size_t memory, std::size_t batch_px, bool compare,
                        bool past_box = false) {
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, memory, nullptr, &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  CardRun r;
  if (compare) {
    const std::vector<std::uint16_t> ref = lvgl_render(display.display());
    const std::vector<std::uint16_t>& panel = display.framebuffer();
    for (std::size_t i = 0; i < panel.size(); ++i) r.control_differing += panel[i] != ref[i];
  }
  PanelPresenter panel_presenter;
  panel_presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  panel_presenter.batch_px = batch_px;
  WherePresenter presenter;
  presenter.inner = &panel_presenter;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  lv_display_add_event_cb(display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA, nullptr);
  lv_display_add_event_cb(display.display(), count_render, LV_EVENT_RENDER_START, nullptr);
  const ui::ScreenWidgets& w = app.screen().widgets();
  lv_obj_update_layout(display.screen());
  if (past_box) {
    lv_area_t ring;
    lv_obj_get_coords(w.pin_pulse[3], &ring);  // the top row's fourth plant
    lv_obj_set_pos(w.detail, ring.x2 + 3, ring.y1 - 20);
    lv_obj_set_style_outline_width(w.detail_close, 16, 0);
    lv_obj_set_style_outline_opa(w.detail_close, LV_OPA_COVER, 0);
    lv_obj_update_layout(display.screen());
    lv_area_t box;
    lv_obj_get_coords(w.detail, &box);
    REQUIRE(box.x1 == ring.x2 + 3);
    REQUIRE(lv_obj_get_ext_draw_size(w.detail_close) >= 16);
  } else {
    lv_obj_set_pos(w.detail, 100, 100);  // over the top row
  }
  lv_area_t card_area{};
  bool closed = false;
  for (std::uint32_t t = 0; t <= 3600; t += kTickMs) {
    display.set_time_ms(t);
    g_invalidated_px = 0;
    g_renders = 0;
    if (t == 1008) {
      display.tap(180, 64 + 120);  // plant 0: its card opens over the top row
      app.process_events();
      REQUIRE_FALSE(lv_obj_is_hidden(w.detail));
      lv_obj_update_layout(w.detail);
      lv_obj_get_coords(w.overlay_card, &card_area);
    }
    if (t == 3008) {
      lv_area_t back;
      lv_obj_get_coords(w.detail_close, &back);
      display.tap((back.x1 + back.x2) / 2, (back.y1 + back.y2) / 2);  // the back pill
      app.process_events();
      REQUIRE(lv_obj_is_hidden(w.detail));
      closed = true;
    }
    Phase* ph = t >= 1008 && t < 1200   ? &r.opening
                : t >= 1200 && t < 3008 ? &r.steady
                : t >= 3008             ? &r.closing
                                        : nullptr;
    ui::Screen::ShownFrames tally;
    const std::uint32_t restarts_before = player.stats().restarts;
    presenter.landed.clear();
    display.run_timers();
    app.screen().show_due_frames(presenter, &tally);
    player.tick(t);
    const bool open = !lv_obj_is_hidden(w.detail);
    if (ph != nullptr) {
      ++ph->steps;
      ph->renders += g_renders;
      ph->invalidated_px += g_invalidated_px;
      ph->checks += tally.checks;
      ph->admitted += tally.admitted;
      ph->restarts += player.stats().restarts - restarts_before;
      ph->fallbacks += tally.invalidated;
      ph->frozen += tally.frozen;
      for (const lv_area_t& a : presenter.landed) {
        if (open && overlay_touches(w.detail, a)) {
          ++ph->touching_pushes;
        } else {
          ++ph->clear_pushes;
        }
        if (t >= 3200 && a.x1 <= card_area.x2 && card_area.x1 <= a.x2 && a.y1 <= card_area.y2 &&
            card_area.y1 <= a.y2) {
          ++r.pushes_where_card_was;
        }
      }
      if (open) {
        for (std::size_t slot = 0; slot < table.slots(); ++slot) {
          if (!table.published(slot)) continue;
          const ui::AnimPiece& p = table.piece(slot);
          if (overlay_touches(w.detail, lv_area_t{p.x, p.y, p.x + p.w - 1, p.y + p.h - 1})) {
            ++ph->touching_published;
          }
        }
      }
    }
    if (ph == &r.steady) {
      // Ring pieces drawn under it (shown images; a ring's marker draws nothing, D-085).
      r.rings_under_card += shown_ring_pieces_meeting(w, card_area);
      if (t + kTickMs >= 3008) {
        // The last steady step. Which shown rings stop together, decided here from geometry: a
        // piece lies inside the tile of every ring that holds it, rings holding one piece are
        // joined, and a group with a piece the card reaches is still (D-085).
        std::vector<lv_area_t> tiles;
        for (lv_obj_t* ring : w.pin_pulse) {
          lv_area_t a;
          lv_obj_get_coords(ring, &a);
          if (!lv_obj_is_hidden(ring)) tiles.push_back(a);
        }
        std::vector<std::size_t> group(tiles.size());
        for (std::size_t i = 0; i < group.size(); ++i) group[i] = i;
        auto find = [&group](std::size_t i) {
          while (group[i] != i) i = group[i] = group[group[i]];
          return i;
        };
        auto holders = [&tiles](const lv_area_t& a) {
          std::vector<std::size_t> v;
          for (std::size_t i = 0; i < tiles.size(); ++i) {
            const lv_area_t& b = tiles[i];
            if (a.x1 >= b.x1 && a.x2 <= b.x2 && a.y1 >= b.y1 && a.y2 <= b.y2) v.push_back(i);
          }
          return v;
        };
        std::vector<bool> still(tiles.size(), false);
        for (int pass = 0; pass < 2; ++pass) {
          for (std::size_t slot = 0; slot < table.slots(); ++slot) {
            ui::PlanRect f;
            if (!table.watched(slot, &f)) continue;
            const lv_area_t fa{f.x, f.y, f.x + f.w - 1, f.y + f.h - 1};
            const std::vector<std::size_t> h = holders(fa);
            for (std::size_t i = 1; pass == 0 && i < h.size(); ++i) group[find(h[i])] = find(h[0]);
            if (pass == 1 && !h.empty() && overlay_touches(w.detail, fa)) still[find(h[0])] = true;
          }
        }
        // The pieces animating clear of the card, and the frames a second they should be pushed
        // at (a ring's frame time at this rate, or a room outline's).
        for (std::size_t slot = 0; slot < table.slots(); ++slot) {
          ui::PlanRect f;
          if (!table.watched(slot, &f)) continue;
          const lv_area_t fa{f.x, f.y, f.x + f.w - 1, f.y + f.h - 1};
          const std::vector<std::size_t> h = holders(fa);
          const bool in_still = !h.empty() && still[find(h[0])];
          if (table.published(slot) && in_still) ++r.moving_in_still;
          if (table.frozen(slot)) {
            if (overlay_touches(w.detail, fa)) {
              ++r.frozen_touching;
            } else {
              ++(in_still ? r.frozen_with_ring : r.frozen_clear);
            }
            lv_area_t box;
            lv_obj_get_coords(w.detail, &box);
            if (overlay_touches(w.detail, fa) &&
                (fa.y1 > box.y2 || fa.y2 < box.y1 || fa.x1 > box.x2 || fa.x2 < box.x1)) {
              ++r.frozen_past_box;  // reached by a draw margin only
            }
          }
          if (!table.published(slot)) continue;
          const ui::AnimPiece& p = table.piece(slot);
          ++r.clear_pieces;
          if (p.count > 1 && p.frame_ms > 0) r.clear_rate += 1000.0 / p.frame_ms;
        }
      }
    }
    if (compare) {
      // What LVGL still has pending is drawn first, as its next refresh would: the comparison
      // is of what the panel settles to, not of a refresh's lag. Not counted above.
      lv_refr_now(display.display());
      const std::vector<std::uint16_t> ref = lvgl_render(display.display());
      const std::vector<std::uint16_t>& panel = display.framebuffer();
      std::size_t dd = 0;
      for (std::size_t i = 0; i < panel.size(); ++i) dd += panel[i] != ref[i] ? 1U : 0U;
      r.differing += dd;
      ++r.compared;
      r.open_compared += open ? 1U : 0U;
      r.close_compared += closed ? 1U : 0U;
    }
  }
  for (std::size_t slot = 0; slot < table.slots(); ++slot)
    r.frozen_after_close += table.frozen(slot);
  r.pulses = app.screen().pulse_counters();
  lv_display_remove_event_cb_with_user_data(display.display(), count_invalidation, nullptr);
  lv_display_remove_event_cb_with_user_data(display.display(), count_render, nullptr);
  return r;
}

/// Sprite memory for the full rate (/1, 30 frames a second), and for /4 (between /2's need and
/// /4's at this scene).
constexpr std::size_t kFullRateMemory = 64U * 1024U * 1024U;
std::size_t quarter_rate_memory() {
  static std::size_t memory = 0;
  if (memory == 0) {
    const Scenario s = plant_rows();
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kFullRateMemory);
    app.set_layer(Layer::Soil);
    const std::array<std::size_t, 5> need = app.screen().pulse_counters().need_bytes;
    memory = (need[2] + need[3]) / 2;
  }
  return memory;
}

void print_phase(const char* name, const Phase& p) {
  std::printf(
      "  %-8s %3u steps: %u refreshes, %.1f kpx invalidated, %u checks, %u admitted, %u restarts, "
      "%u fallbacks, %u frozen frames, %u pushes clear of the card, %u touching it\n",
      name, p.steps, p.renders, static_cast<double>(p.invalidated_px) / 1000.0, p.checks,
      p.admitted, p.restarts, p.fallbacks, p.frozen, p.clear_pushes, p.touching_pushes);
}

}  // namespace

TEST_CASE(
    "present table: the safety net: a detail forced over pulsing rings costs no work per frame, at "
    "/1") {
  // Nothing in normal operation puts the detail over the map since D-083 (the sidebar and
  // takeover tests below assert it: nothing frozen); the freeze rule is kept as the safety net,
  // and this test moves the sidebar's card over the top row itself to keep the rule working.
  // On the panel (a8c7663, a card held open over pulsing plants, sprites at /1) the main loop
  // ran at a sixth of its idle rate: LVGL refreshed about ten times a second at ~50 ms each (a
  // refresh inside the card re-renders its text and graph), and each refresh revoked pieces that
  // were then checked and admitted again: ~250 checks and ~250 admissions per 5 s, 136 restarts.
  // The old version of this test asserted fallbacks and checks only, never refreshes,
  // invalidated pixels, admissions or restarts, and was green. Now: every piece the overlay's
  // tree touches is frozen (D-082, "Covered pieces"), and once the card is steady nothing about
  // the pulses costs LVGL or the table anything per frame, while the pieces clear of it animate
  // at the full rate. Pushed alone, so a push is one piece's frame.
  const CardRun r = card_over_rings(kFullRateMemory, 0, false);
  std::printf("card over rings at /%u [plant rows, soil, %zu rings, %zu pieces clear of it]:\n",
              r.pulses.frame_divisor, r.pulses.rings_shown, r.clear_pieces);
  print_phase("opening", r.opening);
  print_phase("steady", r.steady);
  print_phase("closing", r.closing);
  // The premises: the full rate, rings under the card, pieces beside it.
  REQUIRE(r.pulses.frame_rate3 == 3);
  REQUIRE(r.steady.steps > 100);
  REQUIRE(r.rings_under_card > 0);
  REQUIRE(r.clear_pieces > 10);
  // Steady: nothing per frame from the pulses.
  CHECK(r.steady.renders == 0);
  CHECK(r.steady.invalidated_px == 0);
  CHECK(r.steady.checks == 0);
  CHECK(r.steady.admitted == 0);
  CHECK(r.steady.restarts == 0);
  CHECK(r.steady.fallbacks == 0);
  CHECK(r.steady.frozen > 100);  // the pieces it touches: frames that cost nothing
  // Frozen are exactly the pieces it touches and the rest of the rings they stop with (a ring is
  // animated or still as a whole, D-085): none clear of both, none of those rings animating.
  CHECK(r.frozen_touching > 0);
  CHECK(r.frozen_with_ring > 0);  // the rest of the rings under the card's edge
  CHECK(r.frozen_clear == 0);
  CHECK(r.moving_in_still == 0);
  // Nothing the overlay reaches is admitted or pushed while it is open, steady or opening.
  CHECK(r.steady.touching_published == 0);
  CHECK(r.steady.touching_pushes == 0);
  CHECK(r.opening.touching_pushes == 0);
  // The pieces clear of it animate at the full rate: every frame of every one of them pushed
  // (rings at 30 frames a second, room outlines at theirs), less a frame at either end of the
  // window.
  const double seconds = static_cast<double>(r.steady.steps) * kTickMs / 1000.0;
  const double pushed = static_cast<double>(r.steady.clear_pushes) / seconds;
  MESSAGE("clear pieces: " << pushed << " pushes/s for " << r.clear_rate << " frames/s due");
  CHECK(pushed > 0.95 * r.clear_rate);
  // The transitions, bounded: opening the card and closing it each cost one round of checks for
  // the pieces involved and a few refreshes, not a frame's worth for the whole time.
  CHECK(r.opening.renders <= 4);
  CHECK(r.opening.checks <= r.clear_pieces);
  CHECK(r.closing.renders <= 4);
  CHECK(r.closing.checks <= 2 * r.clear_pieces);
  // After the close every piece is thawed and pushed again where the card was.
  CHECK(r.frozen_after_close == 0);
  CHECK(r.pushes_where_card_was > 50);
}

TEST_CASE(
    "present table: the safety net: with a detail forced over pulsing rings, and as it closes, the "
    "panel equals LVGL's render at every step, at /1 and /4, alone and batched") {
  for (const bool full : {true, false}) {
    for (const std::size_t batch_px : {std::size_t{0}, std::size_t{128 * 128}}) {
      CAPTURE(full);
      CAPTURE(batch_px);
      const CardRun r =
          card_over_rings(full ? kFullRateMemory : quarter_rate_memory(), batch_px, true);
      REQUIRE(r.pulses.frame_rate3 == (full ? 3U : 12U));
      // The positive control: the reference render equals a refresh of the whole screen.
      REQUIRE(r.control_differing == 0);
      REQUIRE(r.open_compared > 100);
      REQUIRE(r.close_compared > 30);
      REQUIRE(r.steady.frozen > 20);  // the comparisons saw frozen pieces
      CHECK(r.differing == 0);
      // Equal at every step is not enough: a piece never thawed would show its frozen frame on
      // both sides. After the close every piece animates again.
      CHECK(r.frozen_after_close == 0);
      CHECK(r.pushes_where_card_was > 20);
    }
  }
}

TEST_CASE(
    "present table: the safety net: pieces only a detail's draw margin reaches, past its box, are "
    "frozen while it is open and thawed when it closes") {
  // The detail's own invalidations (opening, closing) cover its box. A draw margin past the box
  // (here its back pill's outline, the card forced just right of the fourth plant's ring)
  // reaches pieces those invalidations never meet: opening must still stop their pushes, and
  // closing must still thaw them. The pixels must hold at every step meanwhile.
  for (const bool compare : {false, true}) {
    CAPTURE(compare);
    const CardRun r = card_over_rings(kFullRateMemory, 0, compare, true);
    CHECK(r.frozen_past_box > 0);  // pieces reached past the box, frozen
    CHECK(r.frozen_clear == 0);
    CHECK(r.moving_in_still == 0);
    CHECK(r.steady.touching_published == 0);
    CHECK(r.steady.touching_pushes == 0);
    CHECK(r.steady.renders == 0);
    CHECK(r.steady.checks == 0);
    CHECK(r.frozen_after_close == 0);
    CHECK(r.differing == 0);
  }
}

TEST_CASE(
    "present table: the safety net: a piece thawed alone in a still ring freezes again at the "
    "ring's moment, and the ring's other pieces keep theirs") {
  // A frozen ring is several frozen pieces on one moment (D-085). A change over one of them
  // thaws only it (D-082); its next frame, the detail still open, stops it again with its group.
  // It must stop at the moment the group already shows: pointing the group at the new frame's
  // moment would move the other pieces' descriptors without their being redrawn (they are
  // frozen, so nothing redraws them), so the panel would keep the old moment there while the
  // thawed piece was drawn at the new one, and the frozen pieces' descriptors would no longer be
  // what the panel shows (D-082's freeze invariant).
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kFullRateMemory, nullptr,
          &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  PanelPresenter presenter;
  presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  const ui::ScreenWidgets& w = app.screen().widgets();
  lv_obj_update_layout(display.screen());
  lv_obj_set_pos(w.detail, 100, 100);  // over the top row (test-only, as card_over_rings())
  auto slot_of = [&table](lv_obj_t* img) {
    lv_area_t a;
    lv_obj_get_coords(img, &a);
    for (std::size_t slot = 0; slot < table.slots(); ++slot) {
      ui::PlanRect f;
      if (table.watched(slot, &f) && f.x == a.x1 && f.y == a.y1 && f.x + f.w - 1 == a.x2 &&
          f.y + f.h - 1 == a.y2) {
        return slot;
      }
    }
    return table.slots();
  };
  auto data_of = [](lv_obj_t* img) {
    const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
    return dsc != nullptr ? dsc->data : nullptr;
  };
  auto step = [&](std::uint32_t t) {
    display.set_time_ms(t);
    display.run_timers();
    app.screen().show_due_frames(presenter);
    player.tick(t);
    lv_refr_now(display.display());
  };
  auto differing = [&display]() {
    const std::vector<std::uint16_t> ref = lvgl_render(display.display());
    const std::vector<std::uint16_t>& panel = display.framebuffer();
    std::size_t n = 0;
    for (std::size_t i = 0; i < panel.size(); ++i) n += panel[i] != ref[i] ? 1U : 0U;
    return n;
  };
  std::uint32_t t = 0;
  for (; t <= 1504; t += kTickMs) {
    if (t == 1008) {
      display.tap(180, 64 + 120);  // plant 0: its card opens over the top row
      app.process_events();
      REQUIRE_FALSE(lv_obj_is_hidden(w.detail));
    }
    step(t);
  }
  REQUIRE(differing() == 0);  // the premise: the panel is LVGL's render with the card open
  // A shown ring whose every piece is frozen, with at least three pieces: the one the card does
  // not touch (if any) is the one a change will thaw.
  std::vector<lv_obj_t*> ring;
  lv_obj_t* thawed = nullptr;
  for (std::size_t pin = 0; pin < w.pin_pulse.size() && thawed == nullptr; ++pin) {
    if (lv_obj_is_hidden(w.pin_pulse[pin])) continue;
    const std::vector<lv_obj_t*> pieces = app.screen().pulse_ring_pieces(pin);
    if (pieces.size() < 3) continue;
    bool all_frozen = true;
    for (lv_obj_t* img : pieces) all_frozen = all_frozen && table.frozen(slot_of(img));
    if (!all_frozen) continue;
    ring = pieces;
    thawed = pieces.front();
    for (lv_obj_t* img : pieces) {
      lv_area_t a;
      lv_obj_get_coords(img, &a);
      if (!overlay_touches(w.detail, a)) thawed = img;
    }
  }
  REQUIRE(thawed != nullptr);
  // What each piece's descriptor holds while the ring is still: one moment, the panel's.
  std::vector<const std::uint8_t*> held;
  for (lv_obj_t* img : ring) held.push_back(data_of(img));
  // Something changed over that piece alone: LVGL repaints it (from its frozen descriptor), and
  // the invalidation thaws it and nothing else of the ring (the pieces are disjoint).
  lv_area_t a;
  lv_obj_get_coords(thawed, &a);
  lv_obj_invalidate_area(display.screen(), &a);
  REQUIRE_FALSE(table.frozen(slot_of(thawed)));
  std::size_t still_frozen = 0;
  for (lv_obj_t* img : ring) still_frozen += img != thawed && table.frozen(slot_of(img));
  REQUIRE(still_frozen == ring.size() - 1);
  // Its next frames come due with the card still open: it stops again, with its ring.
  std::size_t diff = 0;
  for (const std::uint32_t end = t + 10 * kTickMs; t <= end; t += kTickMs) {
    step(t);
    diff += differing();
  }
  REQUIRE(table.frozen(slot_of(thawed)));
  CHECK(diff == 0);
  // One moment per ring: every piece holds the frame it held when the ring stopped.
  for (std::size_t i = 0; i < ring.size(); ++i) {
    CAPTURE(i);
    CHECK(table.frozen(slot_of(ring[i])));
    CHECK(data_of(ring[i]) == held[i]);
  }
}

namespace {

// ---- the sidebar (D-083): the detail beside the map, never over it -----------------------------

/// Areas LVGL was asked to repaint, and areas it rendered, for one step.
std::vector<lv_area_t> g_invalidated;
std::vector<lv_area_t> g_rendered;
std::uint32_t g_render_starts = 0;

void record_invalidation(lv_event_t* e) {
  const auto* a = static_cast<const lv_area_t*>(lv_event_get_param(e));
  if (a != nullptr) g_invalidated.push_back(*a);
}
void record_render(lv_event_t* e) {
  ++g_render_starts;
  auto* d = static_cast<lv_display_t*>(lv_event_get_current_target(e));
  for (std::uint32_t i = 0; i < d->inv_p; ++i) {
    if (d->inv_area_joined[i] == 0U) g_rendered.push_back(d->inv_areas[i]);
  }
}

std::uint64_t overlap_px(const lv_area_t& a, const lv_area_t& b) {
  lv_area_t c;
  return lv_area_intersect(&c, &a, &b) ? static_cast<std::uint64_t>(lv_area_get_size(&c)) : 0U;
}

struct SidebarPhase {
  std::uint32_t steps = 0;
  std::uint32_t renders = 0;          ///< LVGL refreshes (render starts)
  std::uint64_t rendered_px = 0;      ///< pixels those refreshes rendered (their joined areas)
  std::uint32_t map_renders = 0;      ///< rendered areas meeting the map
  std::uint64_t invalidated_px = 0;   ///< pixels LVGL was asked to repaint, anywhere
  std::uint64_t map_invalidated = 0;  ///< of them, pixels on the map
  std::uint64_t outside_slot_px = 0;  ///< of them, pixels neither in the column nor the top bar
  std::uint64_t outside_card_px = 0;  ///< of them, pixels outside the detail's card
  std::uint32_t checks = 0;
  std::uint32_t admitted = 0;
  std::uint32_t restarts = 0;
  std::uint32_t fallbacks = 0;
  std::uint32_t frozen = 0;
  std::uint32_t pushes = 0;
};

struct SidebarRun {
  ui::PulseCounters pulses;
  SidebarPhase before;      ///< 400 ms to the opening
  SidebarPhase opening;     ///< 1008 ms (a HUD row tapped) to 1200 ms
  SidebarPhase steady;      ///< 1200 ms to 2000 ms, the first plant's detail open
  SidebarPhase switching;   ///< 2000 ms (another pin selected) to 2200 ms
  SidebarPhase steady2;     ///< 2200 ms to 2400 ms
  SidebarPhase pressing;    ///< 2400 ms (the feedback button pressed, D-086) to 2608 ms
  SidebarPhase committing;  ///< 2608 ms (its undo window passed: Saved) to 2800 ms
  SidebarPhase update;      ///< 2800 ms (the selected plant reports again) to 3008 ms
  SidebarPhase closing;     ///< 3008 ms (the back pill) to 3600 ms
  lv_area_t card{};
  lv_area_t map{};
  std::size_t pieces = 0;      ///< admitted pieces at the end of steady
  double rate = 0;             ///< the frames a second they are due, all together
  std::size_t frozen_end = 0;  ///< frozen slots at the end of steady
  std::size_t differing = 0;   ///< with `compare`: pixels differing from LVGL's render, summed
  std::uint32_t compared = 0;
  std::uint32_t open_compared = 0;
  std::size_t control_differing = 0;
  std::string switched_to;  ///< the selection after the switch
  std::string seen_after_update;
  bool hud_hidden_while_open = false;
  std::string feedback_after_press;   ///< the button's words after the press
  std::string feedback_after_commit;  ///< ...and once committed
  std::size_t feedback_records = 0;
};

/// plant_rows(), soil, `memory` for the sprites: nothing open until 1008 ms, when the first
/// thirsty-plant row is tapped (the HUD, beside the map); at 2000 ms another pin is selected on
/// the map (TapMap, as route_touch() sends it: injected, so the press ring a finger would draw on
/// the map, D-056, is not counted with the detail's own cost); at 2800 ms the selected plant
/// reports again (the same value, freshly stamped: only the detail's seen time changes; the
/// Screen is updated with the view model alone, as the panel's view path does, without the heat
/// rebuild the host App starts on any new readings, which the panel throttles separately,
/// D-047); at 3008 ms the back pill is tapped; run to 3600 ms. The feedback button is offered
/// (D-086): at 2400 ms it is tapped (a real press and release through LVGL), at 2608 ms its undo
/// window is passed and the press committed.
SidebarRun sidebar_beside_rings(std::size_t memory, std::size_t batch_px, bool compare,
                                bool real_press = false) {
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, memory, nullptr, &table);
  REQUIRE(detail_placement(s.config) == DetailPlacement::Sidebar);
  app.set_layer(Layer::Soil);
  app.offer_feedback(true);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  SidebarRun r;
  if (compare) {
    const std::vector<std::uint16_t> ref = lvgl_render(display.display());
    const std::vector<std::uint16_t>& panel = display.framebuffer();
    for (std::size_t i = 0; i < panel.size(); ++i) r.control_differing += panel[i] != ref[i];
  }
  PanelPresenter presenter;
  presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  presenter.batch_px = batch_px;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  lv_display_add_event_cb(display.display(), record_invalidation, LV_EVENT_INVALIDATE_AREA,
                          nullptr);
  lv_display_add_event_cb(display.display(), record_render, LV_EVENT_RENDER_START, nullptr);
  const ui::ScreenWidgets& w = app.screen().widgets();
  const CanvasRect& m = s.config.canvas.map_area;
  r.map = lv_area_t{m.x, m.y, m.x + m.width - 1, m.y + m.height - 1};
  for (std::uint32_t t = 400; t <= 3600; t += kTickMs) {
    display.set_time_ms(t);
    g_invalidated.clear();
    g_rendered.clear();
    g_render_starts = 0;
    if (t == 1008) {
      lv_area_t row;
      lv_obj_get_coords(w.hud_card[0], &row);
      display.tap((row.x1 + row.x2) / 2, (row.y1 + row.y2) / 2);
      REQUIRE(app.process_events() == 1);
      REQUIRE_FALSE(lv_obj_is_hidden(w.detail));
      lv_obj_get_coords(w.overlay_card, &r.card);
      r.hud_hidden_while_open = lv_obj_is_hidden(w.hud_card[0]);
    }
    const CanvasPoint other_pin{180.0 + 64.0 * 3, 64.0 + 120.0 + 152.0};
    if (t == 2000) {
      // The second row's fourth plant: another pin, on the map.
      if (real_press) {
        // A finger: the press draws D-056's ring on the pin at once, the release hides it and
        // the click sends the tap.
        display.press(static_cast<std::int32_t>(other_pin.x),
                      static_cast<std::int32_t>(other_pin.y));
      } else {
        app.on_ui_event(UiEvent::tap_map(other_pin));
        REQUIRE(app.process_events() == 1);
        r.switched_to = app.ui_state().selected_pin.value_or("");
      }
    }
    if (real_press && t == 2000 + 4 * kTickMs) {
      display.release();
      REQUIRE(app.process_events() == 1);
      r.switched_to = app.ui_state().selected_pin.value_or("");
    }
    if (t == 2400) {
      lv_area_t button;
      REQUIRE_FALSE(lv_obj_is_hidden(w.detail_feedback));
      lv_obj_get_coords(w.detail_feedback, &button);
      display.tap((button.x1 + button.x2) / 2, (button.y1 + button.y2) / 2);
      REQUIRE(app.process_events() == 1);
      r.feedback_after_press = lv_label_get_text(w.detail_feedback_label);
    }
    if (t == 2608) {
      app.advance_feedback(kFeedbackUndoMs);
      r.feedback_after_commit = lv_label_get_text(w.detail_feedback_label);
      r.feedback_records = app.feedback_records();
    }
    if (t == 2800) {
      Readings again = s.readings;
      const std::string& id = r.switched_to;
      const std::string entity = "sensor.example_rows_" + id.substr(4);
      again.by_entity[entity].last_updated = s.now;  // the same value, reported just now
      ViewModel vm = app.view_model();
      build_view_model(s.config, again, s.now, app.ui_state(), vm,
                       HistorySource{&app.history(), app.screen().history_columns(), 0});
      vm.detail_feedback = app.view_model().detail_feedback;  // as the App offers it
      ui::SourceStatus status;
      status.heat_baked = app.screen().bake_ready();  // as the App's own updates say
      // The App's own header, so only what the reading changes is changed.
      app.screen().update(vm, ui::HeaderText{clock_text(s.now, 0), ui::summary_text(vm.summary)},
                          s.now, status);
      r.seen_after_update = lv_label_get_text(w.overlay_seen);
    }
    if (t == 3008) {
      lv_area_t back;
      lv_obj_get_coords(w.detail_close, &back);
      display.tap((back.x1 + back.x2) / 2, (back.y1 + back.y2) / 2);
      REQUIRE(app.process_events() == 1);
      REQUIRE(lv_obj_is_hidden(w.detail));
    }
    SidebarPhase* ph = t < 1008   ? &r.before
                       : t < 1200 ? &r.opening
                       : t < 2000 ? &r.steady
                       : t < 2200 ? &r.switching
                       : t < 2400 ? &r.steady2
                       : t < 2608 ? &r.pressing
                       : t < 2800 ? &r.committing
                       : t < 3008 ? &r.update
                                  : &r.closing;
    ui::Screen::ShownFrames tally;
    const std::uint32_t restarts_before = player.stats().restarts;
    const std::uint32_t pushes_before = presenter.pushes;
    display.run_timers();
    app.screen().show_due_frames(presenter, &tally);
    player.tick(t);
    ++ph->steps;
    ph->renders += g_render_starts;
    for (const lv_area_t& a : g_rendered) {
      ph->rendered_px += static_cast<std::uint64_t>(lv_area_get_size(&a));
      lv_area_t c;
      if (lv_area_intersect(&c, &a, &r.map)) ++ph->map_renders;
    }
    const lv_area_t slot{1280 - kDetailSidebarWidth, 64, 1279, 799};
    const lv_area_t top_bar{0, 0, 1279, 63};
    for (const lv_area_t& a : g_invalidated) {
      const auto px = static_cast<std::uint64_t>(lv_area_get_size(&a));
      ph->invalidated_px += px;
      ph->map_invalidated += overlap_px(a, r.map);
      ph->outside_slot_px += px - overlap_px(a, slot) - overlap_px(a, top_bar);
      ph->outside_card_px += px - overlap_px(a, r.card);
    }
    ph->checks += tally.checks;
    ph->admitted += tally.admitted;
    ph->restarts += player.stats().restarts - restarts_before;
    ph->fallbacks += tally.invalidated;
    ph->frozen += tally.frozen;
    ph->pushes += presenter.pushes - pushes_before;
    if (ph == &r.steady && t + kTickMs >= 2000) {
      for (std::size_t k = 0; k < table.slots(); ++k) {
        r.frozen_end += table.frozen(k) ? 1U : 0U;
        if (!table.published(k)) continue;
        const ui::AnimPiece& p = table.piece(k);
        ++r.pieces;
        if (p.count > 1 && p.frame_ms > 0) r.rate += 1000.0 / p.frame_ms;
      }
    }
    if (compare) {
      lv_refr_now(display.display());
      const std::vector<std::uint16_t> ref = lvgl_render(display.display());
      const std::vector<std::uint16_t>& panel = display.framebuffer();
      std::size_t dd = 0;
      for (std::size_t i = 0; i < panel.size(); ++i) dd += panel[i] != ref[i] ? 1U : 0U;
      r.differing += dd;
      ++r.compared;
      r.open_compared += lv_obj_is_hidden(w.detail) ? 0U : 1U;
    }
  }
  r.pulses = app.screen().pulse_counters();
  lv_display_remove_event_cb_with_user_data(display.display(), record_invalidation, nullptr);
  lv_display_remove_event_cb_with_user_data(display.display(), record_render, nullptr);
  return r;
}

void print_sidebar_phase(const char* name, const SidebarPhase& p) {
  std::printf(
      "  %-9s %3u steps: %u refreshes, %.1f kpx rendered (%u areas on the map), %.1f kpx "
      "invalidated (%.1f on the map, %.1f outside the column and top bar), %u checks, %u "
      "admitted, %u restarts, %u fallbacks, %u frozen, %u pushes\n",
      name, p.steps, p.renders, static_cast<double>(p.rendered_px) / 1000.0, p.map_renders,
      static_cast<double>(p.invalidated_px) / 1000.0,
      static_cast<double>(p.map_invalidated) / 1000.0,
      static_cast<double>(p.outside_slot_px) / 1000.0, p.checks, p.admitted, p.restarts,
      p.fallbacks, p.frozen, p.pushes);
}

}  // namespace

TEST_CASE("sidebar: open beside pulsing rings, the map costs nothing per frame, at /1") {
  // Issue 49: the floating card cost the panel's main loop a sixth of its idle rate, and the
  // freeze that fixed it left stills well past the card. The sidebar is beside the map: once it
  // is open nothing about it may reach the map, and every pulse keeps being pushed at its rate.
  // Pushed alone, so a push is one piece's frame.
  const SidebarRun r = sidebar_beside_rings(kFullRateMemory, 0, false);
  std::printf("sidebar beside rings at /%u [plant rows, soil, %zu rings, %zu pieces]:\n",
              r.pulses.frame_divisor, r.pulses.rings_shown, r.pieces);
  for (const auto& [name, p] : {std::pair<const char*, const SidebarPhase*>{"before", &r.before},
                                {"opening", &r.opening},
                                {"steady", &r.steady},
                                {"switching", &r.switching},
                                {"steady2", &r.steady2},
                                {"pressing", &r.pressing},
                                {"committing", &r.committing},
                                {"update", &r.update},
                                {"closing", &r.closing}}) {
    print_sidebar_phase(name, *p);
  }
  // The premises: the full rate, every ring animated, the detail open in the HUD's place, and the
  // switch landed on another plant.
  REQUIRE(r.pulses.frame_rate3 == 3);
  REQUIRE(r.pulses.rings_shown == 18);
  REQUIRE(r.steady.steps > 40);
  REQUIRE(r.pieces > 30);
  CHECK(r.hud_hidden_while_open);
  CHECK(r.switched_to == "pin_11");
  // The card is beside the map, not over it.
  CHECK(r.card.x1 > r.map.x2);
  // Steady, twice: nothing at all, and every piece pushed at its due rate.
  for (const SidebarPhase* p : {&r.steady, &r.steady2}) {
    CHECK(p->renders == 0);
    CHECK(p->map_renders == 0);
    CHECK(p->invalidated_px == 0);
    CHECK(p->checks == 0);
    CHECK(p->admitted == 0);
    CHECK(p->restarts == 0);
    CHECK(p->fallbacks == 0);
    CHECK(p->frozen == 0);
    const double seconds = static_cast<double>(p->steps) * kTickMs / 1000.0;
    const double pushed = static_cast<double>(p->pushes) / seconds;
    MESSAGE("pushes " << pushed << "/s for " << r.rate << " frames/s due");
    CHECK(pushed > 0.95 * r.rate);
  }
  CHECK(r.frozen_end == 0);
  // The feedback button (D-086): pressed through LVGL, it said Noted; committed, Saved, once.
  CHECK(r.feedback_after_press == "Noted, undo");
  CHECK(r.feedback_after_commit == "Saved");
  CHECK(r.feedback_records == 1);
  for (const SidebarPhase* p : {&r.pressing, &r.committing}) {
    CHECK(p->invalidated_px > 0);  // positive control: the button did repaint
    CHECK(p->outside_card_px == 0);
  }
  // Opening, switching, closing, a reading for the selected plant and the feedback button:
  // bounded, and none of it on the map. The freeze rule never fires.
  for (const SidebarPhase* p :
       {&r.opening, &r.switching, &r.pressing, &r.committing, &r.update, &r.closing}) {
    CHECK(p->map_renders == 0);
    CHECK(p->map_invalidated == 0);
    CHECK(p->checks == 0);
    CHECK(p->admitted == 0);
    CHECK(p->restarts == 0);
    CHECK(p->fallbacks == 0);
    CHECK(p->frozen == 0);
    CHECK(p->renders <= 4);
  }
  // A reading for the selected plant repaints only the sidebar (its seen time), and something.
  CHECK(r.seen_after_update == "seen just now");
  CHECK(r.update.invalidated_px > 0);
  CHECK(r.update.outside_card_px == 0);
  // The transitions repaint inside the column (and the top bar) only, at most the column once.
  for (const SidebarPhase* p :
       {&r.opening, &r.switching, &r.pressing, &r.committing, &r.update, &r.closing}) {
    CHECK(p->outside_slot_px == 0);
    CHECK(p->rendered_px <= 360U * 736U);
  }
}

TEST_CASE("sidebar: a real press and release on another pin is bounded, at /1") {
  // D-083: with the sidebar open a tap on another pin switches the detail, and the press ring
  // (D-056) a finger draws on that pin is part of the cost (the test above injects the tap and
  // does not see it). Same run, the tap delivered as a press and a release.
  const SidebarRun r = sidebar_beside_rings(kFullRateMemory, 0, false, true);
  const SidebarRun injected = sidebar_beside_rings(kFullRateMemory, 0, false, false);
  print_sidebar_phase("switching", r.switching);
  print_sidebar_phase("injected", injected.switching);
  REQUIRE(r.pulses.frame_rate3 == 3);
  REQUIRE(r.pulses.rings_shown == 18);
  REQUIRE(r.switched_to == "pin_11");
  // The ring's own box is a plant's radius plus 6 (56 px square, 3.1 kpx), drawn at the press
  // and cleared at the release; every piece it touches is revoked by that invalidation and
  // checked and admitted again. Measured (soil, /1, 18 rings, 111 pieces admitted): 77.1 kpx of
  // the map invalidated, 3 refreshes, 12 checks, 9 admissions, 6 fallbacks, 0 restarts, 0 frozen,
  // the same in three runs (the run is deterministic). The bounds are those numbers plus a fixed
  // margin (1 kpx, one of each count): the cost is the pieces under the ring, not the ring. (With
  // one frame set per ring tile, D-070's cut, it was 79.1 kpx, 10 checks, 8 admissions and 4
  // fallbacks in 90 pieces: D-085's fixed cut is finer where the 12 watered plants' tiles cross
  // the dry ones', so a few more pieces sit under the ring.)
  // The injected run is the control: the same switch with no press draws nothing on the map.
  CHECK(injected.switching.map_invalidated == 0);
  CHECK(r.switching.map_invalidated > 0);  // positive control: the ring is on the map
  CHECK(r.switching.map_invalidated <= 78200U);
  CHECK(r.switching.renders <= 4);
  CHECK(r.switching.checks <= 13);
  CHECK(r.switching.admitted <= 10);
  CHECK(r.switching.fallbacks <= 7);
  CHECK(r.switching.restarts == 0);
  CHECK(r.switching.frozen == 0);
  CHECK(r.steady.map_invalidated == 0);
  // The pulses resume pushing at their rate afterwards.
  CHECK(r.steady2.pushes > 0);
  CHECK(r.steady2.pushes + r.steady2.pushes / 10 >= injected.steady2.pushes);
  CHECK(r.steady2.checks == 0);
  CHECK(r.steady2.map_invalidated == 0);
}

TEST_CASE(
    "sidebar: the panel equals LVGL's render at every step, open, switching and closing, at /1 "
    "and /4, alone and batched") {
  for (const bool full : {true, false}) {
    for (const std::size_t batch_px : {std::size_t{0}, std::size_t{128 * 128}}) {
      CAPTURE(full);
      CAPTURE(batch_px);
      const SidebarRun r =
          sidebar_beside_rings(full ? kFullRateMemory : quarter_rate_memory(), batch_px, true);
      REQUIRE(r.pulses.frame_rate3 == (full ? 3U : 12U));
      REQUIRE(r.control_differing == 0);
      REQUIRE(r.open_compared > 100);
      CHECK(r.differing == 0);
      CHECK(r.steady.frozen == 0);
    }
  }
}

namespace {

// ---- the takeover (D-083): the map is not on screen, so nothing about it may cost anything -----

/// Checks every push against the clock: the frame pushed for a piece is the one frame_at() says
/// for the tick's time (pushed alone, so a push is one piece).
struct ClockPresenter final : ui::Presenter {
  PanelPresenter* inner = nullptr;
  const ui::PresentTable* table = nullptr;
  std::uint32_t now_ms = 0;
  std::uint32_t pushes = 0;
  std::uint32_t on_clock = 0;
  std::uint32_t off_clock = 0;
  bool present(int x, int y, const ui::View565& tile) override {
    ++pushes;
    bool matched = false;
    for (std::size_t k = 0; k < table->slots() && !matched; ++k) {
      if (!table->published(k)) continue;
      const ui::AnimPiece& p = table->piece(k);
      if (p.x != x || p.y != y) continue;
      matched = true;
      const int f = ui::frame_at(p, now_ms);
      const std::uint16_t* expect = p.px + static_cast<std::size_t>(f) * p.frame_px;
      if (f >= 0 && tile.px == expect) {
        ++on_clock;
      } else {
        ++off_clock;
      }
    }
    if (!matched) ++off_clock;
    return inner->present(x, y, tile);
  }
  std::size_t max_block_px() const override { return 0; }
};

struct TakeoverPhase {
  std::uint32_t steps = 0;
  std::uint32_t renders = 0;
  std::uint64_t invalidated_px = 0;
  std::uint32_t checks = 0;
  std::uint32_t admitted = 0;
  std::uint32_t restarts = 0;
  std::uint32_t fallbacks = 0;
  std::uint32_t frozen = 0;
  std::uint32_t pushes = 0;
  std::uint32_t player_ticks = 0;
};

struct TakeoverRun {
  ui::PulseCounters pulses;
  TakeoverPhase before;   ///< 400 ms to the opening
  TakeoverPhase opening;  ///< 1008 ms (a HUD row tapped) to 1200 ms
  TakeoverPhase steady;   ///< 1200 ms to 2400 ms, the takeover open
  TakeoverPhase closing;  ///< 2400 ms (its close control) to 3200 ms
  // At the start and end of steady: what the sprites hold and have done, and the memory port.
  ui::PulseCounters steady_start;
  ui::PulseCounters steady_end;
  std::size_t bulk_start = 0;
  std::size_t bulk_end = 0;
  bool base_hidden = false;    ///< the map, top bar and HUD hidden while it was open
  std::uint32_t on_clock = 0;  ///< pushes after the close of the clock's frame
  std::uint32_t off_clock = 0;
  std::size_t differing = 0;  ///< the panel against LVGL's render at the end
};

/// plant_rows() with a takeover config, soil, sprites at /1: the first thirsty-plant row is
/// tapped at 1008 ms and the takeover covers the canvas; at 2400 ms its close control is tapped;
/// run to 3200 ms. A reading changes under it at 1808 ms (a pin the map would redraw).
TakeoverRun takeover_over_rings() {
  Scenario s = plant_rows();
  s.config.detail.presentation = DetailPresentation::Takeover;
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kFullRateMemory, nullptr,
          &table);
  REQUIRE(detail_placement(s.config) == DetailPlacement::Takeover);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  PanelPresenter panel;
  panel.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  ClockPresenter presenter;
  presenter.inner = &panel;
  presenter.table = &table;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  lv_display_add_event_cb(display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA, nullptr);
  lv_display_add_event_cb(display.display(), count_render, LV_EVENT_RENDER_START, nullptr);
  const ui::ScreenWidgets& w = app.screen().widgets();
  TakeoverRun r;
  for (std::uint32_t t = 400; t <= 3200; t += kTickMs) {
    display.set_time_ms(t);
    g_invalidated_px = 0;
    g_renders = 0;
    if (t == 1008) {
      lv_area_t row;
      lv_obj_get_coords(w.hud_card[0], &row);
      display.tap((row.x1 + row.x2) / 2, (row.y1 + row.y2) / 2);
      REQUIRE(app.process_events() == 1);
      REQUIRE_FALSE(lv_obj_is_hidden(w.detail));
      r.base_hidden = lv_obj_is_hidden(w.base);
    }
    if (t == 1200) {
      r.steady_start = app.screen().pulse_counters();
      r.bulk_start = ui::bulk_stats().in_use;
    }
    if (t == 1808) {
      // A reading under it: another plant than the one shown, drier still (its ring, the heat
      // image and the HUD's order would all be redrawn on the map; the takeover shows none of
      // them). The host rebuilds its heat image at once.
      Readings drier = s.readings;
      drier.by_entity["sensor.example_rows_5"].value = 1.0;
      app.set_readings(drier, s.now);
    }
    if (t == 2400) {
      r.steady_end = app.screen().pulse_counters();
      r.bulk_end = ui::bulk_stats().in_use;
      lv_area_t close;
      lv_obj_get_coords(w.detail_close, &close);
      display.tap((close.x1 + close.x2) / 2, (close.y1 + close.y2) / 2);
      REQUIRE(app.process_events() == 1);
      REQUIRE(lv_obj_is_hidden(w.detail));
      presenter.on_clock = 0;
      presenter.off_clock = 0;
    }
    TakeoverPhase* ph = t < 1008   ? &r.before
                        : t < 1200 ? &r.opening
                        : t < 2400 ? &r.steady
                                   : &r.closing;
    ui::Screen::ShownFrames tally;
    const std::uint32_t restarts_before = player.stats().restarts;
    const std::uint32_t pushes_before = presenter.pushes;
    const std::uint32_t ticks_before = player.stats().ticks;
    display.run_timers();
    app.screen().show_due_frames(presenter, &tally);
    presenter.now_ms = t;
    player.tick(t);
    ++ph->steps;
    ph->renders += g_renders;
    ph->invalidated_px += g_invalidated_px;
    ph->checks += tally.checks;
    ph->admitted += tally.admitted;
    ph->restarts += player.stats().restarts - restarts_before;
    ph->fallbacks += tally.invalidated;
    ph->frozen += tally.frozen;
    ph->pushes += presenter.pushes - pushes_before;
    ph->player_ticks += player.stats().ticks - ticks_before;
  }
  r.on_clock = presenter.on_clock;
  r.off_clock = presenter.off_clock;
  r.pulses = app.screen().pulse_counters();
  const std::vector<std::uint16_t> shown = display.framebuffer();
  lv_obj_invalidate(display.screen());
  display.render();
  const std::vector<std::uint16_t>& lvgl = display.framebuffer();
  for (std::size_t i = 0; i < shown.size(); ++i) r.differing += shown[i] != lvgl[i] ? 1U : 0U;
  lv_display_remove_event_cb_with_user_data(display.display(), count_invalidation, nullptr);
  lv_display_remove_event_cb_with_user_data(display.display(), count_render, nullptr);
  return r;
}

void print_takeover_phase(const char* name, const TakeoverPhase& p) {
  std::printf(
      "  %-8s %3u steps: %u refreshes, %.1f kpx invalidated, %u checks, %u admitted, %u "
      "restarts, %u fallbacks, %u frozen, %u pushes in %u player ticks\n",
      name, p.steps, p.renders, static_cast<double>(p.invalidated_px) / 1000.0, p.checks,
      p.admitted, p.restarts, p.fallbacks, p.frozen, p.pushes, p.player_ticks);
}

}  // namespace

TEST_CASE("takeover: while it covers the map the player is paused, and resumes by the clock") {
  // D-083: a takeover hides the map. Nothing about the pulses may cost anything meanwhile: no
  // push, no check, no admission, no invalidation, no refresh, no capture, no memory taken or
  // given. Closed, every piece is checked again and pushed at the frame the clock says.
  const TakeoverRun r = takeover_over_rings();
  std::printf("takeover over rings at /%u [plant rows, soil, %zu rings]:\n", r.pulses.frame_divisor,
              r.pulses.rings_shown);
  print_takeover_phase("before", r.before);
  print_takeover_phase("opening", r.opening);
  print_takeover_phase("steady", r.steady);
  print_takeover_phase("closing", r.closing);
  // The premises: rings pushed before it opened, the player ticking all along.
  REQUIRE(r.pulses.frame_rate3 == 3);
  REQUIRE(r.pulses.rings_shown == 18);
  REQUIRE(r.before.pushes > 100);
  REQUIRE(r.steady.player_ticks == r.steady.steps);
  CHECK(r.base_hidden);
  // Opening: one refresh of the takeover; no check or admission.
  CHECK(r.opening.renders <= 2);
  CHECK(r.opening.checks == 0);
  CHECK(r.opening.admitted == 0);
  // Steady: nothing at all.
  CHECK(r.steady.pushes == 0);
  CHECK(r.steady.checks == 0);
  CHECK(r.steady.admitted == 0);
  CHECK(r.steady.restarts == 0);
  CHECK(r.steady.fallbacks == 0);
  CHECK(r.steady.frozen == 0);
  CHECK(r.steady.renders == 0);
  CHECK(r.steady.invalidated_px == 0);
  CHECK(r.steady_end.frames == r.steady_start.frames);
  CHECK(r.steady_end.captures == r.steady_start.captures);
  CHECK(r.steady_end.sets_built == r.steady_start.sets_built);
  CHECK(r.steady_end.tile_bytes == r.steady_start.tile_bytes);
  CHECK(r.bulk_end == r.bulk_start);
  // Closed: pushes again, each of them the clock's frame, and the panel is what LVGL draws.
  CHECK(r.closing.pushes > 100);
  CHECK(r.closing.checks > 0);
  CHECK(r.on_clock > 100);
  CHECK(r.off_clock == 0);
  CHECK(r.differing == 0);
}

TEST_CASE("rate ladder at the panel's scale: 4/3 between /2's need and /1's") {
  // plant_rows(): 30 plants, 18 pulsing. The needs of every step from a Screen with memory to
  // spare, then a budget between the 4/3 step's need and the full rate's: the ladder must choose
  // 4/3 (36 ring frames a cycle, 22.7 frames/s), every ring still animated.
  const Scenario s = plant_rows();
  std::array<std::size_t, 5> need{};
  {
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    App app(display.screen(), s.config, s.readings, s.now, 0, &photos, 64U * 1024U * 1024U);
    app.set_layer(Layer::Soil);
    need = app.screen().pulse_counters().need_bytes;
  }
  std::printf(
      "rate ladder [plant rows, 18 pulsing]: need /1 %zu KiB, 4/3 %zu KiB, /2 %zu KiB, /4 %zu "
      "KiB, /8 %zu KiB\n",
      need[0] / 1024, need[1] / 1024, need[2] / 1024, need[3] / 1024, need[4] / 1024);
  REQUIRE(need[0] > need[1]);
  REQUIRE(need[1] > need[2]);
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, (need[0] + need[1]) / 2);
  app.set_layer(Layer::Soil);
  const ui::PulseCounters c = app.screen().pulse_counters();
  std::printf("  budget %zu KiB: rate3 %u, %zu rings animated, holding %zu KiB\n",
              c.budget_bytes / 1024, c.frame_rate3, c.rings_shown, c.tile_bytes / 1024);
  CHECK(c.frame_rate3 == 4);
  CHECK(c.rings_shown == 18);
  CHECK(c.tile_bytes <= need[1]);
}

TEST_CASE(
    "rate ladder at the panel's scale: tables held only while composed, frames stored once, "
    "bring 4/3 into 18 MiB") {
  // plant_rows(), 18 rings. Each unit's tables (2 bytes a pixel per pulse reaching it) are freed
  // once its set is built, so the need counts them for one unit in composition (D-053's
  // amendment: /2 then needed 17,579 KiB, and this budget ran /2), and every ring pixel's frames
  // are stored once, in the piece of the fixed cut that holds it (D-085: /1, 4/3, /2 need 22,959
  // / 17,502 / 12,045 KiB). An 18 MiB budget must now run 4/3 with every ring animated, and what
  // the sprites hold once built must be inside it.
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, 18U * 1024U * 1024U);
  app.set_layer(Layer::Soil);
  const ui::PulseCounters c = app.screen().pulse_counters();
  std::printf("  18 MiB: rate3 %u, %zu rings animated, holding %zu KiB; need 4/3 %zu KiB\n",
              c.frame_rate3, c.rings_shown, c.tile_bytes / 1024, c.need_bytes[1] / 1024);
  CHECK(c.frame_rate3 == 4);
  CHECK(c.rings_shown == 18);
  CHECK(c.need_bytes[1] <= c.budget_bytes);
  CHECK(c.tile_bytes <= c.need_bytes[1]);
}

TEST_CASE("plant rows: every ring pixel's frames are stored once, at the size of the union") {
  // D-085: the 18 pulsing rings' tiles overlap in two rows of 8; with a frame set per tile the
  // overlap was stored once per tile holding it (17,579 KiB at /2, ring units the sum of the
  // tiles). Now the units holding ring frames are the pieces of a fixed cut, and their pixels are
  // exactly the union of the pulsing rings' tiles: counted here from the tiles' own markers.
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, 64U * 1024U * 1024U);
  app.set_layer(Layer::Soil);
  const ui::PulseCounters c = app.screen().pulse_counters();
  REQUIRE(c.rings_shown == 18);
  lv_obj_update_layout(display.screen());
  std::vector<std::uint8_t> mask(1280U * 800U, 0);
  std::size_t tiles_px = 0, union_px = 0;
  for (lv_obj_t* ring : app.screen().widgets().pin_pulse) {
    if (lv_obj_is_hidden(ring)) continue;
    lv_area_t a;
    lv_obj_get_coords(ring, &a);
    tiles_px += static_cast<std::size_t>(lv_area_get_width(&a)) *
                static_cast<std::size_t>(lv_area_get_height(&a));
    for (std::int32_t y = a.y1; y <= a.y2; ++y) {
      for (std::int32_t x = a.x1; x <= a.x2; ++x) {
        std::uint8_t& m = mask[static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x)];
        union_px += m == 0 ? 1U : 0U;
        m = 1;
      }
    }
  }
  std::printf(
      "plant rows, 18 rings: tiles %zu px, union %zu px, ring units %zu (%zu px); need /2 "
      "%zu bytes\n",
      tiles_px, union_px, c.ring_units, c.ring_unit_px, c.need_bytes[2]);
  CHECK(tiles_px > union_px + 50000U);  // the case under test: the tiles overlap a lot
  CHECK(c.ring_unit_px == union_px);
  // Pinned: what /2 needs for this house (the per-tile layer needed 18,000,896 bytes).
  CHECK(c.need_bytes[2] == 12334224U);
}
