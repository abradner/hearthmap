#include <doctest/doctest.h>

#include <fstream>
#include <optional>
#include <sstream>
#include <string>

#include "app.h"
#include "headless.h"
#include "json_config.h"

using namespace hearthmap;
using namespace hearthmap::host;

namespace {

std::string slurp(const std::string& path) {
  std::ifstream in(path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace

TEST_CASE("end to end: a tap on a plant opens its detail in the sidebar; the map stays live") {
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  const Config config = *JsonConfigSource(slurp(dir + "config.json")).load().config;
  const ReadingsFixture fx = *parse_readings(slurp(dir + "readings/thirsty-many.json")).fixture;
  HeadlessDisplay display(1280, 800);
  App app(display.screen(), config, fx.readings, fx.now, 0, nullptr);
  CHECK(app.ui_state().active_layer == Layer::Temperature);
  CHECK(app.view_model().hud.items.size() == 4);
  CHECK(app.view_model().hud.overflow == 2);

  const ui::ScreenWidgets& w = app.screen().widgets();
  CHECK(detail_placement(config) == DetailPlacement::Sidebar);
  display.tap(580, 119);  // basil
  CHECK(app.process_events() == 1);
  REQUIRE(app.ui_state().selected_pin.has_value());
  CHECK(*app.ui_state().selected_pin == "plant_basil");
  CHECK_FALSE(lv_obj_is_hidden(w.detail));
  CHECK(lv_obj_is_hidden(w.hud_card[0]));  // the sidebar is in the thirsty list's place
  CHECK(std::string(lv_label_get_text(w.overlay_title)) == "Basil");
  CHECK(std::string(lv_label_get_text(w.detail_count)) == "6");  // 4 listed and 2 more

  display.tap(220, 292);  // the living room's climate pin: the detail switches in place
  CHECK(app.process_events() == 1);
  CHECK(app.ui_state().selected_pin == std::optional<std::string>("clim_living"));
  CHECK_FALSE(lv_obj_is_hidden(w.detail));
  CHECK(std::string(lv_label_get_text(w.overlay_title)) == "Living room");

  display.tap(150, 700);  // a room with no pin near: closes
  CHECK(app.process_events() == 1);
  CHECK_FALSE(app.ui_state().selected_pin.has_value());
  CHECK(lv_obj_is_hidden(w.detail));
  CHECK_FALSE(lv_obj_is_hidden(w.hud_card[0]));

  display.tap(580, 119);  // basil again, then the back pill
  CHECK(app.process_events() == 1);
  lv_area_t back;
  lv_obj_get_coords(w.detail_close, &back);
  display.tap((back.x1 + back.x2) / 2, (back.y1 + back.y2) / 2);
  CHECK(app.process_events() == 1);
  CHECK_FALSE(app.ui_state().selected_pin.has_value());
  CHECK(lv_obj_is_hidden(w.detail));

  app.set_layer(Layer::Soil);
  CHECK(app.view_model().active_layer == Layer::Soil);
  CHECK(app.heat_image_bytes() == 864U * 720U * 2U);

  // No events: nothing to do.
  CHECK(app.process_events() == 0);
}

TEST_CASE("a fixture's history reaches the overlay's sparkline through core's seeding") {
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  const Config config = *JsonConfigSource(slurp(dir + "config.json")).load().config;
  ReadingsFixture fx = *parse_readings(slurp(dir + "readings/all-ok.json")).fixture;
  // Ten buckets ending at the one just completed; basil is calibrated 0..55.
  std::vector<std::optional<double>> basil;
  for (int k = 0; k < 10; ++k) basil.emplace_back(20.0 + k);
  fx.history["sensor.example_basil_moisture"] = basil;
  {
    HeadlessDisplay display(1280, 800);
    App app(display.screen(), config, fx.readings, fx.now, 0, nullptr);
    app.seed_history(fx.history);
    display.tap(580, 119);  // basil
    CHECK(app.process_events() == 1);
    REQUIRE(app.view_model().overlay.has_value());
    const HistoryView& h = app.view_model().overlay_history[0];
    CHECK(h.available);
    CHECK(h.samples == 10);
    CHECK(h.columns.size() == app.screen().history_columns());
    CHECK(h.columns.size() == 312U);                       // the sidebar's plot
    CHECK(h.latest == encode_moisture(29.0 / 55.0) * 10);  // hundredths of a percent
    // 312 columns over 336 buckets: the last column spans the last two buckets (334 and 335),
    // so it is their mean, exactly (a reducer that kept only the latest would read 29's).
    REQUIRE(h.columns.size() == 312U);
    const int b28 = encode_moisture(28.0 / 55.0) * 10;
    const int b29 = encode_moisture(29.0 / 55.0) * 10;
    REQUIRE(b28 != b29);
    CHECK(h.columns.back() == (b28 + b29 + 1) / 2);
    CHECK_FALSE(lv_obj_is_hidden(app.screen().widgets().overlay_sparkline));
  }

  // One value is not a sparkline.
  ReadingsFixture one = fx;
  one.history["sensor.example_basil_moisture"] = {std::optional<double>(30.0)};
  HeadlessDisplay display2(1280, 800);
  App app2(display2.screen(), config, one.readings, one.now, 0, nullptr);
  app2.seed_history(one.history);
  display2.tap(580, 119);
  app2.process_events();
  REQUIRE(app2.view_model().overlay.has_value());
  CHECK_FALSE(app2.view_model().overlay_history[0].available);
  CHECK(lv_obj_is_hidden(app2.screen().widgets().overlay_sparkline));
}

TEST_CASE("seeding history redraws the heat image: under the plateau rule it follows history") {
  // D-086: the soil layer's samples come from the soil rule, which reads history, so a seed must
  // redraw the image even though the layer shown has not changed.
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  Config config = *JsonConfigSource(slurp(dir + "config.json")).load().config;
  config.soil.rule = SoilRule::Plateau;
  config.default_layer = Layer::Soil;
  const ReadingsFixture fx =
      *parse_readings(slurp(dir + "readings/plateau-afternoon.json")).fixture;
  REQUIRE_FALSE(fx.history.empty());
  auto pixels = [](const App& app) {
    return std::vector<Rgb565>(app.heat_pixels().begin(), app.heat_pixels().end());
  };
  HeadlessDisplay d1(1280, 800);
  App seeded(d1.screen(), config, fx.readings, fx.now, 0, nullptr);
  const std::vector<Rgb565> live_only = pixels(seeded);
  seeded.seed_history(fx.history);
  // The reference: the same seed, then the image redrawn by a layer change away and back.
  HeadlessDisplay d2(1280, 800);
  App redrawn(d2.screen(), config, fx.readings, fx.now, 0, nullptr);
  redrawn.seed_history(fx.history);
  redrawn.set_layer(Layer::Temperature);
  redrawn.set_layer(Layer::Soil);
  REQUIRE(pixels(redrawn) != live_only);  // positive control: the seed changes the soil colour
  CHECK(pixels(seeded) == pixels(redrawn));
}

TEST_CASE("the host samples history once per minute of its clock, as the panel does") {
  // The panel observes once a minute however often it redraws; extra refreshes at the same
  // time (taps, tab changes) must not weight a reading again.
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  const Config config = *JsonConfigSource(slurp(dir + "config.json")).load().config;
  const ReadingsFixture fx = *parse_readings(slurp(dir + "readings/all-ok.json")).fixture;
  std::size_t basil = config.pins.size();
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    if (config.pins[i].id == "plant_basil") basil = i;
  }
  REQUIRE(basil < config.pins.size());
  HeadlessDisplay display(1280, 800);
  App app(display.screen(), config, fx.readings, fx.now, 0, nullptr);  // observes 30 (of 0..55)
  app.refresh();
  app.set_layer(Layer::Soil);  // two more refreshes at the same time: no new observations
  Readings wetter = fx.readings;
  wetter.by_entity["sensor.example_basil_moisture"].value = 40;
  app.set_readings(wetter, fx.now + 60);  // the next minute, same bucket: observed once more
  const HistoryRing* ring = app.history().find(basil, Role::Moisture);
  REQUIRE(ring != nullptr);
  CHECK(ring->code_at(0) == encode_moisture(35.0 / 55.0));  // (30 + 40) / 2, not (30*3 + 40) / 4
}
