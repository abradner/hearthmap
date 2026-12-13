// The theme switched at runtime (docs/decisions.md D-084): the App rebuilds its Screen in the new
// colours, as the panel does when its theme follows the sun. What a switch must leave behind is
// exactly what a fresh build in that theme draws; nothing of the old Screen may stay reachable
// (present table pieces, display callbacks, LVGL timers); and the UI state carries over.
#include <doctest/doctest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "app.h"
#include "headless.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/theme.h"
#include "json_config.h"
#include "lvgl_private.h"  // the display's event list, to count its callbacks
#include "scenarios.h"

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;
using hearthmap::ui::theme::ThemeId;

namespace {

/// Takes every frame: the whole screen is rendered next, from the frames in place (as
/// hearthmap-render does).
class TakeAll final : public ui::Presenter {
 public:
  bool present(int, int, const ui::View565&) override { return true; }
};

/// Counts pushes.
class Counting final : public ui::Presenter {
 public:
  bool present(int, int, const ui::View565&) override {
    ++pushes;
    return true;
  }
  std::uint32_t pushes = 0;
};

/// Both pulse cycles (rings 1584 ms, rooms 2800 ms) repeat after this long, so a frame drawn at
/// t and at t + kPeriod is the same frame.
constexpr std::uint32_t kPeriodMs = 277200;
static_assert(kPeriodMs % ui::theme::kPulseRingCycleMs == 0, "ring cycle");
static_assert(kPeriodMs % ui::theme::kRoomPulseCycleMs == 0, "room cycle");

Config flat_config() {
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  return *JsonConfigSource(slurp(dir + "config.json")).load().config;
}

ReadingsFixture fixture(const char* name) {
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/readings/";
  return *parse_readings(slurp(dir + name + ".json")).fixture;
}

/// The whole screen at LVGL time `t`, pulse frames taken as the renderer takes them.
std::vector<std::uint16_t> render_at(HeadlessDisplay& display, App& app, std::uint32_t t) {
  app.screen().set_frames_deferred(true);
  display.set_time_ms(t);
  display.run_timers();
  TakeAll all;
  app.screen().show_due_frames(all);
  lv_obj_invalidate(display.screen());
  display.render();
  return display.framebuffer();
}

std::size_t differing(const std::vector<std::uint16_t>& a, const std::vector<std::uint16_t>& b) {
  REQUIRE(a.size() == b.size());
  std::size_t n = 0;
  for (std::size_t i = 0; i < a.size(); ++i) n += a[i] != b[i] ? 1U : 0U;
  return n;
}

/// Basil's detail on the soil layer, with a week of history: the sidebar, the graph and pulses.
void open_basil(HeadlessDisplay& display, App& app, const ReadingsFixture& fx) {
  app.seed_history(fx.history);
  app.set_layer(Layer::Soil);
  display.tap(580, 119);
  REQUIRE(app.process_events() == 1);
}

/// A fresh build in `id`, drawn at `t`.
std::vector<std::uint16_t> fresh(ThemeId id, std::uint32_t t) {
  REQUIRE(ui::theme::select(id));
  const Config config = flat_config();
  const ReadingsFixture fx = fixture("history-week");
  HeadlessDisplay display(1280, 800);
  std::vector<std::uint16_t> out;
  {
    App app(display.screen(), config, fx.readings, fx.now, 0, nullptr, kPanelPulseMemory);
    open_basil(display, app, fx);
    out = render_at(display, app, t);
  }
  REQUIRE(ui::theme::select(ThemeId::Dark));
  return out;
}

std::size_t timer_count() {
  std::size_t n = 0;
  for (lv_timer_t* t = lv_timer_get_next(nullptr); t != nullptr; t = lv_timer_get_next(t)) ++n;
  return n;
}

struct DarkAfter {
  ~DarkAfter() { (void)ui::theme::select(ThemeId::Dark); }
};

}  // namespace

TEST_CASE("theme: select() is refused while a Screen exists, and allowed once none does") {
  const DarkAfter restore;
  REQUIRE(ui::theme::current().id == ThemeId::Dark);
  CHECK(ui::theme::live_screens() == 0);
  {
    const Config config = flat_config();
    const ReadingsFixture fx = fixture("all-ok");
    HeadlessDisplay display(1280, 800);
    App app(display.screen(), config, fx.readings, fx.now, 0, nullptr);
    CHECK(ui::theme::live_screens() == 1);
    CHECK_FALSE(ui::theme::select(ThemeId::Light));
    CHECK(ui::theme::current().id == ThemeId::Dark);
    CHECK(ui::theme::select(ThemeId::Dark));  // already current: nothing to refuse
  }
  CHECK(ui::theme::live_screens() == 0);
  CHECK(ui::theme::select(ThemeId::Light));
  CHECK(ui::theme::current().id == ThemeId::Light);
  CHECK(&ui::theme::current() == &ui::theme::kLight);
}

