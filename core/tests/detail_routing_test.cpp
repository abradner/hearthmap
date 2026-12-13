// The detail's placement and tap routing (config.h detail_placement(), view_model.h
// route_touch(); docs/decisions.md D-013 as amended by D-083). Every branch of the routing:
// three states (nothing open, open as a sidebar, open as a takeover) times five targets, then
// the sequences a person actually taps through, routed and applied.
#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/view_model.h"

using namespace hearthmap;

namespace {

// Map area 100..900 x 0..800 on a 1280 x 800 canvas: 380 px right of it, room for the sidebar.
// Two rooms side by side; pins a and b in the left one, c in the right one.
Config routing_config() {
  Config c;
  c.canvas.map_area = CanvasRect{100, 0, 800, 800};
  c.rooms = {
      Room{"left", "Left", {{0, 0}, {0.5, 0}, {0.5, 1}, {0, 1}}, false},
      Room{"right", "Right", {{0.5, 0}, {1, 0}, {1, 1}, {0.5, 1}}, false},
  };
  auto add = [&](const char* id, MapPoint pos, const char* room) {
    Pin p;
    p.id = id;
    p.kind = PinKind::Temperature;
    p.name = id;
    p.position = pos;
    p.room_id = room;
    p.entities = {{Role::Temperature, std::string("sensor.example_") + id}};
    c.pins.push_back(p);
  };
  add("a", {0.25, 0.5}, "left");    // canvas (300, 400)
  add("b", {0.30, 0.5}, "left");    // canvas (340, 400)
  add("c", {0.75, 0.25}, "right");  // canvas (700, 200)
  return c;
}

CanvasPoint at(const Config& c, std::size_t pin) {
  return to_canvas(c.canvas.map_area, c.pins[pin].position);
}

bool has_error_at(const std::vector<ConfigIssue>& issues, const std::string& path) {
  for (const ConfigIssue& i : issues) {
    if (i.severity == IssueSeverity::Error && i.path == path) return true;
  }
  return false;
}

std::string error_at(const std::vector<ConfigIssue>& issues, const std::string& path) {
  for (const ConfigIssue& i : issues) {
    if (i.severity == IssueSeverity::Error && i.path == path) return i.message;
  }
  return {};
}

// One touch routed for (placement, open) and, when it sends an event, applied.
UiState touch(const Config& c, DetailPlacement placement, const UiState& s, const Touch& t) {
  const std::optional<UiEvent> e = route_touch(placement, s.selected_pin.has_value(), t);
  return e ? apply(c, s, *e) : s;
}

}  // namespace

// --- placement -------------------------------------------------------------------------------

TEST_CASE("placement: auto is the sidebar exactly when 360 px lie right of the map area") {
  Config c = routing_config();
  CHECK(c.detail.presentation == DetailPresentation::Auto);  // the default
  // 1280 - 900 = 380: fits.
  CHECK(sidebar_fits(c.canvas));
  CHECK(detail_placement(c) == DetailPlacement::Sidebar);
  // The example's area ends at 904: 376 left.
  c.canvas.map_area = CanvasRect{40, 76, 864, 720};
  CHECK(detail_placement(c) == DetailPlacement::Sidebar);
  // The UI spec's map region (the editor's default for a new project) ends at 920: 360 left,
  // the boundary, still fits.
  c.canvas.map_area = CanvasRect{0, 64, 920, 736};
  CHECK(sidebar_fits(c.canvas));
  CHECK(detail_placement(c) == DetailPlacement::Sidebar);
  // One pixel more and it does not.
  c.canvas.map_area.width = 921;
  CHECK_FALSE(sidebar_fits(c.canvas));
  CHECK(detail_placement(c) == DetailPlacement::Takeover);
  // The default map area (the whole canvas) leaves no column at all.
  c.canvas.map_area = CanvasRect{0, 0, 1280, 800};
  CHECK(detail_placement(c) == DetailPlacement::Takeover);
  // A small canvas, a portrait one: takeover.
  Config small;
  small.canvas = Canvas{480, 320, Orientation::Landscape, CanvasRect{0, 0, 200, 320}, 0};
  CHECK(detail_placement(small) == DetailPlacement::Takeover);  // 280 left
  Config tall;
  tall.canvas = Canvas{800, 1280, Orientation::Portrait, CanvasRect{0, 0, 800, 1000}, 0};
  CHECK(detail_placement(tall) == DetailPlacement::Takeover);
}

