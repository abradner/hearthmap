#include <doctest/doctest.h>

#include <fstream>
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

TEST_CASE("end to end: a tap on a plant opens its overlay; the scrim closes it") {
  const std::string dir = std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/";
  const Config config = *JsonConfigSource(slurp(dir + "config.json")).load().config;
  const ReadingsFixture fx = *parse_readings(slurp(dir + "readings/thirsty-many.json")).fixture;
  HeadlessDisplay display(1280, 800);
  App app(display.screen(), config, fx.readings, fx.now, 0, nullptr);
  CHECK(app.ui_state().active_layer == Layer::Temperature);
  CHECK(app.view_model().hud.items.size() == 4);
  CHECK(app.view_model().hud.overflow == 2);

  display.tap(580, 119);  // basil
  CHECK(app.process_events() == 1);
  REQUIRE(app.ui_state().overlay_pin.has_value());
  CHECK(*app.ui_state().overlay_pin == "plant_basil");
  CHECK_FALSE(lv_obj_is_hidden(app.screen().widgets().scrim));

  display.tap(100, 700);  // the scrim
  CHECK(app.process_events() == 1);
  CHECK_FALSE(app.ui_state().overlay_pin.has_value());
  CHECK(lv_obj_is_hidden(app.screen().widgets().scrim));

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
    const HistoryView& h = app.view_model().overlay_history;
    CHECK(h.available);
    CHECK(h.samples == 10);
    CHECK(h.columns.size() == ui::Screen::sparkline_columns());
    CHECK(h.columns.back() == moisture_permille(encode_moisture(29.0 / 55.0)));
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
  CHECK_FALSE(app2.view_model().overlay_history.available);
  CHECK(lv_obj_is_hidden(app2.screen().widgets().overlay_sparkline));
}
