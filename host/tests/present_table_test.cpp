// The present table and frame player on the real Screen (docs/decisions.md D-082), at the
// panel's scale: plant_rows() is 30 plants, 18 of them pulsing, two rows of 8 neighbours.
//
// The "panel" is the headless display's own framebuffer, which LVGL's refreshes repaint area by
// area (it renders straight into it) and the presenters write into between refreshes, in the
// order a real panel receives both. After a run it must equal what LVGL draws of the whole
// screen at the same instant, whether the player pushed every piece alone or in batches, and
// whatever LVGL redrew meanwhile (a tap's overlay over admitted pieces).
#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <vector>

#include "app.h"
#include "headless.h"
#include "hearthmap/ui/frame_player.h"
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