TEST_CASE("placement: sidebar and takeover are taken as configured") {
  Config c = routing_config();
  c.detail.presentation = DetailPresentation::Takeover;
  CHECK(detail_placement(c) == DetailPlacement::Takeover);  // even where a sidebar fits
  c.detail.presentation = DetailPresentation::Sidebar;
  CHECK(detail_placement(c) == DetailPlacement::Sidebar);
}

TEST_CASE("placement: a canvas too short for the sidebar is a takeover and refuses it") {
  Config c = routing_config();  // 1280 wide, 380 px right of the map area
  c.canvas.height = kDetailSidebarMinHeight;
  CHECK(sidebar_fits(c.canvas));
  CHECK(detail_placement(c) == DetailPlacement::Sidebar);
  c.canvas.height = kDetailSidebarMinHeight - 1;
  CHECK_FALSE(sidebar_fits(c.canvas));
  CHECK(detail_placement(c) == DetailPlacement::Takeover);  // auto falls back
  c.detail.presentation = DetailPresentation::Sidebar;
  CHECK(has_error_at(validate(c), "/detail/presentation"));  // explicit sidebar is refused
  // The message names what failed: the height (the column is wide enough).
  const std::string why = error_at(validate(c), "/detail/presentation");
  CHECK(why.find("692 px tall") != std::string::npos);
  CHECK(why.find("360 px column") == std::string::npos);
  c.detail.presentation = DetailPresentation::Takeover;
  CHECK_FALSE(has_error_at(validate(c), "/detail/presentation"));
}

TEST_CASE("placement: sidebar_fits does not overflow on extreme map areas") {
  Canvas cv;
  cv.width = 4096;
  cv.map_area = CanvasRect{2147483000, 0, 2147483000, 10};  // refused by validate(), not UB here
  CHECK_FALSE(sidebar_fits(cv));
  cv.map_area = CanvasRect{-2147483000, 0, 10, 10};
  CHECK(sidebar_fits(cv));
}

TEST_CASE("validate: a sidebar that does not fit is an error; auto and takeover never are") {
  Config c = routing_config();
  c.canvas.map_area.width = 821;  // 359 px left
  c.detail.presentation = DetailPresentation::Sidebar;
  CHECK(has_error_at(validate(c), "/detail/presentation"));
  // Too narrow: the message names the column, and the height rule beside it.
  const std::string why = error_at(validate(c), "/detail/presentation");
  CHECK(why.find("360 px column") != std::string::npos);
  CHECK(why.find("692 px tall") != std::string::npos);
  c.detail.presentation = DetailPresentation::Auto;
  CHECK_FALSE(has_error_at(validate(c), "/detail/presentation"));
  c.detail.presentation = DetailPresentation::Takeover;
  CHECK_FALSE(has_error_at(validate(c), "/detail/presentation"));
  // Positive control: the same config with room for it.
  c.canvas.map_area.width = 820;
  c.detail.presentation = DetailPresentation::Sidebar;
  CHECK_FALSE(has_error_at(validate(c), "/detail/presentation"));
  for (const ConfigIssue& i : validate(c)) CHECK(i.severity == IssueSeverity::Warning);
  // A value no enumerator names (a source's bug, or memory): refused, never read as auto.
  c.detail.presentation = static_cast<DetailPresentation>(7);
  CHECK(has_error_at(validate(c), "/detail/presentation"));
}

// --- route_touch, every branch -----------------------------------------------------------------

TEST_CASE("route_touch: nothing open, either placement") {
  for (DetailPlacement p : {DetailPlacement::Sidebar, DetailPlacement::Takeover}) {
    CAPTURE(static_cast<int>(p));
    const auto map = route_touch(p, false, Touch::map({300, 400}));
    REQUIRE(map);
    CHECK(map->type == UiEvent::Type::TapMap);
    CHECK(map->point.x == 300);
    CHECK(map->point.y == 400);
    const auto tab = route_touch(p, false, Touch::layer_tab(Layer::Soil));
    REQUIRE(tab);
    CHECK(tab->type == UiEvent::Type::SelectLayer);
    CHECK(tab->layer == Layer::Soil);
    const auto row = route_touch(p, false, Touch::hud_row("c"));
    REQUIRE(row);
    CHECK(row->type == UiEvent::Type::TapHudItem);
    CHECK(row->pin_id == "c");
    CHECK_FALSE(route_touch(p, false, Touch::detail_close()));  // not on screen
    CHECK_FALSE(route_touch(p, false, Touch::detail_body()));
  }
}

