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
#include <vector>

#include "app.h"
#include "headless.h"
#include "hearthmap/ui/frame_player.h"
#include "json_config.h"
#include "scenarios.h"

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;

namespace {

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
  // The overlay card opens over most of the top row's tiles: the invalidation that draws it
  // revokes every piece under it before LVGL's refresh, so no ring frame lands on the card.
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
    "present table: a pulsing pin under the open overlay, its graph redrawn, is never pushed "
    "over") {
  // The plant room's first plant pulses; its overlay (with a week of history, so the card shows
  // its opaque sparkline image, D-081) opens over its own ring and its neighbours'. Then a new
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
      for (lv_obj_t* ring : w.pin_pulse) {
        lv_area_t a;
        lv_obj_get_coords(ring, &a);
        if (!lv_obj_is_hidden(ring) && a.x1 <= card.x2 && card.x1 <= a.x2 && a.y1 <= card.y2 &&
            card.y1 <= a.y2) {
          ++rings_under_card;
        }
      }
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

struct CardRun {
  std::uint32_t open_steps = 0;
  std::uint32_t fallbacks = 0;       ///< frames shown by invalidation while the card was open
  std::uint32_t checks = 0;          ///< present checks while the card was open
  std::uint64_t invalidated_px = 0;  ///< pixels LVGL was asked to repaint while it was open
  std::uint32_t renders = 0;         ///< LVGL refreshes while it was open
  std::uint32_t pushes = 0;          ///< the player's pushes while it was open
  std::size_t rings_under_card = 0;
  std::size_t differing = 0;   ///< pixels differing from LVGL's full render, summed over checks
  std::uint32_t compared = 0;  ///< steps compared
  std::uint32_t close_compared = 0;  ///< comparisons on or after the step the card closed
  std::size_t end_differing = 0;     ///< at the end only, against LVGL's full render
  std::uint32_t parked = 0;          ///< frames not drawn at all while the card was open
  std::uint32_t admitted = 0;        ///< admissions while it was open (cropped ones included)
  std::uint32_t repainted = 0;       ///< small rectangles LVGL drew of admitted pieces
};

/// plant_rows(), soil: the card opens over the top row (plant 0 tapped at 1008 ms), stays open
/// until 3008 ms, then a tap outside closes it; run to 3600 ms. Counted while the card is open,
/// from 1200 ms (its own opening repaint done) to the close. With `compare`, after every step the
/// panel is compared with LVGL's full render of the screen (which revokes every piece: those
/// runs are for pixels only, not for counts).
CardRun card_over_rings(bool compare) {
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory, nullptr,
          &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  display.set_time_ms(0);
  display.render();
  PanelPresenter presenter;
  presenter.panel = const_cast<std::uint16_t*>(display.framebuffer().data());
  presenter.batch_px = 128 * 128;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  lv_display_add_event_cb(display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA, nullptr);
  lv_display_add_event_cb(display.display(), count_render, LV_EVENT_RENDER_START, nullptr);
  const ui::ScreenWidgets& w = app.screen().widgets();
  CardRun r;
  bool closed = false;
  for (std::uint32_t t = 0; t <= 3600; t += kTickMs) {
    display.set_time_ms(t);
    if (t == 1008) {
      display.tap(180, 64 + 120);  // plant 0: its card opens over the top row
      app.process_events();
      REQUIRE_FALSE(lv_obj_is_hidden(w.scrim));
    }
    if (t == 3008) {
      display.tap(1270, 790);  // outside the card: it closes
      app.process_events();
      REQUIRE(lv_obj_is_hidden(w.scrim));
      closed = true;
    }
    const bool counting = t >= 1200 && t < 3008;
    g_invalidated_px = 0;
    g_renders = 0;
    ui::Screen::ShownFrames tally;
    const std::uint32_t pushes_before = presenter.pushes;
    display.run_timers();
    app.screen().show_due_frames(presenter, &tally);
    player.tick(t);
    if (counting) {
      ++r.open_steps;
      r.fallbacks += tally.invalidated;
      r.checks += tally.checks;
      r.invalidated_px += g_invalidated_px;
      r.renders += g_renders;
      r.pushes += presenter.pushes - pushes_before;
      r.parked += tally.parked;
      r.admitted += tally.admitted;
      r.repainted += tally.repainted;
      lv_area_t card;
      lv_obj_get_coords(w.overlay_card, &card);
      for (lv_obj_t* ring : w.pin_pulse) {
        lv_area_t a;
        lv_obj_get_coords(ring, &a);
        if (!lv_obj_is_hidden(ring) && a.x1 <= card.x2 && card.x1 <= a.x2 && a.y1 <= card.y2 &&
            card.y1 <= a.y2) {
          ++r.rings_under_card;
        }
      }
    }
    if (compare) {
      // What LVGL still has pending (a fallback's invalidation) is drawn first, as its next
      // refresh would: the comparison is of what the panel settles to, not of a refresh's lag.
      lv_refr_now(display.display());
      const std::vector<std::uint16_t> panel = display.framebuffer();
      lv_obj_invalidate(display.screen());
      display.render();
      const std::vector<std::uint16_t>& lvgl = display.framebuffer();
      std::size_t dd = 0;
      for (std::size_t i = 0; i < panel.size(); ++i) dd += panel[i] != lvgl[i] ? 1U : 0U;
      r.differing += dd;
      ++r.compared;
      r.close_compared += closed ? 1U : 0U;
    }
  }
  // At the end (the card closed 600 ms ago), what the panel shows against LVGL's full render:
  // a piece admitted cropped beside the card must have been checked again when it closed.
  lv_refr_now(display.display());
  {
    const std::vector<std::uint16_t> panel = display.framebuffer();
    lv_obj_invalidate(display.screen());
    display.render();
    const std::vector<std::uint16_t>& lvgl = display.framebuffer();
    for (std::size_t i = 0; i < panel.size(); ++i) r.end_differing += panel[i] != lvgl[i] ? 1U : 0U;
  }
  lv_display_remove_event_cb_with_user_data(display.display(), count_invalidation, nullptr);
  lv_display_remove_event_cb_with_user_data(display.display(), count_render, nullptr);
  return r;
}

}  // namespace