TEST_CASE("theme: dark -> light -> dark at runtime draws exactly a fresh build of each") {
  const DarkAfter restore;
  const std::vector<std::uint16_t> dark = fresh(ThemeId::Dark, 400);
  const std::vector<std::uint16_t> light = fresh(ThemeId::Light, 400);
  // The two themes really differ (else every comparison below would pass for nothing).
  CHECK(differing(dark, light) > dark.size() / 2);

  const Config config = flat_config();
  const ReadingsFixture fx = fixture("history-week");
  HeadlessDisplay display(1280, 800);
  App app(display.screen(), config, fx.readings, fx.now, 0, nullptr, kPanelPulseMemory);
  open_basil(display, app, fx);
  CHECK(differing(render_at(display, app, 400), dark) == 0);

  REQUIRE(app.set_theme(ThemeId::Light));
  CHECK(ui::theme::current().id == ThemeId::Light);
  CHECK(ui::theme::live_screens() == 1);
  // The UI state carried over: the soil layer, and basil's detail open in the sidebar.
  CHECK(app.ui_state().active_layer == Layer::Soil);
  REQUIRE(app.ui_state().selected_pin.has_value());
  CHECK(*app.ui_state().selected_pin == "plant_basil");
  const ui::ScreenWidgets& w = app.screen().widgets();
  CHECK_FALSE(lv_obj_is_hidden(w.detail));
  CHECK(std::string(lv_label_get_text(w.overlay_title)) == "Basil");
  CHECK_FALSE(lv_obj_is_hidden(w.overlay_sparkline));  // the history came along too
  CHECK(differing(render_at(display, app, 400 + kPeriodMs), light) == 0);

  REQUIRE(app.set_theme(ThemeId::Dark));
  CHECK(ui::theme::current().id == ThemeId::Dark);
  CHECK(differing(render_at(display, app, 400 + 2 * kPeriodMs), dark) == 0);
  // And the same theme again is no rebuild at all.
  const ui::Screen* before = &app.screen();
  CHECK(app.set_theme(ThemeId::Dark));
  CHECK(&app.screen() == before);
}

TEST_CASE("theme: across a switch nothing stays admitted, nothing is pushed, nothing dangles") {
  const DarkAfter restore;
  const Scenario s = plant_rows();
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  ui::NoBusLock lock;
  ui::PresentTable table(lock);
  App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory, nullptr,
          &table);
  app.set_layer(Layer::Soil);
  app.screen().set_frames_deferred(true);
  Counting presenter;
  ui::FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  auto admitted = [&table] {
    std::size_t n = 0;
    for (std::size_t i = 0; i < table.slots(); ++i) n += table.published(i) ? 1U : 0U;
    return n;
  };
  std::uint32_t t = 0;
  auto run = [&](std::uint32_t ms) {
    for (const std::uint32_t end = t + ms; t < end; t += 16) {
      display.set_time_ms(t);
      display.run_timers();
      app.screen().show_due_frames(presenter);
      player.tick(t);
    }
  };
  run(2000);
  // Positive control: pieces were admitted and pushed before the switch.
  REQUIRE(admitted() > 0);
  REQUIRE(presenter.pushes > 0);
  const std::size_t callbacks = lv_display_get_event_count(display.display());
  const std::size_t timers = timer_count();

  // Between the old Screen's teardown and the new one's construction (where the panel's presenter
  // task could run): nothing is admitted and the player pushes nothing. (The new Screen's
  // reserve() clears the table too, so this is the only place the teardown's own revocation can
  // be seen.) What this sees is the table after the whole teardown, not the order inside it, nor
  // which of the Screen's revocations emptied it; there are two:
  //   - deleting a visible tree invalidates its area, and the Screen's invalidation hook revokes
  //     every piece there (on_invalidate()), before any of its memory is freed;
  //   - the pulse layer revokes every piece itself, when its objects go and in its destructor.
  // With the tree visible the first alone empties the table: this case passes with the pulse
  // layer's two revocations deleted. So the second subcase turns the display's invalidation off
  // for the teardown (as for a tree LVGL does not invalidate: hidden, or not on a shown screen),
  // and there only the pulse layer's own revocations can empty it. Neither tests the device's
  // step 1 (apply_theme_() revokes before anything else): App::set_theme() is the Screen's half
  // of the switch only; the device's sequence is tested in components/hearthmap/tests/test_cpp.py
  // (test_theme_switch_steps_with_a_presenter_and_worker_thread).
  bool quiet = false;
  SUBCASE("the tree is visible: its deletion invalidates") {}
  SUBCASE("no invalidation at the deletion: the pulse layer's own revocations") {
    quiet = true;
  }
  const std::uint32_t pushes = presenter.pushes;
  bool probed = false;
  if (quiet) lv_display_enable_invalidation(display.display(), false);
  REQUIRE(app.set_theme(ThemeId::Light, [&] {
    probed = true;
    CHECK(ui::theme::live_screens() == 0);
    CHECK(admitted() == 0);
    for (int i = 0; i < 10; ++i) player.tick(t + static_cast<std::uint32_t>(i) * 16U);
    CHECK(presenter.pushes == pushes);
    if (quiet) lv_display_enable_invalidation(display.display(), true);  // for the new Screen
  }));
  CHECK(probed);
  // And after it, until the new Screen admits its own pieces.
  CHECK(admitted() == 0);
  for (int i = 0; i < 10; ++i) player.tick(t + static_cast<std::uint32_t>(i) * 16U);
  CHECK(presenter.pushes == pushes);
  // The old Screen's display callbacks and timers are gone (only the new one's are there).
  CHECK(lv_display_get_event_count(display.display()) == callbacks);
  CHECK(timer_count() == timers);

  // The new Screen admits and pushes again, its own frames.
  app.screen().set_frames_deferred(true);
  run(2000);
  CHECK(admitted() > 0);
  CHECK(presenter.pushes > pushes);
  CHECK(app.screen().verify_pulse_frames());
}