TEST_CASE("route_touch: open as a sidebar is not modal") {
  const DetailPlacement p = DetailPlacement::Sidebar;
  const auto map = route_touch(p, true, Touch::map({700, 200}));
  REQUIRE(map);
  CHECK(map->type == UiEvent::Type::TapMap);
  CHECK(map->point.x == 700);
  const auto tab = route_touch(p, true, Touch::layer_tab(Layer::Humidity));
  REQUIRE(tab);
  CHECK(tab->type == UiEvent::Type::SelectLayer);
  const auto row = route_touch(p, true, Touch::hud_row("b"));
  REQUIRE(row);
  CHECK(row->type == UiEvent::Type::TapHudItem);
  CHECK(row->pin_id == "b");
  const auto close = route_touch(p, true, Touch::detail_close());
  REQUIRE(close);
  CHECK(close->type == UiEvent::Type::CloseDetail);
  CHECK_FALSE(route_touch(p, true, Touch::detail_body()));
}

TEST_CASE("route_touch: open as a takeover is modal; only its close control answers") {
  const DetailPlacement p = DetailPlacement::Takeover;
  CHECK_FALSE(route_touch(p, true, Touch::map({700, 200})));
  CHECK_FALSE(route_touch(p, true, Touch::layer_tab(Layer::Humidity)));
  CHECK_FALSE(route_touch(p, true, Touch::hud_row("b")));
  CHECK_FALSE(route_touch(p, true, Touch::detail_body()));
  const auto close = route_touch(p, true, Touch::detail_close());
  REQUIRE(close);
  CHECK(close->type == UiEvent::Type::CloseDetail);
}

// --- what a person taps through, routed and applied ------------------------------------------

TEST_CASE(
    "sidebar: another pin switches in place, the same pin closes, a room or empty map closes") {
  const Config c = routing_config();
  const DetailPlacement p = DetailPlacement::Sidebar;
  UiState s = initial_ui_state(c);
  s = touch(c, p, s, Touch::map(at(c, 0)));
  CHECK(s.selected_pin == "a");
  s = touch(c, p, s, Touch::map(at(c, 2)));  // another pin: the detail switches, stays open
  CHECK(s.selected_pin == "c");
  s = touch(c, p, s, Touch::map(at(c, 2)));  // the selected pin: closes
  CHECK_FALSE(s.selected_pin);
  s = touch(c, p, s, Touch::map(at(c, 1)));
  CHECK(s.selected_pin == "b");
  s = touch(c, p, s, Touch::map({150, 700}));  // a room, no pin near
  CHECK_FALSE(s.selected_pin);
  s = touch(c, p, s, Touch::map(at(c, 0)));
  Config sparse = c;
  sparse.rooms.resize(1);  // the right half is empty map
  s = touch(sparse, p, s, Touch::map({800, 700}));
  CHECK_FALSE(s.selected_pin);
}

TEST_CASE("sidebar: a HUD row selects; a layer tab keeps the selection; the back pill closes") {
  const Config c = routing_config();
  const DetailPlacement p = DetailPlacement::Sidebar;
  UiState s = initial_ui_state(c);
  s = touch(c, p, s, Touch::hud_row("c"));
  CHECK(s.selected_pin == "c");
  s = touch(c, p, s, Touch::layer_tab(Layer::Soil));
  CHECK(s.active_layer == Layer::Soil);
  CHECK(s.selected_pin == "c");
  s = touch(c, p, s, Touch::detail_body());  // the panel itself: nothing
  CHECK(s.selected_pin == "c");
  s = touch(c, p, s, Touch::detail_close());
  CHECK_FALSE(s.selected_pin);
  CHECK(s.active_layer == Layer::Soil);
}

TEST_CASE("takeover: nothing but its close control leaves it") {
  const Config c = routing_config();
  const DetailPlacement p = DetailPlacement::Takeover;
  UiState s = touch(c, p, initial_ui_state(c), Touch::map(at(c, 0)));
  REQUIRE(s.selected_pin == "a");
  for (const Touch& t :
       {Touch::map(at(c, 2)), Touch::map(at(c, 0)), Touch::map({150, 700}),
        Touch::layer_tab(Layer::Soil), Touch::hud_row("c"), Touch::detail_body()}) {
    s = touch(c, p, s, t);
    CHECK(s.selected_pin == "a");
    CHECK(s.active_layer == Layer::Temperature);
  }
  s = touch(c, p, s, Touch::detail_close());
  CHECK_FALSE(s.selected_pin);
  // Closed, the map answers again.
  s = touch(c, p, s, Touch::map(at(c, 2)));
  CHECK(s.selected_pin == "c");
}