TEST_CASE("present table: an open card over pulsing rings costs no work per frame") {
  // On the panel (b8f0fba, a card open over pulsing plants) every covered piece fell back to an
  // LVGL invalidation on each of its frames, after a check of the object tree, and the loop fell
  // to 8 turns a second; 36e18ac parked the pieces wholly under the card and cropped those it
  // hid along one edge, and the panel still showed 6 fallbacks and 6 checks a frame: pieces at
  // the card's corners and around its hint pill (rounded, with an extra draw margin). Here the
  // card clips pieces at its corners and along two edges, and the hint pill reaches others.
  // Every one of them must cost no check and no fallback per frame: parked, or pushed through
  // the rectangles that show, with LVGL drawing only the slivers under the pill's corners and
  // margin. Before: 190 fallbacks and 190 checks in 1.8 s (b8f0fba), 13 and 13 (36e18ac).
  const CardRun r = card_over_rings(false);
  std::printf(
      "card over rings [plant rows, soil, card open %.1f s]: %u fallbacks, %u checks, %u parked, "
      "%u admitted, %u slivers repainted, %.1f kpx asked to repaint in %u refreshes, %u pushes\n",
      static_cast<double>(r.open_steps) * kTickMs / 1000.0, r.fallbacks, r.checks, r.parked,
      r.admitted, r.repainted, static_cast<double>(r.invalidated_px) / 1000.0, r.renders, r.pushes);
  REQUIRE(r.open_steps > 100);
  REQUIRE(r.rings_under_card > 0);
  CHECK(r.parked > 50);    // the pieces under the card: frames that cost nothing
  CHECK(r.pushes > 50);    // the rings beside it, whole or in parts, still animate
  CHECK(r.repainted > 0);  // the slivers under the hint pill's corners are drawn by LVGL
  CHECK(r.fallbacks == 0);
  CHECK(r.checks == 0);
  CHECK(r.invalidated_px < 20000U);  // only those slivers (1,040 kpx before)
  CHECK(r.end_differing == 0);
}

TEST_CASE(
    "present table: with a card open over pulsing rings, and as it closes, the panel equals "
    "LVGL's render at every step") {
  const CardRun r = card_over_rings(true);
  REQUIRE(r.compared > 200);
  REQUIRE(r.close_compared > 30);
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
    "rate ladder at the panel's scale: tables held only while composed bring /2 into 18 MiB") {
  // plant_rows(), 18 rings. Each tile's tables (2 bytes a pixel per pulse reaching it) are freed
  // once its set is built, so the need counts them for one tile in composition, not for every
  // tile. Measured: /2 needs 17,579 KiB (19,651 KiB while every tile kept its tables, when this
  // budget gave /4). An 18 MiB budget must now run /2 with every ring animated, and what the
  // sprites hold once built must be inside it.
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, 18U * 1024U * 1024U);
  app.set_layer(Layer::Soil);
  const ui::PulseCounters c = app.screen().pulse_counters();
  std::printf("  18 MiB: rate3 %u, %zu rings animated, holding %zu KiB; need /2 %zu KiB\n",
              c.frame_rate3, c.rings_shown, c.tile_bytes / 1024, c.need_bytes[2] / 1024);
  CHECK(c.frame_rate3 == 6);
  CHECK(c.rings_shown == 18);
  CHECK(c.need_bytes[2] <= c.budget_bytes);
  CHECK(c.tile_bytes <= c.need_bytes[2]);
}
