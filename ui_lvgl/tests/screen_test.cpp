#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "fixtures.h"
#include "headless.h"
#include "hearthmap/ui/fonts.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/heat_image.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/screen.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker.h"
#include "hearthmap/ui/worker_thread.h"
#include "src/core/lv_refr_private.h"        // lv_refr_get_top_obj(), for the cover test
#include "src/display/lv_display_private.h"  // invalidated areas, for the fallback test

using namespace hearthmap;
using namespace hearthmap::ui;

#if defined(__GNUC__)
#pragma GCC diagnostic push
// lv_image_header_t is a set of bit-fields; GCC's -Wconversion flags every write to them.
#pragma GCC diagnostic ignored "-Wconversion"
#endif

namespace {

struct RecordingSink : EventSink {
  std::vector<UiEvent> events;
  void on_ui_event(const UiEvent& e) override { events.push_back(e); }
};

struct OnePhoto : ImageProvider {
  std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(8 * 8 * 2, 0x55);
  lv_image_dsc_t dsc{};
  OnePhoto() {
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc.header.w = 8;
    dsc.header.h = 8;
    dsc.header.stride = 16;
    dsc.data_size = 128;
    dsc.data = pixels.data();
  }
  const lv_image_dsc_t* plant_photo(std::string_view id) const override {
    return id == "fern" ? &dsc : nullptr;
  }
};

std::string text(lv_obj_t* label) {
  return std::string(lv_label_get_text(label));
}
bool hidden(lv_obj_t* o) {
  return lv_obj_is_hidden(o);
}
bool hidden_or_ancestor(lv_obj_t* o) {
  for (; o != nullptr; o = lv_obj_get_parent(o)) {
    if (hidden(o)) return true;
  }
  return false;
}
/// Images under `o` showing an RGB565 picture at a size other than its own: the panel cannot
/// scale or rotate RGB565 (no RGB565A8, AGENTS.md §6.1, D-039), so such an image draws nothing.
int rgb565_needing_transform(lv_obj_t* o) {
  if (hidden(o)) return 0;
  int n = 0;
  if (lv_obj_check_type(o, &lv_image_class)) {
    const void* src = lv_image_get_src(o);
    if (src != nullptr && lv_image_src_get_type(src) == LV_IMAGE_SRC_VARIABLE) {
      const auto* dsc = static_cast<const lv_image_dsc_t*>(src);
      lv_obj_update_layout(o);
      n += dsc->header.cf == LV_COLOR_FORMAT_RGB565 &&
           (static_cast<std::int32_t>(dsc->header.w) != lv_obj_get_width(o) ||
            static_cast<std::int32_t>(dsc->header.h) != lv_obj_get_height(o)) &&
           lv_image_get_inner_align(o) != LV_IMAGE_ALIGN_CENTER;
    }
  }
  const std::uint32_t count = lv_obj_get_child_count(o);
  for (std::uint32_t i = 0; i < count; ++i) {
    n += rgb565_needing_transform(lv_obj_get_child(o, static_cast<std::int32_t>(i)));
  }
  return n;
}
std::uint32_t text_rgb(lv_obj_t* l) {
  return lv_color_to_u32(lv_obj_get_style_text_color(l, LV_PART_MAIN)) & 0xFFFFFFU;
}
std::uint32_t bg_rgb(lv_obj_t* o) {
  return lv_color_to_u32(lv_obj_get_style_bg_color(o, LV_PART_MAIN)) & 0xFFFFFFU;
}

/// Lets pins `pins` of `c` pulse on the temperature layer, as a test view model that puts them at
/// danger there assumes: the Screen cuts each layer's ring tiles by the pins whose bindings feed
/// it (D-085), as build_view_model() decides on_active_layer. A pin whose kind cannot feed
/// temperature (a plant) becomes a temperature pin; the others gain a temperature binding.
void feeds_temperature(Config& c, std::initializer_list<std::size_t> pins) {
  for (std::size_t i : pins) {
    Pin& p = c.pins[i];
    const std::string entity = "sensor.example_" + p.id + "_t";
    if (p.kind == PinKind::Plant || p.kind == PinKind::Soil) {
      p.kind = PinKind::Temperature;
      p.entities = {{Role::Temperature, entity}};
      p.calibration.reset();
      p.photo.reset();
    } else {
      bool fed = false;
      for (const EntityBinding& b : p.entities) fed = fed || b.role == Role::Temperature;
      if (!fed) p.entities.push_back({Role::Temperature, entity});
    }
  }
}

// Everything a test needs: display, config, sink, photos, heat buffer and a Screen.
struct Rig {
  host::HeadlessDisplay display{1280, 800};
  Config config = test::small_config();
  RecordingSink sink;
  OnePhoto photos;
  HeatRasterizer raster{config};
  std::vector<Rgb565> heat = std::vector<Rgb565>(raster.pixel_count(), 0);
  lv_image_dsc_t heat_dsc{};
  std::unique_ptr<Screen> screen;
  HeaderText header{"09:00", "House 21.4\xC2\xB0   52% RH"};

  std::size_t pulse_memory = 0;
  std::uint32_t pulse_min_divisor = 1;
  Worker* worker = nullptr;
  std::uint32_t (*micros)() = nullptr;
  PresentTable* table = nullptr;

  Rig() { init(); }
  explicit Rig(Config c) : config(std::move(c)) { init(); }
  Rig(Config c, std::size_t memory, std::uint32_t min_divisor, Worker* w = nullptr,
      PresentTable* t = nullptr)
      : config(std::move(c)),
        pulse_memory(memory),
        pulse_min_divisor(min_divisor),
        worker(w),
        table(t) {
    init();
  }
  void init() {
    heat_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    heat_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    heat_dsc.header.w = static_cast<std::uint32_t>(raster.width());
    heat_dsc.header.h = static_cast<std::uint32_t>(raster.height());
    heat_dsc.header.stride = static_cast<std::uint32_t>(raster.width() * 2);
    heat_dsc.data_size = static_cast<std::uint32_t>(heat.size() * 2);
    heat_dsc.data = reinterpret_cast<const std::uint8_t*>(heat.data());
    ScreenDeps deps;
    deps.fonts = builtin_fonts();
    deps.sink = &sink;
    deps.photos = &photos;
    deps.pulse_memory_bytes = pulse_memory;
    deps.pulse_min_divisor = pulse_min_divisor;
    deps.worker = worker;
    deps.micros = micros;
    deps.present_table = table;
    screen = std::make_unique<Screen>(display.screen(), config, &heat_dsc, deps);
  }
  const ScreenWidgets& w() const { return screen->widgets(); }
  /// A different heat image in the same buffer, then the embedder's invalidate_heat(): every
  /// sprite's background really changes (an unchanged one keeps its frames, D-071).
  void new_heat() {
    for (Rgb565& p : heat) p = static_cast<Rgb565>(p ^ 0x0821U);
    screen->invalidate_heat();
  }
  void show(const ViewModel& vm, Timestamp now = 1000) {
    screen->update(vm, header, now);
    while (screen->prepare_step()) {
    }
  }
};

}  // namespace

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

TEST_CASE("the tree has one widget per room and pin, and the HUD pool is the config's cap") {
  Rig rig;
  rig.show(test::temperature_vm(rig.config));
  const auto& w = rig.w();
  CHECK(w.room_pulse.size() == 3);
  CHECK(w.room_label.size() == 3);
  CHECK(text(w.room_label[0]) == "West");
  CHECK(w.pin.size() == 5);
  CHECK(w.hud_card.size() == 2);
  CHECK(w.tabs.size() == 4);
  CHECK(text(w.clock) == "09:00");
  // Plain pins have a value label and no ring; plant and soil pins the reverse.
  CHECK(w.pin_value[0] != nullptr);
  CHECK(w.pin_ring[0] == nullptr);
  CHECK(w.pin_value[1] == nullptr);
  CHECK(w.pin_ring[1] != nullptr);
  CHECK(w.pin_ring[4] != nullptr);
}

TEST_CASE("plain pins show the active value, no data when stale, and dim off-layer") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  CHECK(text(w.pin_value[0]) == "22.6\xC2\xB0");
  CHECK(text_rgb(w.pin_value[0]) == theme::current().text_primary);
  CHECK(lv_obj_get_style_opa(w.pin[0], LV_PART_MAIN) == LV_OPA_COVER);
  // The humidity pin does not feed the temperature layer: dimmed, no text.
  CHECK(text(w.pin_value[3]).empty());
  CHECK(hidden(w.pin_value[3]));  // no empty backing pill
  CHECK_FALSE(hidden(w.pin_value[0]));
  CHECK(lv_obj_get_style_opa(lv_obj_get_child(w.pin[3], 0), LV_PART_MAIN) == LV_OPA_40);  // the dot

  vm.pins[0].active_value.reset();
  vm.pins[0].active_severity = Severity::Stale;
  vm.pins[0].primary = test::stale(Role::Temperature, Freshness::TooOld);
  rig.show(vm);
  CHECK(text(w.pin_value[0]) == "no data");
  CHECK(text_rgb(w.pin_value[0]) == theme::current().stale);
}

TEST_CASE("a warn value is coloured and badged; danger on the active layer pulses") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 28.0;
  vm.pins[0].active_severity = Severity::Warn;
  rig.show(vm);
  const auto& w = rig.w();
  CHECK(text_rgb(w.pin_value[0]) == theme::current().warn);
  CHECK_FALSE(hidden(w.pin_badge[0]));
  CHECK(bg_rgb(w.pin_badge[0]) == theme::current().warn);
  CHECK(hidden(w.pin_pulse[0]));
  // The dry fern is danger but off the temperature layer: badge yes, pulse no.
  CHECK_FALSE(hidden(w.pin_badge[1]));
  CHECK(bg_rgb(w.pin_badge[1]) == theme::current().danger);
  CHECK(hidden(w.pin_pulse[1]));
  // An ok pin has no badge.
  CHECK(hidden(w.pin_badge[4]));

  vm.pins[0].active_severity = Severity::Danger;
  vm.pins[0].active_value = 33.0;
  rig.show(vm);
  CHECK_FALSE(hidden(w.pin_pulse[0]));
  CHECK(bg_rgb(w.pin_badge[0]) == theme::current().danger);
}

TEST_CASE("plant rings show moisture in the status colour; stale plants lose the arc") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  CHECK(lv_arc_get_value(w.pin_ring[1]) == 50);  // thirst 0.95 -> 5%
  CHECK(lv_arc_get_value(w.pin_ring[2]) == 200);
  CHECK((lv_color_to_u32(lv_obj_get_style_arc_color(w.pin_ring[2], LV_PART_INDICATOR)) &
         0xFFFFFFU) == theme::current().warn);
  CHECK(lv_obj_get_style_arc_opa(w.pin_ring[2], LV_PART_INDICATOR) == LV_OPA_COVER);

  vm.pins[2].primary = test::stale(Role::Moisture, Freshness::Unavailable);
  vm.pins[2].active_severity = Severity::Stale;
  rig.show(vm);
  CHECK(lv_obj_get_style_arc_opa(w.pin_ring[2], LV_PART_INDICATOR) == LV_OPA_TRANSP);
  CHECK(hidden(w.pin_badge[2]));
}

TEST_CASE("plant photos come from the provider; a missing photo is the leaf") {
  Rig rig;
  rig.show(test::temperature_vm(rig.config));
  const auto& w = rig.w();
  // Disc holder -> face -> image.
  lv_obj_t* fern_face = lv_obj_get_child(lv_obj_get_child(w.pin[1], 0), 0);
  lv_obj_t* fern_img = lv_obj_get_child(fern_face, 0);
  CHECK(lv_image_get_src(fern_img) == &rig.photos.dsc);
  lv_obj_t* ivy_img = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(w.pin[2], 0), 0), 0);
  const void* leaf = lv_image_get_src(ivy_img);
  CHECK(leaf != nullptr);
  CHECK(leaf != &rig.photos.dsc);
}

TEST_CASE("rooms pulse at warn or danger and never for ok or stale") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  for (auto* p : w.room_pulse) CHECK(hidden(p));
  vm.rooms[0].pulse = Severity::Warn;
  vm.rooms[1].pulse = Severity::Danger;
  vm.rooms[2].pulse = Severity::Stale;
  rig.show(vm);
  CHECK_FALSE(hidden(w.room_pulse[0]));
  CHECK((lv_color_to_u32(lv_obj_get_style_line_color(w.room_pulse[0], LV_PART_MAIN)) & 0xFFFFFFU) ==
        theme::current().warn);
  CHECK((lv_color_to_u32(lv_obj_get_style_line_color(w.room_pulse[1], LV_PART_MAIN)) & 0xFFFFFFU) ==
        theme::current().danger);
  CHECK(hidden(w.room_pulse[2]));
  vm.rooms[0].pulse = Severity::Ok;
  rig.show(vm);
  CHECK(hidden(w.room_pulse[0]));
}

TEST_CASE("the HUD lists items in view-model order, with a count and an overflow line") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.hud.overflow = 3;
  rig.show(vm);
  const auto& w = rig.w();
  CHECK(text(w.hud_count) == "5");
  CHECK_FALSE(hidden(w.hud_count));
  CHECK(hidden(w.hud_empty));
  CHECK(text(w.hud_name[0]) == "Fern");
  CHECK(text(w.hud_room[0]) == "West");
  CHECK(text(w.hud_percent[0]) == "5%");
  CHECK(text_rgb(w.hud_percent[0]) == theme::current().danger);
  CHECK(text(w.hud_name[1]) == "Ivy");
  CHECK(text(w.hud_percent[1]) == "20%");
  CHECK(text_rgb(w.hud_percent[1]) == theme::current().warn);
  CHECK_FALSE(hidden(w.hud_more));
  CHECK(text(w.hud_more) == "+3 more");

  vm.hud.items.pop_back();
  vm.hud.overflow = 0;
  rig.show(vm);
  CHECK(text(w.hud_count) == "1");
  CHECK_FALSE(hidden(w.hud_card[0]));
  CHECK(hidden(w.hud_card[1]));
  CHECK(hidden(w.hud_more));

  vm.hud.items.clear();
  rig.show(vm);
  CHECK(hidden(w.hud_count));
  CHECK_FALSE(hidden(w.hud_empty));
  CHECK(hidden(w.hud_card[0]));
}

TEST_CASE("tabs: one pill per enabled layer, the active one filled") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  CHECK(bg_rgb(w.tabs[0]) == theme::current().text_primary);
  CHECK(bg_rgb(w.tabs[1]) == theme::current().tab_inactive);
  CHECK(text(lv_obj_get_child(w.tabs[2], 0)) == "Soil");
  vm.active_layer = Layer::Soil;
  rig.show(vm);
  CHECK(bg_rgb(w.tabs[0]) == theme::current().tab_inactive);
  CHECK(bg_rgb(w.tabs[2]) == theme::current().text_primary);
  lv_obj_t* before = w.tabs[0];
  vm.tabs = {Layer::Temperature, Layer::Soil};
  rig.show(vm);
  CHECK(w.tabs.size() == 2);
  CHECK(text(lv_obj_get_child(w.tabs[1], 0)) == "Soil");
  CHECK(bg_rgb(w.tabs[1]) == theme::current().text_primary);
  (void)before;
}

namespace {
lv_area_t coords_of(lv_obj_t* o) {
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  return a;
}
}  // namespace

TEST_CASE("the plant detail shows thirst, happy range, the three stats and seen time") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(
      test::row(test::fresh(Role::Moisture, 0.96, Severity::Danger, default_band(Layer::Soil)), "%",
                1000 - 300));
  ov.rows.push_back(test::row(test::fresh(Role::Battery, 91.0, Severity::Ok), "%", 1000));
  // Nothing selected first: the thirsty list is shown (the positive control for its hiding).
  rig.show(vm, 1000);
  REQUIRE_FALSE(hidden(rig.w().hud_card[0]));
  vm.overlay = ov;
  rig.show(vm, 1000);
  const auto& w = rig.w();
  // The fixture's map area ends at 904: the detail is the sidebar, in the HUD's place.
  CHECK_FALSE(hidden(w.detail));
  CHECK(hidden(w.hud_card[0]));
  CHECK(text(w.overlay_title) == "Fern");
  CHECK(text(w.overlay_subtitle) == "West");
  CHECK(text(w.overlay_seen) == "seen 5 min ago");
  CHECK_FALSE(hidden(w.overlay_thirst));
  CHECK(text(w.overlay_verdict) == "4%  water now");
  CHECK(text_rgb(w.overlay_verdict) == theme::current().danger);
  // The label and the verdict share the sidebar's 312 px without touching: beside a long
  // verdict the label shortens to "Moisture" (D-083).
  lv_obj_t* thirst_label = lv_obj_get_child(w.overlay_thirst, 0);
  lv_obj_update_layout(w.overlay_thirst);
  CHECK(text(thirst_label) == "Moisture");
  CHECK(coords_of(thirst_label).x2 + 8 < coords_of(w.overlay_verdict).x1);
  CHECK(text(w.overlay_happy) == "happy 40 to 90%");
  CHECK(text(w.overlay_stat_label[0]) == "Soil temp");
  CHECK(text(w.overlay_stat_value[0]) == "none");
  CHECK(text(w.overlay_stat_label[1]) == "Air humidity");
  CHECK(text(w.overlay_stat_label[2]) == "Battery");
  CHECK(text(w.overlay_stat_value[2]) == "91%");
  CHECK(text(w.overlay_stat_label[3]).empty());
  CHECK(text(w.overlay_history_title) == "Soil moisture, 7 days");

  // Time passes: only the seen time changes.
  const std::size_t before = rig.screen->writes();
  rig.show(vm, 1000 + 600);
  CHECK(text(w.overlay_seen) == "seen 15 min ago");
  CHECK(rig.screen->writes() == before + 1);  // the seen time and nothing else

  vm.overlay.reset();
  rig.show(vm);
  CHECK(hidden(w.detail));
  CHECK_FALSE(hidden(w.hud_card[0]));  // the thirsty list is back
}

TEST_CASE("re-stamped readings show no seen time; source timestamps keep it") {
  // On the panel every value is re-stamped while Home Assistant is connected (D-012), so its
  // last_updated is "now" and "seen just now" would be a claim nobody checked (D-046).
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.96, Severity::Danger, default_band(Layer::Soil)), "%", 1000));
  vm.overlay = ov;
  SourceStatus restamped;
  restamped.restamped = true;
  rig.screen->update(vm, rig.header, 1000, restamped);
  CHECK(text(rig.w().overlay_subtitle) == "West");
  CHECK(text(rig.w().overlay_seen).empty());
  // Disconnected: nothing is re-stamped, so the age is the honest "last confirmed".
  SourceStatus offline;
  offline.offline = true;
  rig.screen->update(vm, rig.header, 1000 + 300, offline);
  CHECK(text(rig.w().overlay_seen) == "seen 5 min ago");
  // Positive control: the host's default status shows the seen time too.
  rig.show(vm, 1000 + 600);
  CHECK(text(rig.w().overlay_seen) == "seen 10 min ago");
}

TEST_CASE("offline replaces the house summary in the warn colour and clears on reconnect") {
  Rig rig;
  const ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  CHECK(text(rig.w().summary) == rig.header.summary);
  CHECK(text_rgb(rig.w().summary) == theme::current().text_secondary);
  SourceStatus offline;
  offline.offline = true;
  rig.screen->update(vm, rig.header, 1000, offline);
  CHECK(text(rig.w().summary) == "Offline");
  CHECK(text_rgb(rig.w().summary) == theme::current().warn);
  // A new summary while still offline does not replace the warning.
  rig.screen->update(vm, HeaderText{"09:00", "House 30.0\xC2\xB0"}, 1000, offline);
  CHECK(text(rig.w().summary) == "Offline");
  rig.show(vm);
  CHECK(text(rig.w().summary) == rig.header.summary);
  CHECK(text_rgb(rig.w().summary) == theme::current().text_secondary);
}

TEST_CASE("a heat image behind the active layer is veiled, then revealed in bands") {
  Rig rig;
  for (auto& p : rig.heat) p = 0xF800;  // pure red
  const ViewModel vm = test::temperature_vm(rig.config);
  // Map area 864 x 720 at (40, 76): one pixel near the top of the map, one near the bottom.
  auto px_at = [&](int map_y) {
    rig.display.render();
    return rig.display.framebuffer()[static_cast<std::size_t>(76 + map_y) * 1280U + 41U + 300U];
  };
  rig.show(vm);
  CHECK(px_at(5) == 0xF800);
  SourceStatus behind;
  behind.heat_behind = true;
  rig.screen->update(vm, rig.header, 1000, behind);
  // No colour of the image shows while it is behind: the map is the background.
  const std::uint16_t bg =
      static_cast<std::uint16_t>(lv_color_to_u16(lv_color_hex(theme::current().background)));
  CHECK(px_at(5) == bg);
  CHECK(px_at(700) == bg);
  const std::size_t before = rig.screen->writes();
  rig.screen->update(vm, rig.header, 1000, behind);
  CHECK(rig.screen->writes() == before);  // unchanged status writes nothing

  // Caught up: the image comes back from the top, a strip per timer tick, not all at once.
  rig.show(vm);
  CHECK(px_at(700) == bg);
  rig.display.set_time_ms(2000);
  rig.display.run_timers();
  rig.display.set_time_ms(2040);
  rig.display.run_timers();
  CHECK(px_at(5) == 0xF800);
  CHECK(px_at(700) == bg);
  for (std::uint32_t t = 2040; t <= 3000; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
  }
  CHECK(px_at(5) == 0xF800);
  CHECK(px_at(700) == 0xF800);

  // Falling behind again mid-reveal veils everything again.
  rig.screen->update(vm, rig.header, 1000, behind);
  rig.show(vm);
  rig.display.set_time_ms(3040);
  rig.display.run_timers();
  rig.screen->update(vm, rig.header, 1000, behind);
  CHECK(px_at(5) == bg);
  CHECK(px_at(700) == bg);
}

TEST_CASE("a non-plant detail has no thirst row and lists its rows as stats") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 0;
  ov.rows.push_back(test::row(test::fresh(Role::Temperature, 21.5, Severity::Ok), "C", 900));
  ov.rows.push_back(test::row(test::stale(Role::Humidity, Freshness::Unavailable), "%", 900));
  vm.overlay = ov;
  rig.show(vm, 1000);
  const auto& w = rig.w();
  CHECK(hidden(w.overlay_thirst));
  CHECK(text(w.overlay_subtitle) == "West");
  CHECK(text(w.overlay_seen) == "seen 1 min ago");
  CHECK(text(w.overlay_stat_label[0]) == "Temperature");
  CHECK(text(w.overlay_stat_value[0]) == "21.5\xC2\xB0");
  CHECK(text(w.overlay_stat_label[1]) == "Humidity");
  CHECK(text(w.overlay_stat_value[1]) == "no data");
  CHECK(text(w.overlay_stat_label[2]).empty());
  CHECK(text(w.overlay_history_title) == "Temperature, 7 days");

  // A pin never seen says so.
  ov.rows[0] = test::row(test::stale(Role::Temperature), "", std::nullopt);
  vm.overlay = ov;
  rig.show(vm, 1000);
  CHECK(text(w.overlay_seen) == "never seen");
}

TEST_CASE("update diffs: an identical view model writes nothing, a change writes only itself") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  const std::size_t after_first = rig.screen->writes();
  CHECK(after_first > 0);
  std::vector<lv_obj_t*> pins_before = w.pin;
  std::vector<lv_obj_t*> tabs_before = w.tabs;

  rig.show(vm);
  CHECK(rig.screen->writes() == after_first);

  vm.pins[0].active_value = 22.7;
  vm.pins[0].primary.value = 22.7;
  rig.show(vm);
  CHECK(rig.screen->writes() == after_first + 1);  // the one label
  CHECK(text(w.pin_value[0]) == "22.7\xC2\xB0");
  CHECK(w.pin == pins_before);
  CHECK(w.tabs == tabs_before);

  // A change that does not alter what is shown (a value change below display precision).
  vm.pins[0].active_value = 22.71;
  rig.show(vm);
  CHECK(rig.screen->writes() == after_first + 1);
}

TEST_CASE("taps become core events through LVGL's input pipeline") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  const auto& w = rig.w();
  rig.display.render();

  SUBCASE("a tap in the map is TapMap at the tap point, even on a pin") {
    rig.display.tap(256, 256);  // the west pin's centre: pins are not click targets
    REQUIRE(rig.sink.events.size() == 1);
    CHECK(rig.sink.events[0].type == UiEvent::Type::TapMap);
    CHECK(rig.sink.events[0].point.x == doctest::Approx(256));
    CHECK(rig.sink.events[0].point.y == doctest::Approx(256));
  }
  SUBCASE("a tab is SelectLayer") {
    lv_area_t a;
    lv_obj_get_coords(w.tabs[1], &a);
    rig.display.tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
    REQUIRE(rig.sink.events.size() == 1);
    CHECK(rig.sink.events[0].type == UiEvent::Type::SelectLayer);
    CHECK(rig.sink.events[0].layer == Layer::Humidity);
  }
  SUBCASE("a HUD card is TapHudItem with its pin id") {
    lv_area_t a;
    lv_obj_get_coords(w.hud_card[1], &a);
    rig.display.tap(a.x1 + 100, (a.y1 + a.y2) / 2);
    REQUIRE(rig.sink.events.size() == 1);
    CHECK(rig.sink.events[0].type == UiEvent::Type::TapHudItem);
    CHECK(rig.sink.events[0].pin_id == "plant_ivy");
  }
  SUBCASE("the top bar outside the tabs sends nothing") {
    rig.display.tap(400, 30);
    CHECK(rig.sink.events.empty());
  }
  SUBCASE("with the sidebar open: the map and tabs still answer, the panel swallows, back closes") {
    // D-083: the sidebar is not modal. What each touch becomes is core's route_touch(); here the
    // widgets must report the right touch for it.
    OverlayView ov;
    ov.pin_index = 1;
    vm.overlay = ov;
    rig.show(vm);
    rig.display.render();
    CHECK_FALSE(hidden_or_ancestor(w.overlay_card));
    lv_area_t card;
    lv_obj_get_coords(w.overlay_card, &card);
    rig.display.tap(card.x1 + 150, card.y1 + 400);  // on the panel's body
    CHECK(rig.sink.events.empty());
    rig.display.tap(256, 256);  // a pin on the map: TapMap, which switches or closes in core
    REQUIRE(rig.sink.events.size() == 1);
    CHECK(rig.sink.events[0].type == UiEvent::Type::TapMap);
    lv_area_t a;
    lv_obj_get_coords(w.tabs[1], &a);
    rig.display.tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);  // a tab: still SelectLayer
    REQUIRE(rig.sink.events.size() == 2);
    CHECK(rig.sink.events[1].type == UiEvent::Type::SelectLayer);
    lv_obj_get_coords(w.detail_close, &a);
    rig.display.tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);  // the back pill
    REQUIRE(rig.sink.events.size() == 3);
    CHECK(rig.sink.events[2].type == UiEvent::Type::CloseDetail);
  }
}

TEST_CASE("a takeover covers the whole canvas; only its close control answers") {
  // D-083: a takeover config (or auto without room for the sidebar) gives the detail the whole
  // canvas. The map, top bar and HUD are hidden under it (nothing there is drawn or
  // invalidated), the widgets report every touch, and core's route_touch() lets only the close
  // control through.
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  Rig rig(c);
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.5, Severity::Ok, default_band(Layer::Soil)), "%", 900));
  vm.overlay = ov;
  rig.show(vm, 1000);
  rig.display.render();
  const auto& w = rig.w();
  lv_area_t card;
  lv_obj_get_coords(w.overlay_card, &card);
  CHECK(card.x1 == 0);
  CHECK(card.y1 == 0);
  CHECK(card.x2 == 1279);
  CHECK(card.y2 == 799);
  CHECK(lv_obj_is_hidden(w.base));
  CHECK(lv_obj_get_style_text_font(w.overlay_title, LV_PART_MAIN) == builtin_fonts().px34);
  CHECK(text(w.overlay_subtitle) == "West   seen 1 min ago");  // room and seen on one line
  CHECK(hidden(w.overlay_seen));
  // The map, a tab and a HUD row are not there to be touched; the body sends nothing.
  for (const lv_point_t p :
       {lv_point_t{256, 256}, lv_point_t{1000, 30}, lv_point_t{1100, 200}, lv_point_t{640, 400}}) {
    rig.display.tap(p.x, p.y);
  }
  CHECK(rig.sink.events.empty());
  lv_area_t close;
  lv_obj_get_coords(w.detail_close, &close);
  CHECK(close.x2 == 1279 - 24);
  rig.display.tap((close.x1 + close.x2) / 2, (close.y1 + close.y2) / 2);
  REQUIRE(rig.sink.events.size() == 1);
  CHECK(rig.sink.events[0].type == UiEvent::Type::CloseDetail);
  // Closed: the map and the rest are back, and answer again.
  vm.overlay.reset();
  rig.show(vm, 1000);
  CHECK(hidden(w.detail));
  CHECK_FALSE(lv_obj_is_hidden(w.base));
  rig.display.render();
  rig.display.tap(256, 256);
  REQUIRE(rig.sink.events.size() == 2);
  CHECK(rig.sink.events[1].type == UiEvent::Type::TapMap);
}

TEST_CASE("a takeover runs no map bake step while it is open; the bake resumes on close") {
  // Screen::prepare_step()'s gate (D-083): the bake renders the hidden map, so a step under an
  // open takeover would spend the main loop's time and memory for nothing.
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  Rig rig(c);
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.5, Severity::Ok, default_band(Layer::Soil)), "%", 900));
  vm.overlay = ov;
  // Positive control: with the detail closed the bake has work, and a step does it.
  ViewModel closed = test::temperature_vm(rig.config);
  rig.screen->update(closed, rig.header, 1000);
  REQUIRE_FALSE(rig.screen->bake_ready());
  rig.screen->update(vm, rig.header, 1000);  // open: the bake still has work
  REQUIRE_FALSE(rig.screen->bake_ready());
  for (int i = 0; i < 50; ++i) CHECK_FALSE(rig.screen->prepare_step());
  CHECK_FALSE(rig.screen->bake_ready());  // not one step ran
  rig.screen->update(closed, rig.header, 1000);
  CHECK(rig.screen->prepare_step());  // closed: the same call now works
  for (int i = 0; i < 1000 && !rig.screen->bake_ready(); ++i) (void)rig.screen->prepare_step();
  CHECK(rig.screen->bake_ready());
}

TEST_CASE("the takeover's close cross and the sidebar's chevron are drawn, the same on any font") {
  // The host and the panel use the same built-in Montserrat set (builtin_fonts(), D-083), whose
  // glyphs are ASCII plus the degree sign: it has neither "‹" nor "×", so the icons are drawn
  // as lines. Their pixels are there whatever the fonts hold.
  auto lit = [](Rig& rig, lv_obj_t* o) {
    rig.display.render();
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const auto& fb = rig.display.framebuffer();
    const auto bright = to_rgb565(Rgb888{0xE6, 0xED, 0xF3});  // theme::current().text_primary
    int n = 0;
    for (int y = a.y1; y <= a.y2; ++y) {
      for (int x = a.x1; x <= a.x2; ++x) {
        n += fb[static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x)] == bright;
      }
    }
    return n;
  };
  ViewModel vm;
  {
    Rig rig;
    vm = test::temperature_vm(rig.config);
    OverlayView ov;
    ov.pin_index = 0;
    vm.overlay = ov;
    rig.show(vm, 1000);
    lv_obj_t* chevron = lv_obj_get_child(rig.w().detail_close, 0);
    CHECK(lit(rig, chevron) > 20);
  }
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  Rig rig(c);
  rig.show(vm, 1000);
  lv_obj_t* cross = lv_obj_get_child(rig.w().detail_close, 0);
  CHECK(lit(rig, cross) > 40);
}

TEST_CASE("the heat image is drawn at the map area") {
  Rig rig;
  for (auto& p : rig.heat) p = 0xF800;  // pure red
  rig.show(test::temperature_vm(rig.config));
  rig.screen->invalidate_heat();
  rig.display.render();
  const auto& fb = rig.display.framebuffer();
  auto px = [&](int x, int y) {
    return fb[static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x)];
  };
  CHECK(px(41 + 300, 77 + 300) == 0xF800);  // inside the map, away from pins and labels
  CHECK(px(20, 400) == to_rgb565(Rgb888{0x0D, 0x10, 0x13}));  // left margin: background
  CHECK(px(1000, 790) != 0xF800);                             // HUD column: not the map
}

TEST_CASE("pin labels and badges are drawn even though they sit outside their pin's box") {
  // Regression: LVGL 9.6 clips children to the parent's extended draw area, so a value label
  // right of its dot, and a badge past the disc's edge, vanished from the rendered frame while
  // every widget property still read correctly.
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 28.0;
  vm.pins[0].active_severity = Severity::Warn;
  rig.show(vm);
  rig.display.render();
  const auto& fb = rig.display.framebuffer();
  auto count = [&](lv_obj_t* obj, Rgb565 colour) {
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int n = 0;
    for (int y = a.y1; y <= a.y2; ++y) {
      for (int x = a.x1; x <= a.x2; ++x) {
        n += fb[static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x)] == colour;
      }
    }
    return n;
  };
  const Rgb565 warn = to_rgb565(Rgb888{0xF5, 0xA5, 0x24});
  const Rgb565 danger = to_rgb565(Rgb888{0xE5, 0x48, 0x4D});
  CHECK(count(rig.w().pin_value[0], warn) > 20);   // "28.0°" in warn colour
  CHECK(count(rig.w().pin_badge[0], warn) > 100);  // the triangle
  CHECK(count(rig.w().pin_badge[1], danger) > 100);
}

// ---- layout on dense configs -----------------------------------------------------------------

namespace {

struct DenseRig {
  host::HeadlessDisplay display{1280, 800};
  Config config = test::dense_config();
  RecordingSink sink;
  std::unique_ptr<Screen> screen;
  DenseRig() {
    ScreenDeps deps;
    deps.fonts = builtin_fonts();
    deps.sink = &sink;
    screen = std::make_unique<Screen>(display.screen(), config, nullptr, deps);
    screen->update(test::dense_vm(config), HeaderText{"09:00", "House"}, 1000);
    display.render();
  }
  const ScreenWidgets& w() const { return screen->widgets(); }
};

lv_area_t area_of(lv_obj_t* o) {
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  return a;
}

bool overlap(const lv_area_t& a, const lv_area_t& b) {
  return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

}  // namespace

TEST_CASE("long plant names stay on one line, truncated before the percentage") {
  DenseRig rig;
  const auto& w = rig.w();
  const int line = lv_font_get_line_height(builtin_fonts().px22);
  for (std::size_t c = 0; c < w.hud_card.size(); ++c) {
    const lv_area_t name = area_of(w.hud_name[c]);
    const lv_area_t room = area_of(w.hud_room[c]);
    const lv_area_t pct = area_of(w.hud_percent[c]);
    CHECK_MESSAGE(name.y2 - name.y1 + 1 <= line, "card " << c);
    CHECK(name.y2 < room.y1);  // never drawn over the room line
    CHECK(name.x2 < pct.x1);   // stops before the percentage column
    CHECK(room.x2 < pct.x1);
  }
  // LVGL's DOTS mode rewrites the shown text: the long name ends in an ellipsis.
  const std::string shown = text(w.hud_name[2]);
  CHECK(shown.rfind("Variegated", 0) == 0);
  CHECK(shown.size() >= 3);
  CHECK(shown.substr(shown.size() - 3) == "...");
}

TEST_CASE("a long name in the overlay header stays on one line") {
  DenseRig rig;
  ViewModel vm = test::dense_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 2;
  vm.overlay = ov;
  rig.screen->update(vm, HeaderText{"09:00", "House"}, 1000);
  rig.display.render();
  const int line = lv_font_get_line_height(builtin_fonts().px34);
  const lv_area_t title = area_of(rig.w().overlay_title);
  CHECK(title.y2 - title.y1 + 1 <= line);
  CHECK(title.y2 < area_of(rig.w().overlay_subtitle).y1);
}

TEST_CASE("room labels fit their room, or are dropped when too narrow") {
  DenseRig rig;
  const auto& w = rig.w();
  const CanvasRect& m = rig.config.canvas.map_area;
  auto room_right = [&](std::size_t r) {
    double x = 0;
    for (const auto& v : rig.config.rooms[r].polygon) x = std::max(x, v.x);
    return m.x + x * m.width;
  };
  // Toilet (60 px) and Laundry: both shown, neither past its room, not touching each other.
  CHECK_FALSE(hidden(w.room_label[0]));
  CHECK(area_of(w.room_label[0]).x2 < room_right(0));
  CHECK_FALSE(overlap(area_of(w.room_label[0]), area_of(w.room_label[1])));
  CHECK(area_of(w.room_label[1]).x2 < room_right(1));
  // Duct (30 px): fewer than three characters fit, so no label at all.
  CHECK(hidden(w.room_label[2]));
}

TEST_CASE("a room label moves off a pin or value pill that covers its corner") {
  DenseRig rig;
  const auto& w = rig.w();
  // Lounge: plant 0 sits on its top-left corner.
  CHECK_FALSE(overlap(area_of(w.room_label[3]), area_of(w.pin[0])));
  CHECK_FALSE(overlap(area_of(w.room_label[3]), area_of(w.pin_badge[0])));
  // Laundry: the temperature pin's value pill sits where the label would go.
  CHECK_FALSE(overlap(area_of(w.room_label[1]), area_of(w.pin_value[7])));
  CHECK_FALSE(overlap(area_of(w.room_label[1]), area_of(w.pin[7])));
  // A label with nothing in the way stays at the top-left (Toilet).
  const lv_area_t toilet = area_of(w.room_label[0]);
  CHECK(toilet.y1 < 76 + 40);
}

TEST_CASE("seven HUD cards and the overflow line fit on the screen") {
  DenseRig rig;
  const auto& w = rig.w();
  REQUIRE(w.hud_card.size() == 7);
  const lv_area_t last = area_of(w.hud_card[6]);
  const lv_area_t more = area_of(w.hud_more);
  CHECK(text(w.hud_more) == "+3 more");
  CHECK(last.y2 < more.y1);
  CHECK(more.y2 <= 800 - 12);
  CHECK(last.y2 - last.y1 + 1 == theme::kHudCardHeight);  // the cards keep their size
}

TEST_CASE("an off-layer plain pin still looks stale when its sensor is stale") {
  // Review finding: off the active layer the stale dot went back to white.
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[3].primary = test::stale(Role::Humidity, Freshness::Unavailable);
  vm.pins[3].active_severity = Severity::Stale;  // off-layer: primary's severity
  rig.show(vm);
  lv_obj_t* dot = lv_obj_get_child(rig.w().pin[3], 0);
  CHECK(bg_rgb(dot) == theme::current().stale);
  CHECK(hidden(rig.w().pin_value[3]));  // still no value text off-layer
  // And a fresh off-layer pin keeps the normal dot.
  lv_obj_t* fresh_dot = lv_obj_get_child(rig.w().pin[0], 0);
  CHECK(bg_rgb(fresh_dot) == theme::current().text_primary);
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"  // lv_image_header_t bit-fields
#endif
namespace {

// A provider that hands out a new descriptor on every call and poisons the one it returned
// before for the same id, as the old contract allowed.
struct PoisoningPhotos : ImageProvider {
  mutable std::map<std::string, int, std::less<>> calls;
  mutable std::vector<std::unique_ptr<lv_image_dsc_t>> all;
  mutable std::map<std::string, lv_image_dsc_t*, std::less<>> last;
  std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(8 * 8 * 2, 0x33);
  const lv_image_dsc_t* plant_photo(std::string_view id) const override {
    ++calls[std::string(id)];
    auto it = last.find(id);
    if (it != last.end()) {
      it->second->data = nullptr;  // poison
      it->second->header.magic = 0;
    }
    auto d = std::make_unique<lv_image_dsc_t>();
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = 8;
    d->header.h = 8;
    d->header.stride = 16;
    d->data_size = 128;
    d->data = pixels.data();
    last[std::string(id)] = d.get();
    all.push_back(std::move(d));
    return all.back().get();
  }
};

}  // namespace
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

TEST_CASE("each photo id is requested once and every widget keeps a valid descriptor") {
  host::HeadlessDisplay display(1280, 800);
  Config config = test::small_config();
  RecordingSink sink;
  PoisoningPhotos photos;
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  deps.photos = &photos;
  Screen screen(display.screen(), config, nullptr, deps);
  ViewModel vm = test::temperature_vm(config);  // the fern (photo "fern") is in the HUD
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  OverlayView ov;
  ov.pin_index = 1;  // the fern's overlay
  vm.overlay = ov;
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  vm.hud.items = {HudItem{2, 0.8, Severity::Warn}, HudItem{1, 0.95, Severity::Danger}};
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  CHECK(photos.calls["fern"] == 1);
  // Every image showing the fern points at a live (unpoisoned) descriptor.
  const auto& w = screen.widgets();
  lv_obj_t* map_img = lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(w.pin[1], 0), 0), 0);
  const auto* src = static_cast<const lv_image_dsc_t*>(lv_image_get_src(map_img));
  REQUIRE(src != nullptr);
  CHECK(src->data != nullptr);
  CHECK(src->header.magic == LV_IMAGE_HEADER_MAGIC);
  display.render();  // drawing must not touch a poisoned descriptor
}

TEST_CASE("map taps are reported in canvas pixels when the Screen's parent is offset") {
  host::HeadlessDisplay display(1280, 800);
  lv_obj_t* holder = lv_obj_create(display.screen());
  lv_obj_remove_style_all(holder);
  lv_obj_set_pos(holder, 100, 50);
  lv_obj_set_size(holder, 1280, 800);
  Config config = test::small_config();
  RecordingSink sink;
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  Screen screen(holder, config, nullptr, deps);
  ViewModel vm = test::temperature_vm(config);
  vm.pins[1].on_active_layer = true;  // drawn at full strength, so the pixel is the photo's own
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  display.render();
  display.tap(100 + 300, 50 + 300);  // canvas (300, 300), inside the map
  REQUIRE(sink.events.size() == 1);
  CHECK(sink.events[0].type == UiEvent::Type::TapMap);
  CHECK(sink.events[0].point.x == doctest::Approx(300));
  CHECK(sink.events[0].point.y == doctest::Approx(300));
}

TEST_CASE("a short room name that fits whole is shown even where an ellipsis would not fit") {
  host::HeadlessDisplay display(1280, 800);
  auto width = [](const char* t) {
    lv_point_t sz;
    lv_text_get_size(&sz, t, builtin_fonts().px20, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
  };
  const std::int32_t full = width("IIII");
  REQUIRE(width("III...") > full);  // the case: whole name fits, the ellipsis form would not
  Config c = test::dense_config();
  // Toilet becomes exactly wide enough for "IIII" with the standard 12 + 8 px insets.
  const double x1 = static_cast<double>(full + 20 + 1) / 864.0;
  c.rooms[0].name = "IIII";
  c.rooms[0].polygon = {{0.0, 0.0}, {x1, 0.0}, {x1, 0.5}, {0.0, 0.5}};
  c.rooms[1].polygon[0].x = x1;
  c.rooms[1].polygon[3].x = x1;
  RecordingSink sink;
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  Screen screen(display.screen(), c, nullptr, deps);
  CHECK_FALSE(hidden(screen.widgets().room_label[0]));
}

TEST_CASE("a HUD cap too large for the screen shows the cards that fit and counts the rest") {
  host::HeadlessDisplay display(1280, 800);
  Config c = test::dense_config();
  c.hud.max_items = 9;
  RecordingSink sink;
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  Screen screen(display.screen(), c, nullptr, deps);
  ViewModel vm = test::dense_vm(c);
  vm.hud.items.push_back(HudItem{0, 0.9, Severity::Danger});
  vm.hud.items.push_back(HudItem{1, 0.9, Severity::Danger});  // 9 items
  vm.hud.overflow = 1;
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  display.render();
  const auto& w = screen.widgets();
  const std::size_t shown = w.hud_card.size();
  CHECK(shown < 9);
  CHECK(area_of(w.hud_card[shown - 1]).y2 < 800);
  CHECK(area_of(w.hud_more).y2 <= 800 - 12);
  CHECK(text(w.hud_more) == "+" + std::to_string(1 + (9 - shown)) + " more");
  CHECK(text(w.hud_count) == "10");  // the title still counts every thirsty plant
}

TEST_CASE("dimming an off-layer pin leaves its badge at full strength") {
  Rig rig;
  rig.show(test::temperature_vm(rig.config));
  // The fern is off the temperature layer and in danger: its badge and every ancestor of the
  // badge must be fully opaque; the disc itself is dimmed.
  for (lv_obj_t* o = rig.w().pin_badge[1]; o != nullptr; o = lv_obj_get_parent(o)) {
    CHECK(lv_obj_get_style_opa(o, LV_PART_MAIN) == LV_OPA_COVER);
  }
  CHECK(lv_obj_get_style_opa(lv_obj_get_child(rig.w().pin[1], 0), LV_PART_MAIN) == LV_OPA_40);
}

TEST_CASE("with the soil layer disabled the overlay shows moisture without judging it") {
  Rig rig;
  rig.config.layers[index_of(Layer::Soil)].enabled = false;
  ViewModel vm = test::temperature_vm(rig.config);
  OverlayView ov;
  ov.pin_index = 1;
  // Core does not judge roles feeding a disabled layer: severity Ok, value still present.
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.95, Severity::Ok, default_band(Layer::Soil)), "%", 900));
  vm.overlay = ov;
  rig.show(vm);
  CHECK(text(rig.w().overlay_verdict) == "5%");
  CHECK(text_rgb(rig.w().overlay_verdict) == theme::current().text_secondary);
}

TEST_CASE("deleting the Screen's parent first leaves a Screen that is safe to update and destroy") {
  host::HeadlessDisplay display(1280, 800);
  lv_obj_t* holder = lv_obj_create(display.screen());
  Config config = test::small_config();
  RecordingSink sink;
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  auto screen = std::make_unique<Screen>(holder, config, nullptr, deps);
  screen->update(test::temperature_vm(config), HeaderText{"09:00", "House"}, 1000);
  lv_obj_delete(holder);  // LVGL frees the Screen's tree with its parent
  CHECK(screen->widgets().root == nullptr);
  const std::size_t before = screen->writes();
  screen->update(test::temperature_vm(config), HeaderText{"09:01", "House"}, 1060);
  CHECK(screen->writes() == before);  // nothing touched
  screen.reset();                     // must not delete the freed root again
}

// --- Photos the way the device supplies them (docs/decisions.md D-039) ----------------------
//
// The panel's LVGL is built without RGB565A8, and LVGL's software transform of an RGB565 image
// needs it: a 128 px RGB565 photo scaled down to a 44 px pin disc logs "Color format 0x12 is not
// enabled" and draws nothing. The host's lv_conf.h now has the device's format set, so these
// tests see what the panel sees.

namespace {

int g_not_enabled = 0;
void count_lvgl_warnings(lv_log_level_t level, const char* buf) {
  if (level >= LV_LOG_LEVEL_WARN && std::string(buf).find("is not enabled") != std::string::npos) {
    ++g_not_enabled;
  }
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#endif
// RGB565 photos, filled with one colour, at the overlay size and (optionally) every disc size.
struct DevicePhotos : ImageProvider {
  struct Img {
    std::vector<std::uint16_t> px;
    lv_image_dsc_t dsc{};
  };
  std::map<int, Img> by_size;
  bool sized = true;
  static constexpr std::uint16_t kColour = 0x07E0;  // pure green
  explicit DevicePhotos(bool with_sizes) : sized(with_sizes) {
    for (int s : {44, 52, 128}) {
      Img& i = by_size[s];
      i.px.assign(static_cast<std::size_t>(s * s), kColour);
      i.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
      i.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
      i.dsc.header.w = static_cast<std::uint32_t>(s);
      i.dsc.header.h = static_cast<std::uint32_t>(s);
      i.dsc.header.stride = static_cast<std::uint32_t>(s * 2);
      i.dsc.data_size = static_cast<std::uint32_t>(s * s * 2);
      i.dsc.data = reinterpret_cast<const std::uint8_t*>(i.px.data());
    }
  }
  const lv_image_dsc_t* plant_photo(std::string_view id) const override {
    return id == "fern" ? &by_size.at(128).dsc : nullptr;
  }
  const lv_image_dsc_t* plant_photo_sized(std::string_view id, int diameter) const override {
    if (!sized || id != "fern") return nullptr;
    auto it = by_size.find(diameter);
    return it == by_size.end() ? nullptr : &it->second.dsc;
  }
};

// Draw the small config with `photos` and return the framebuffer pixel at the fern pin's centre.
// Counts LVGL's "format not enabled" warnings into g_not_enabled while it draws.
std::uint16_t fern_centre_pixel(const ImageProvider& photos) {
  host::HeadlessDisplay display{1280, 800};
  // After the display exists: the first lv_init() resets LVGL's print callback.
  g_not_enabled = 0;
  lv_log_register_print_cb(count_lvgl_warnings);
  Config config = test::small_config();
  RecordingSink sink;
  HeatRasterizer raster{config};
  std::vector<Rgb565> heat(raster.pixel_count(), 0);
  lv_image_dsc_t heat_dsc{};
  heat_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  heat_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  heat_dsc.header.w = static_cast<std::uint32_t>(raster.width());
  heat_dsc.header.h = static_cast<std::uint32_t>(raster.height());
  heat_dsc.header.stride = static_cast<std::uint32_t>(raster.width() * 2);
  heat_dsc.data_size = static_cast<std::uint32_t>(heat.size() * 2);
  heat_dsc.data = reinterpret_cast<const std::uint8_t*>(heat.data());
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  deps.photos = &photos;
  Screen screen(display.screen(), config, &heat_dsc, deps);
  ViewModel vm = test::temperature_vm(config);
  vm.pins[1].on_active_layer = true;  // drawn at full strength, so the pixel is the photo's own
  screen.update(vm, HeaderText{"09:00", "House"}, 1000);
  display.render();
  const CanvasRect& a = config.canvas.map_area;
  const int x = a.x + static_cast<int>(0.1 * a.width);
  const int y = a.y + static_cast<int>(0.1 * a.height);
  const std::uint16_t px =
      display.framebuffer()[static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x)];
  lv_log_register_print_cb(nullptr);
  return px;
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

}  // namespace

TEST_CASE("pre-sized RGB565 photos are drawn without a transform") {
  DevicePhotos photos(true);
  const std::uint16_t px = fern_centre_pixel(photos);
  CHECK(g_not_enabled == 0);
  CHECK(px == DevicePhotos::kColour);
}

TEST_CASE("an RGB565 photo that must be scaled hits the device's missing format, here too") {
  // The positive control for the test above: without pre-sized photos the host now fails the way
  // the panel did, so a regression to scaling shows up on a laptop.
  DevicePhotos photos(false);
  const std::uint16_t px = fern_centre_pixel(photos);
  CHECK(g_not_enabled > 0);
  CHECK(px != DevicePhotos::kColour);
}

// ---- pulses and drawing cost (components/hearthmap/README.md, "Measuring") ----------------------

namespace {

std::size_t timer_count() {
  std::size_t n = 0;
  for (lv_timer_t* t = lv_timer_get_next(nullptr); t != nullptr; t = lv_timer_get_next(t)) ++n;
  return n;
}

std::uint64_t g_invalidated = 0;
void count_invalidation(lv_event_t* e) {
  const auto* a = static_cast<const lv_area_t*>(lv_event_get_param(e));
  if (a != nullptr) g_invalidated += lv_area_get_size(a);
}

}  // namespace

namespace {

// The piece of pin `pin`'s ring (D-085: a ring is drawn by the pieces of its tile) that holds
// screen point (x, y), its descriptor, and the point's index in each of its frames.
struct PieceAt {
  lv_obj_t* img = nullptr;
  const lv_image_dsc_t* dsc = nullptr;
  std::size_t index = 0;
};
PieceAt ring_piece_at(const Rig& rig, std::size_t pin, std::int32_t x, std::int32_t y) {
  for (lv_obj_t* img : rig.screen->pulse_ring_pieces(pin)) {
    lv_area_t a;
    lv_obj_get_coords(img, &a);
    if (x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) continue;
    PieceAt p;
    p.img = img;
    p.dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
    if (p.dsc != nullptr) {
      p.index = static_cast<std::size_t>(y - a.y1) * (p.dsc->header.stride / 2U) +
                static_cast<std::size_t>(x - a.x1);
    }
    return p;
  }
  return PieceAt{};
}

}  // namespace

TEST_CASE("pulses are sprites: smooth frames from the tick, no LVGL animation") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  vm.rooms[0].pulse = Severity::Warn;
  rig.show(vm);
  const auto& w = rig.w();
  REQUIRE_FALSE(hidden(w.pin_pulse[0]));
  REQUIRE_FALSE(hidden(w.room_pulse[0]));
  // The ring is drawn by opaque RGB565 images, the pieces of its tile (the ring's reach): each
  // the size of its descriptor, together filling the tile exactly (D-085).
  lv_area_t tile;
  lv_obj_get_coords(w.pin_pulse[0], &tile);
  std::size_t tile_px = 0;
  for (lv_obj_t* img : rig.screen->pulse_ring_pieces(0)) {
    const auto* d = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
    REQUIRE(d != nullptr);
    CHECK(d->header.cf == LV_COLOR_FORMAT_RGB565);
    CHECK(lv_obj_get_width(img) == static_cast<std::int32_t>(d->header.w));
    CHECK(lv_obj_get_height(img) == static_cast<std::int32_t>(d->header.h));
    tile_px += static_cast<std::size_t>(d->header.w) * d->header.h;
  }
  CHECK(tile_px == static_cast<std::size_t>(lv_area_get_width(&tile)) *
                       static_cast<std::size_t>(lv_area_get_height(&tile)));

  // A pixel 40 px below the pin's centre (clear of its value pill and badge): the ring passes it
  // once a cycle.
  const CanvasRect& a = rig.config.canvas.map_area;
  const auto cx = static_cast<std::int32_t>(a.x + 0.25 * a.width);  // temperature pin 0
  const auto cy = static_cast<std::int32_t>(a.y + 0.25 * a.height);
  const PieceAt at = ring_piece_at(rig, 0, cx, cy + 40);
  REQUIRE(at.dsc != nullptr);
  const auto* dsc = at.dsc;
  const std::size_t probe = at.index;
  std::vector<std::uint16_t> seen;
  std::set<const std::uint16_t*> pointers;
  const PulseCounters before = rig.screen->pulse_counters();
  for (std::uint32_t t = 0; t <= 2 * 1584; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    CHECK(lv_anim_count_running() == 0);
    // Frames are precomputed: the descriptor points at the frame shown now, a different block of
    // memory for each frame (animating is a pointer swap, not a recomposition).
    const auto* px = reinterpret_cast<const std::uint16_t*>(dsc->data);
    pointers.insert(px);
    if (seen.empty() || seen.back() != px[probe]) seen.push_back(px[probe]);
  }
  const PulseCounters after = rig.screen->pulse_counters();
  // Two cycles of 48 ring frames and of 24 room steps, at the frame rate memory allows
  // (frame_divisor), all of them precomputed.
  const std::uint32_t frames = after.frames - before.frames;
  const std::uint32_t r3 = after.frame_rate3;  // the rate step, in thirds of a divisor
  MESSAGE("frames " << frames << " rate3 " << r3);
  CHECK(frames >= (2 * 48 + 2 * 24) * 3 / r3 - 4);
  CHECK(frames <= (2 * 48 + 2 * 24) * 3 / r3 + 4);
  if (r3 > 4) CHECK(after.dropped == before.dropped);  // a 16 ms tick never skips a 66 ms frame
  CHECK(seen.size() >= 4);                // the ring sweeps over the probe, in several shades
  CHECK(pointers.size() >= 48 * 3 / r3);  // every frame of the cycle was shown
  CHECK(after.tile_bytes > 0);
}

TEST_CASE("a long takeover does not count its suspension as dropped ring frames") {
  // D-083: while a takeover covers the map the pulse layer ticks nothing. Resumed an hour later,
  // the frame boundaries of the hour are not "dropped frames": the accounting restarts from now.
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  Rig rig(c);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  std::uint32_t t = 0;
  auto run = [&](std::uint32_t until) {
    for (; t <= until; t += 16) {
      rig.display.set_time_ms(t);
      rig.display.run_timers();
    }
  };
  run(2000);
  const PulseCounters before = rig.screen->pulse_counters();
  REQUIRE(before.frames > 0);
  ViewModel open = vm;
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.5, Severity::Ok, default_band(Layer::Soil)), "%", 900));
  open.overlay = ov;
  rig.screen->update(open, rig.header, 1000);
  run(2100);
  t = 3600U * 1000U;  // an hour under the takeover
  run(t + 100);
  rig.screen->update(vm, rig.header, 1000);  // closed
  run(t + 2000);
  const PulseCounters after = rig.screen->pulse_counters();
  CHECK(after.frames > before.frames);  // the rings run again
  CHECK(after.dropped - before.dropped <= 1);
}

TEST_CASE("bisect modes: still pulses keep one frame; off pulses capture and compose nothing") {
  ViewModel vm;
  auto pulsing = [&vm](const Config& c) {
    vm = test::temperature_vm(c);
    vm.pins[0].active_value = 33.0;
    vm.pins[0].active_severity = Severity::Danger;
    vm.rooms[0].pulse = Severity::Warn;
  };
  SUBCASE("still") {
    Rig rig;
    rig.screen->set_pulse_mode(PulseMode::Still);
    pulsing(rig.config);
    rig.show(vm);
    const std::vector<lv_obj_t*> pieces = rig.screen->pulse_ring_pieces(0);
    REQUIRE_FALSE(pieces.empty());
    const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(pieces.front()));
    REQUIRE(dsc != nullptr);
    std::set<const std::uint8_t*> pointers;
    for (std::uint32_t t = 0; t <= 2 * 1584; t += 16) {
      rig.display.set_time_ms(t);
      rig.display.run_timers();
      pointers.insert(dsc->data);
    }
    const PulseCounters c = rig.screen->pulse_counters();
    CHECK(c.captures > 0);        // the sprites were captured and composed as usual
    CHECK(c.tile_bytes > 0);      // and hold their frames
    CHECK(pointers.size() == 1);  // but the ring never moved on from one frame
    CHECK(rig.screen->verify_pulse_frames());
  }
  SUBCASE("off") {
    Rig rig;
    rig.screen->set_pulse_mode(PulseMode::Off);
    pulsing(rig.config);
    rig.show(vm);
    for (std::uint32_t t = 0; t <= 2 * 1584; t += 16) {
      rig.display.set_time_ms(t);
      rig.display.run_timers();
    }
    const PulseCounters c = rig.screen->pulse_counters();
    CHECK(c.captures == 0);
    CHECK(c.frames == 0);
    CHECK(rig.screen->bake_ready());  // the map bake is not a pulse: it still runs
    CHECK(rig.screen->verify_pulse_frames());
  }
  SUBCASE("animated, the control") {
    Rig rig;
    pulsing(rig.config);
    rig.show(vm);
    for (std::uint32_t t = 0; t <= 1584; t += 16) {
      rig.display.set_time_ms(t);
      rig.display.run_timers();
    }
    CHECK(rig.screen->pulse_counters().captures > 0);
    CHECK(rig.screen->pulse_counters().frames > 10);
  }
}

namespace {

// The outline tiles showing now (screen px), in the outline container's order.
std::vector<lv_area_t> visible_outline_tiles(const ScreenWidgets& w) {
  std::vector<lv_area_t> out;
  const std::uint32_t n = lv_obj_get_child_count(w.outline_pulse);
  for (std::uint32_t i = 0; i < n; ++i) {
    lv_obj_t* t = lv_obj_get_child(w.outline_pulse, static_cast<std::int32_t>(i));
    if (lv_obj_is_hidden(t)) continue;
    lv_area_t a;
    lv_obj_get_coords(t, &a);
    out.push_back(a);
  }
  return out;
}

constexpr std::int32_t kOutlineCell = 64;  // PulseLayer::kCellPx

bool any_overlap(const std::vector<lv_area_t>& tiles) {
  for (std::size_t i = 0; i < tiles.size(); ++i) {
    for (std::size_t j = i + 1; j < tiles.size(); ++j) {
      const lv_area_t& a = tiles[i];
      const lv_area_t& b = tiles[j];
      if (a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2) return true;
    }
  }
  return false;
}

}  // namespace

TEST_CASE("a room's pulse outline invalidates strips along its walls, never its interior") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.rooms[0].pulse = Severity::Danger;
  rig.show(vm);
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  // West room: map (0,0)-(0.5,0.5) of 864 x 720 at (40, 76): 432 x 360 px. The outline is drawn
  // by the cells of a 64 px grid its walls pass through: about (432 + 360) * 2 / 64 of them.
  const std::vector<lv_area_t> tiles = visible_outline_tiles(w);
  MESSAGE("outline tiles " << tiles.size());
  CHECK(tiles.size() >= 2U * (432U + 360U) / 64U - 4U);
  CHECK(tiles.size() <= 2U * (432U + 360U) / 64U + 12U);
  CHECK_FALSE(any_overlap(tiles));  // so nothing drawn later reaches into one (presentable)
  std::uint64_t area = 0;
  for (const lv_area_t& a : tiles) {
    // Every tile lies inside one cell (a corner cell holds two walls; others a strip).
    CHECK(std::max(lv_area_get_width(&a), lv_area_get_height(&a)) <= kOutlineCell);
    area += lv_area_get_size(&a);
  }
  CHECK(area <= 2U * (432U + 360U + 64U) * 32U);  // the perimeter, at most 32 px wide
  CHECK(area < 432U * 360U / 3U);                 // a third of the room

  // One step of the pulse invalidates no more than those strips (plus their draw margin).
  lv_display_add_event_cb(rig.display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA,
                          nullptr);
  rig.display.render();
  g_invalidated = 0;
  for (std::uint32_t t = 0; t <= 2800; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
  }
  CHECK(g_invalidated > 0);  // it does pulse
  // At most 15 steps of the outline in that window, each exactly its strips.
  CHECK(g_invalidated <= 45U * area);  // at most 44 steps of 64 ms in 2.8 s, each its strips
}

TEST_CASE("a pulse that clears leaves nothing drawn and stops the pulse clock") {
  Rig rig;
  const std::size_t timers_before = timer_count();
  // Before any pulse: only the capture staging, held from the start (D-071).
  const std::size_t idle_bytes = rig.screen->pulse_counters().tile_bytes;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  vm.rooms[1].pulse = Severity::Danger;
  rig.show(vm);
  CHECK(timer_count() == timers_before + 1);
  const auto& w = rig.w();

  vm.pins[0].active_severity = Severity::Ok;
  vm.pins[0].active_value = 21.0;
  vm.rooms[1].pulse = Severity::Ok;
  rig.show(vm);
  CHECK(hidden(w.pin_pulse[0]));
  CHECK(hidden(w.room_pulse[1]));
  lv_display_add_event_cb(rig.display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA,
                          nullptr);
  rig.display.render();
  g_invalidated = 0;
  for (std::uint32_t t = 0; t <= 2 * 1584; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
  }
  CHECK(g_invalidated == 0);  // nothing left moving
  // The cleared pulses gave their memory back (the budget counts only the staging again).
  CHECK(rig.screen->pulse_counters().tile_bytes == idle_bytes);
  CHECK(timer_count() == timers_before);  // the clock stopped itself
  CHECK(hidden(w.pin_pulse[0]));          // and nothing came back
  CHECK(hidden(w.room_pulse[1]));

  // A pulse can start again after stopping.
  vm.rooms[1].pulse = Severity::Warn;
  rig.show(vm);
  CHECK_FALSE(hidden(w.room_pulse[1]));
  CHECK(timer_count() == timers_before + 1);
}

TEST_CASE("the heat image tells LVGL it covers the map, unless it is veiled") {
  Rig rig;
  rig.show(test::temperature_vm(rig.config));
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  // Map area 864 x 720 at (40, 76); away from pins, and inside one veil strip (rows 495..539).
  lv_area_t inside{400, 580, 420, 600};
  // The image is drawn as strips (children of heat_image): the one holding the area covers it.
  lv_obj_t* top = lv_refr_get_top_obj(&inside, rig.display.screen());
  REQUIRE(top != nullptr);
  CHECK(lv_obj_get_parent(top) == w.heat_image);
  lv_area_t across{20, 580, 60, 600};  // straddles the map's left edge
  top = lv_refr_get_top_obj(&across, rig.display.screen());
  CHECK((top == nullptr || lv_obj_get_parent(top) != w.heat_image));
  SourceStatus dim;
  dim.heat_behind = true;
  rig.screen->update(test::temperature_vm(rig.config), rig.header, 1000, dim);
  lv_obj_update_layout(rig.display.screen());
  // Hidden while behind: LVGL starts at the background (a fill, not the image).
  top = lv_refr_get_top_obj(&inside, rig.display.screen());
  CHECK((top == nullptr || lv_obj_get_parent(top) != w.heat_image));
}

TEST_CASE("a swapped heat buffer is drawn from the new pixels") {
  Rig rig;
  for (auto& p : rig.heat) p = 0xF800;                // red
  std::vector<Rgb565> back(rig.heat.size(), 0x07E0);  // green
  rig.show(test::temperature_vm(rig.config));
  auto px_at = [&](int map_y) {
    rig.display.render();
    return rig.display.framebuffer()[static_cast<std::size_t>(76 + map_y) * 1280U + 41U + 300U];
  };
  CHECK(px_at(5) == 0xF800);
  CHECK(px_at(700) == 0xF800);
  // The embedder points its descriptor at the other buffer, as the device does after a rebuild.
  rig.heat_dsc.data = reinterpret_cast<const std::uint8_t*>(back.data());
  rig.screen->invalidate_heat();
  CHECK(px_at(5) == 0x07E0);
  CHECK(px_at(700) == 0x07E0);  // every strip, not just the first
}

TEST_CASE("a diagonal wall's pulse is cut into small pieces, so it never invalidates the room") {
  Config c = test::small_config();
  // A valid triangle whose hypotenuse runs 432 x 360 px across the map.
  c.rooms[0].polygon = {{0.0, 0.0}, {0.5, 0.0}, {0.5, 0.5}};
  Rig rig(c);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.rooms[0].pulse = Severity::Danger;
  rig.show(vm);
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  // Cells of the 64 px grid: two axis-aligned edges and the diagonal, each tile inside its cell.
  const std::vector<lv_area_t> tiles = visible_outline_tiles(w);
  CHECK(tiles.size() >= 3U);
  CHECK_FALSE(any_overlap(tiles));
  std::uint64_t area = 0;
  for (const lv_area_t& a : tiles) {
    CHECK(std::max(lv_area_get_width(&a), lv_area_get_height(&a)) <= kOutlineCell);
    area += lv_area_get_size(&a);
  }
  // Under the triangle's own area; one object for the hypotenuse alone covered 443 x 371 px,
  // more than twice that.
  MESSAGE("diagonal room sprite area " << area);
  CHECK(area < 432U * 360U / 2U);
}

namespace {

// Pixels of the framebuffer inside pin `pin`'s ring tile whose distance from (cx, cy) is below
// `inner` or above `outer`, with that ring's pieces shown and with them hidden (only them: any
// other ring's pieces stay): they must be equal.
struct TileDiff {
  std::size_t compared = 0, differ = 0, ring_differ = 0;
};
TileDiff diff_without_tile(Rig& rig, std::size_t pin, float cx, float cy, float inner,
                           float outer) {
  lv_area_t a;
  lv_obj_get_coords(rig.w().pin_pulse[pin], &a);
  // The ring is drawn by the pieces of its tile (D-085).
  const std::vector<lv_obj_t*> pieces = rig.screen->pulse_ring_pieces(pin);
  REQUIRE_FALSE(pieces.empty());
  rig.display.render();
  const std::vector<std::uint16_t> with = rig.display.framebuffer();
  for (lv_obj_t* p : pieces) lv_obj_set_hidden(p, true);
  rig.display.render();
  const std::vector<std::uint16_t>& without = rig.display.framebuffer();
  TileDiff d;
  for (std::int32_t y = a.y1; y <= a.y2; ++y) {
    for (std::int32_t x = a.x1; x <= a.x2; ++x) {
      const std::size_t i = static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x);
      const float dx = static_cast<float>(x) + 0.5f - cx, dy = static_cast<float>(y) + 0.5f - cy;
      const float r = std::sqrt(dx * dx + dy * dy);
      if (r >= inner && r <= outer) {
        d.ring_differ += with[i] != without[i] ? 1U : 0U;
        continue;
      }
      ++d.compared;
      d.differ += with[i] != without[i] ? 1U : 0U;
    }
  }
  for (lv_obj_t* p : pieces) lv_obj_set_hidden(p, false);
  return d;
}

}  // namespace

TEST_CASE("a ring sprite shows exactly what lies under it, plus the ring, and follows the map") {
  Rig rig;
  for (auto& p : rig.heat) p = 0xF800;  // red
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.display.set_time_ms(500);
  rig.display.run_timers();
  const CanvasRect& a = rig.config.canvas.map_area;
  const float cx = static_cast<float>(a.x) + 0.25f * static_cast<float>(a.width);
  const float cy = static_cast<float>(a.y) + 0.25f * static_cast<float>(a.height);
  // Inside 22 px is the pin; beyond 57 px nothing of the ring reaches. Both must match LVGL's own
  // drawing exactly (the pin, its value pill and badge, the map); between them the ring shows.
  TileDiff d = diff_without_tile(rig, 0, cx, cy, 22.0f, 57.0f);
  CHECK(d.compared > 1000);
  CHECK(d.differ == 0);
  CHECK(d.ring_differ > 50);

  // A new heat image under the sprite: once prepared again, the sprite shows it.
  std::vector<Rgb565> green(rig.heat.size(), 0x07E0);
  rig.heat_dsc.data = reinterpret_cast<const std::uint8_t*>(green.data());
  rig.screen->invalidate_heat();
  while (rig.screen->prepare_step()) {
  }
  rig.display.set_time_ms(600);
  rig.display.run_timers();
  d = diff_without_tile(rig, 0, cx, cy, 22.0f, 57.0f);
  CHECK(d.differ == 0);
}

TEST_CASE("walls and labels baked into the heat image look as LVGL drew them") {
  Rig rig;
  for (auto& p : rig.heat) p = 0x3186;  // a dark grey-blue, like neutral heat
  const ViewModel vm = test::temperature_vm(rig.config);
  rig.show(vm);
  REQUIRE(rig.screen->bake_ready());  // Rig::show() prepares everything
  rig.display.render();
  const std::vector<std::uint16_t> drawn = rig.display.framebuffer();

  // The embedder lays the bake over its image and says so: the objects step aside.
  CHECK(rig.screen->bake_rows(rig.heat.data(), rig.raster.width(), 0, rig.raster.height()));
  SourceStatus baked;
  baked.heat_baked = true;
  rig.screen->update(vm, rig.header, 1000, baked);
  rig.screen->invalidate_heat();
  CHECK(hidden(rig.w().room_label[0]));
  rig.display.render();
  const std::vector<std::uint16_t>& now = rig.display.framebuffer();
  // Inside the map (864 x 720 at 40, 76) every pixel within a step or two of LVGL's own drawing
  // (the coverage is recovered from 6 bits of green). Unbaked walls or labels differ by far more.
  std::size_t off = 0, compared = 0;
  // Pins are left out: the fixture's 8 px photo is scaled, which this LVGL build cannot do for
  // RGB565 (D-039), and what it leaves behind was seen to differ between two renders on Linux.
  auto near_pin = [&](std::int32_t x, std::int32_t y) {
    for (const Pin& pin : rig.config.pins) {
      const double px = 40 + pin.position.x * 864, py = 76 + pin.position.y * 720;
      if (std::abs(x - px) < 60 && std::abs(y - py) < 40) return true;
    }
    return false;
  };
  for (std::int32_t y = 76; y < 76 + 720; ++y) {
    for (std::int32_t x = 40; x < 40 + 864; ++x) {
      if (near_pin(x, y)) continue;
      const std::size_t i = static_cast<std::size_t>(y) * 1280U + static_cast<std::size_t>(x);
      const int dr = std::abs(((drawn[i] >> 11) & 31) - ((now[i] >> 11) & 31));
      const int dg = std::abs(((drawn[i] >> 5) & 63) - ((now[i] >> 5) & 63));
      const int db = std::abs((drawn[i] & 31) - (now[i] & 31));
      ++compared;
      if (dr > 1 || dg > 2 || db > 1) {
        if (off < 8) {
          MESSAGE("bake off at " << x << "," << y << ": LVGL " << drawn[i] << " baked " << now[i]
                                 << " heat " << rig.heat[0]);
        }
        ++off;
      }
    }
  }
  CHECK(compared > 500000);
  CHECK(off == 0);

  // Told the image is not baked again (a fresh image without walls): the objects come back.
  rig.screen->update(vm, rig.header, 1000, SourceStatus{});
  CHECK_FALSE(hidden(rig.w().room_label[0]));
}

// One of small_config()'s top rooms' outline sprites fits, two do not, at the coarsest rate with
// room for one replacement set (PulseLayer::need_at).
// Both budgets include the 64 KiB of capture staging every layer holds (D-071).
constexpr std::size_t kOneRoomBudget = 564U * 1024U;

TEST_CASE("a pulse waiting for memory gets it when another pulse stops") {
  // Room for one room outline's sprites, not two (west and east rooms are 432 x 360 px each).
  Config c = test::small_config();
  host::HeadlessDisplay display{1280, 800};
  RecordingSink sink;
  HeatRasterizer raster{c};
  std::vector<Rgb565> heat(raster.pixel_count(), 0);
  lv_image_dsc_t dsc{};
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"  // lv_image_header_t's bit-fields
#endif
  dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  dsc.header.w = static_cast<std::uint32_t>(raster.width());
  dsc.header.h = static_cast<std::uint32_t>(raster.height());
  dsc.header.stride = static_cast<std::uint32_t>(raster.width() * 2);
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
  dsc.data_size = static_cast<std::uint32_t>(heat.size() * 2);
  dsc.data = reinterpret_cast<const std::uint8_t*>(heat.data());
  ScreenDeps deps;
  deps.fonts = builtin_fonts();
  deps.sink = &sink;
  deps.pulse_memory_bytes = kOneRoomBudget;
  Screen screen(display.screen(), c, &dsc, deps);
  ViewModel vm = test::temperature_vm(c);
  const HeaderText header{"09:00", ""};
  auto show = [&]() {
    screen.update(vm, header, 1000);
    while (screen.prepare_step()) {
    }
  };
  vm.rooms[0].pulse = Severity::Warn;
  vm.rooms[1].pulse = Severity::Warn;
  show();
  const auto& w = screen.widgets();
  // Shown: pulsing, and a tile on the middle of its own top wall showing (the shared wall's
  // tiles show for either room).
  auto shown = [&](std::size_t r) {
    const lv_point_t probe{r == 0 ? 40 + 216 : 40 + 432 + 216, 82};  // tiles start at y 80
    bool tile = false;
    for (const lv_area_t& a : visible_outline_tiles(w)) {
      tile = tile || (probe.x >= a.x1 && probe.x <= a.x2 && probe.y >= a.y1 && probe.y <= a.y2);
    }
    return !lv_obj_is_hidden(w.room_pulse[r]) && tile;
  };
  MESSAGE("sprite bytes with one room " << screen.pulse_counters().tile_bytes);
  CHECK(shown(0));
  CHECK_FALSE(shown(1));  // over budget: waits
  vm.rooms[0].pulse = Severity::Ok;
  show();
  CHECK_FALSE(shown(0));
  CHECK(shown(1));  // the freed memory went to the waiting room, with no change of its own
}

TEST_CASE("a press on a pin is acknowledged before release; elsewhere nothing shows") {
  Rig rig;
  rig.show(test::temperature_vm(rig.config));
  // Pin 0 (temperature) at map (0.25, 0.25) of 864 x 720 at (40, 76).
  const std::int32_t x = 40 + 216, y = 76 + 180;
  auto marker = [&]() -> lv_obj_t* {
    // The last child of the map is the press ring.
    lv_obj_t* map = rig.w().map;
    return lv_obj_get_child(map, static_cast<std::int32_t>(lv_obj_get_child_count(map)) - 1);
  };
  REQUIRE(marker() != nullptr);
  CHECK(hidden(marker()));
  rig.display.press(x, y);
  CHECK_FALSE(hidden(marker()));
  lv_obj_update_layout(rig.display.screen());
  lv_area_t a;
  lv_obj_get_coords(marker(), &a);
  CHECK(a.x1 < x);
  CHECK(a.x2 > x);
  CHECK(rig.sink.events.empty());  // nothing sent yet: the tap is not complete
  rig.display.release();
  CHECK(hidden(marker()));
  CHECK(rig.sink.events.size() == 1);  // and the tap itself still goes through core (R12)
  // A press on empty map shows nothing.
  rig.display.press(40 + 700, 76 + 600);
  CHECK(hidden(marker()));
  rig.display.release();
}

namespace {

// Reads every pixel of every tile it is handed (so a sanitiser sees a freed frame), refuses every
// third one (so the fallback path runs too), and counts pixels of frames not yet composed.
struct ReadingPresenter final : Presenter {
  std::uint64_t calls = 0, uncomposed = 0, sum = 0;
  bool present(int, int, const View565& tile) override {
    ++calls;
    for (int y = 0; y < tile.h; ++y) {
      for (int x = 0; x < tile.w; ++x) {
        const std::uint16_t v = tile.px[static_cast<std::size_t>(y * tile.stride + x)];
        sum += v;
        uncomposed += v == static_cast<std::uint16_t>(0xF81F) ? 1U : 0U;
      }
    }
    return calls % 3U != 0U;
  }
};

// Every tile, every shown frame, through cycles and the moments that rebuild or free frame sets.
void walk_pulses(std::size_t memory, std::uint32_t divisor, Worker* worker = nullptr) {
  CAPTURE(memory);
  CAPTURE(divisor);
  Rig rig(test::small_config(), memory, divisor, worker);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  vm.rooms[0].pulse = Severity::Danger;
  vm.rooms[1].pulse = Severity::Danger;  // shares a wall with room 0
  vm.rooms[2].pulse = Severity::Warn;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  ReadingPresenter presenter;
  const char* why = "";
  bool ok = true;
  std::uint32_t t = 0;
  const std::uint32_t steps[] = {16, 16, 7, 25, 16, 1, 31};
  for (std::size_t k = 0; t < 20000; ++k) {
    t += steps[k % 7];
    rig.display.set_time_ms(t);
    // Something changes mid-cycle every 800 ms: a new heat image under every tile, another
    // layer's pulses, a ring starting and one stopping; preparation is sliced meanwhile.
    if (k % 50 == 10) rig.new_heat();
    if (k % 50 == 20) {
      vm.rooms[1].pulse = vm.rooms[1].pulse == Severity::Ok ? Severity::Danger : Severity::Ok;
      vm.rooms[2].pulse = vm.rooms[2].pulse == Severity::Ok ? Severity::Warn : Severity::Ok;
      rig.screen->update(vm, rig.header, 1000);
    }
    if (k % 50 == 30) {
      vm.pins[1].active_severity =
          vm.pins[1].active_severity == Severity::Danger ? Severity::Ok : Severity::Danger;
      rig.screen->update(vm, rig.header, 1000);
    }
    if (k % 50 == 40) {
      vm.pins[0].active_severity =
          vm.pins[0].active_severity == Severity::Danger ? Severity::Ok : Severity::Danger;
      rig.screen->update(vm, rig.header, 1000);
    }
    rig.display.run_timers();
    for (int i = 0; i < 40; ++i) (void)rig.screen->prepare_step();  // a device slice's worth
    // A second thread works in real time, which the simulated clock outruns: give it about a
    // tick's worth of its own (on the panel a ring's set takes well under one heat interval).
    for (int i = 0; worker != nullptr && i < 20000 && rig.screen->prepare_step(); ++i) {
      std::this_thread::yield();
    }
    ok = ok && rig.screen->verify_pulse_frames(&why);
    rig.screen->show_due_frames(presenter);
    ok = ok && rig.screen->verify_pulse_frames(&why);
    ok = ok && rig.screen->pulse_canary_failures() == 0;
    if (k % 3 == 0) rig.display.render();  // LVGL reads the descriptors of fallen-back tiles
    if (!ok) break;
  }
  INFO("first problem: " << std::string(why) << " at " << t << " ms");
  CHECK(ok);
  CHECK(presenter.calls > 100);
  CHECK(presenter.uncomposed == 0);
  const PulseCounters c = rig.screen->pulse_counters();
  MESSAGE("divisor " << c.frame_divisor << ", " << presenter.calls << " frames handed over, "
                     << c.not_ready << " not ready; sets built " << c.sets_built << ", discarded "
                     << c.sets_discarded);
  if (divisor > 1 || memory > 8U * 1024U * 1024U) CHECK(c.frame_divisor == divisor);
  CHECK(c.not_ready == 0);  // every index the clock asks for exists in its set
}

}  // namespace

TEST_CASE("every shown pulse frame is a whole composed frame, at every rate and through changes") {
  for (std::uint32_t divisor : {1U, 2U, 4U, 8U}) walk_pulses(64U * 1024U * 1024U, divisor);
  // Memory pressure: rings take memory from outlines, which wait and come back.
  walk_pulses(1536U * 1024U, 1U);  // the divisor is memory's choice here
}

TEST_CASE("the rate ladder takes 4/3 between /1 and /2, and every 4/3 frame is whole") {
  // The needs at every step, from a Screen with memory to spare; then a budget halfway between
  // the 4/3 step's need and the full rate's: the ladder must stop at 4/3 (36 ring frames, 44 ms),
  // not fall to /2 (D-053's ladder, amended).
  std::array<std::size_t, 5> need{};
  {
    Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
    ViewModel vm = test::temperature_vm(rig.config);
    vm.pins[0].active_value = 33.0;
    vm.pins[0].active_severity = Severity::Danger;
    vm.rooms[0].pulse = Severity::Danger;
    rig.show(vm);
    need = rig.screen->pulse_counters().need_bytes;
    REQUIRE(rig.screen->pulse_counters().frame_rate3 == 3);
  }
  REQUIRE(need[0] > need[1]);
  REQUIRE(need[1] > need[2]);
  const std::size_t budget = (need[0] + need[1]) / 2;
  Rig rig(test::small_config(), budget, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  vm.rooms[0].pulse = Severity::Danger;
  rig.show(vm);
  const PulseCounters c = rig.screen->pulse_counters();
  CHECK(c.frame_rate3 == 4);
  CHECK(c.frame_divisor == 1);
  CHECK(c.tile_bytes <= need[1]);  // what it holds is inside what the step was judged by
  // A whole cycle at 4/3: 36 distinct ring frames, each a whole composed frame of a complete set.
  rig.screen->set_frames_deferred(true);
  ReadingPresenter presenter;
  std::set<const std::uint8_t*> frames;
  const char* why = "";
  bool ok = true;
  for (std::uint32_t t = 0; t <= 1584; t += 4) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter);
    ok = ok && rig.screen->verify_pulse_frames(&why);
    const std::vector<lv_obj_t*> pieces = rig.screen->pulse_ring_pieces(0);
    const auto* dsc = pieces.empty()
                          ? nullptr
                          : static_cast<const lv_image_dsc_t*>(lv_image_get_src(pieces.front()));
    if (dsc != nullptr && dsc->data != nullptr) frames.insert(dsc->data);
  }
  INFO(why);
  CHECK(ok);
  CHECK(frames.size() == 36);
  CHECK(rig.screen->pulse_counters().not_ready == 0);  // every index the clock asks for exists
}

TEST_CASE("worker: every shown pulse frame is whole when sets are built on a second thread") {
  // The same walk, with tables and frames composed on a real thread while the main loop keeps
  // capturing, changing and showing: changes land while sets are out (cancelled, or discarded by
  // generation), and every check after every step still holds. ThreadSanitizer runs it in CI.
  ThreadWorker worker;
  for (std::uint32_t divisor : {1U, 4U}) walk_pulses(64U * 1024U * 1024U, divisor, &worker);
  walk_pulses(1536U * 1024U, 1U, &worker);
}

namespace {

struct MutexBusLock final : BusLock {
  std::mutex m;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
};

/// Reads every pixel of every push (from the presenter thread) and counts frames never composed.
struct ThreadReadingPresenter final : Presenter {
  std::atomic<std::uint64_t> calls{0}, uncomposed{0};
  bool present(int, int, const View565& tile) override {
    std::uint64_t bad = 0;
    for (int y = 0; y < tile.h; ++y) {
      for (int x = 0; x < tile.w; ++x) {
        bad += tile.px[static_cast<std::size_t>(y * tile.stride + x)] == 0xF81FU ? 1U : 0U;
      }
    }
    uncomposed.store(uncomposed.load() + bad);
    calls.store(calls.load() + 1);
    return true;
  }
};

}  // namespace

TEST_CASE("worker: pulse frames pushed from a presenter thread while sets are built and freed") {
  // D-082's three roles on the host: sets composed on a worker thread, the main loop changing
  // the scene and admitting pieces, and a frame player pushing from a third thread under a real
  // mutex. Every push must read a whole composed frame of a live set; ThreadSanitizer runs it.
  MutexBusLock lock;
  PresentTable table(lock);
  ThreadWorker worker;
  Rig rig(test::small_config(), 64U * 1024U * 1024U, 1, &worker, &table);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  vm.rooms[0].pulse = Severity::Danger;
  vm.rooms[1].pulse = Severity::Danger;
  vm.rooms[2].pulse = Severity::Warn;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  ThreadReadingPresenter presenter;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  std::atomic<bool> stop{false};
  std::atomic<std::uint32_t> clock{0};
  std::thread presenter_task([&] {
    while (!stop.load()) {
      player.tick(clock.load());
      std::this_thread::yield();
    }
  });
  const char* why = "";
  bool ok = true;
  int waypoints = 0, acked = 0;
  std::uint32_t t = 0;
  for (std::size_t k = 0; t < 12000 && ok; ++k) {
    t += 16;
    rig.display.set_time_ms(t);
    clock.store(t);
    if (k % 50 == 10) rig.new_heat();  // every set rebuilt, the old ones freed
    if (k % 50 == 25) {
      vm.pins[1].active_severity =
          vm.pins[1].active_severity == Severity::Danger ? Severity::Ok : Severity::Danger;
      vm.rooms[2].pulse = vm.rooms[2].pulse == Severity::Ok ? Severity::Warn : Severity::Ok;
      rig.screen->update(vm, rig.header, 1000);
    }
    rig.display.run_timers();
    for (int i = 0; i < 20000 && rig.screen->prepare_step(); ++i) std::this_thread::yield();
    rig.screen->show_due_frames(presenter);
    ok = rig.screen->verify_pulse_frames(&why) && rig.screen->pulse_canary_failures() == 0;
    if (k % 5 == 0) {
      // A waypoint, so the player's progress is checked rather than hoped for: with a piece
      // admitted, the player's clock moves 66 ms past this step's (a new frame for every ring
      // and outline piece, whatever it last pushed), and the main loop waits, bounded, for the
      // player to push one. Nothing in the table changes meanwhile.
      bool any = false;
      for (std::size_t s = 0; s < table.slots() && !any; ++s) any = table.published(s);
      if (any) {
        ++waypoints;
        const FramePlayer::Stats before = player.stats();
        clock.store(t + 66);
        // After one timeout the rest do not wait: a stuck player fails in seconds, not hours.
        const auto give_up = std::chrono::steady_clock::now() +
                             std::chrono::seconds(acked == waypoints - 1 ? 10 : 0);
        bool pushed = false;
        do {
          const FramePlayer::Stats now = player.stats();
          pushed = now.pushes > before.pushes && now.ticks - before.ticks >= 2U;
          if (!pushed) std::this_thread::yield();
        } while (!pushed && std::chrono::steady_clock::now() < give_up);
        acked += pushed ? 1 : 0;
      }
    }
    if (k % 3 == 0) rig.display.render();
  }
  stop.store(true);
  presenter_task.join();
  INFO("first problem: " << std::string(why) << " at " << t << " ms");
  CHECK(ok);
  MESSAGE("player pushes " << presenter.calls.load() << ", restarts " << player.stats().restarts
                           << ", waypoints " << waypoints << ", acknowledged " << acked);
  CHECK(waypoints >= 50);
  CHECK(acked == waypoints);  // at every waypoint the player pushed from the table
  // The player's own pushes, apart from anything the main loop presented itself: at least one
  // per waypoint, whatever the scheduler did between them.
  CHECK(player.stats().pushes >= static_cast<std::uint32_t>(waypoints));
  CHECK(presenter.uncomposed.load() == 0);
}

namespace {

/// A threaded worker whose "thread" is the test: jobs run only when run_all() is called, so the
/// test decides exactly what the main loop does while a job is out.
class ManualWorker final : public Worker {
 public:
  ManualWorker() : Worker(true, nullptr, 0) {}
  void run_all() { run_pending(); }
};

}  // namespace

TEST_CASE("a set whose tile changes while it is out is discarded, never adopted") {
  ManualWorker worker;
  Rig rig(test::small_config(), 64U * 1024U * 1024U, 1, &worker);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  // The map bake first (no worker involved), so the next steps are the ring's.
  for (int i = 0; i < 1000 && !rig.screen->bake_ready(); ++i) (void)rig.screen->prepare_step();
  REQUIRE(rig.screen->bake_ready());
  rig.screen->update(vm, rig.header, 1000);
  auto go_out = [&] {
    // Two captures on the main loop, then the job goes out; it stays out until the test runs it.
    CHECK(rig.screen->prepare_step());
    CHECK(rig.screen->prepare_step());
    CHECK(rig.screen->prepare_step());  // out: busy, nothing adopted
  };
  const char* why = "";

  // 1. Cancelled while out: the map changes before the worker gets to it. It comes back
  //    unfinished at the next poll, is freed, and the tile is built again from new captures.
  go_out();
  CHECK(rig.screen->pulse_counters().rings_shown == 0);
  CHECK(rig.screen->pulse_counters().tile_bytes > 0);  // what the job holds is still counted
  rig.screen->invalidate_heat();
  worker.run_all();
  (void)rig.screen->prepare_step();
  PulseCounters c = rig.screen->pulse_counters();
  CHECK(c.sets_discarded == 1);
  CHECK(c.sets_built == 0);
  CHECK(c.rings_shown == 0);

  // 2. Finished, then stale: the worker builds the whole set, and the map changes before the
  //    main loop polls it back. It ran to the end but for the old captures: by its generation it
  //    is thrown away, not adopted.
  for (int i = 0; i < 4 && !worker.busy(WorkLane::Sprites); ++i) (void)rig.screen->prepare_step();
  REQUIRE(worker.busy(WorkLane::Sprites));
  worker.run_all();  // complete
  rig.screen->invalidate_heat();
  (void)rig.screen->prepare_step();
  c = rig.screen->pulse_counters();
  CHECK(c.sets_discarded == 2);
  CHECK(c.sets_built == 0);
  CHECK(c.rings_shown == 0);

  // 3. Left alone, the next one is adopted.
  for (int i = 0; i < 50 && c.rings_shown == 0; ++i) {
    (void)rig.screen->prepare_step();
    worker.run_all();
    c = rig.screen->pulse_counters();
  }
  CHECK(c.sets_built == 1);
  CHECK(c.rings_shown == 1);
  bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);

  // 4. A pause drops the set being built; resumed, it is built whole.
  vm.rooms[0].pulse = Severity::Danger;
  rig.screen->update(vm, rig.header, 1000);
  for (int i = 0; i < 4 && !worker.busy(WorkLane::Sprites); ++i) (void)rig.screen->prepare_step();
  REQUIRE(worker.busy(WorkLane::Sprites));
  rig.screen->set_sprite_builds_paused(true);
  worker.run_all();
  (void)rig.screen->prepare_step();
  c = rig.screen->pulse_counters();
  CHECK(c.sets_discarded == 3);
  CHECK(c.rooms_animated == 0);
  rig.screen->set_sprite_builds_paused(false);
  for (int i = 0; i < 400 && rig.screen->prepare_step(); ++i) worker.run_all();
  CHECK(rig.screen->pulse_counters().rooms_animated == 1);
  ok = rig.screen->verify_pulse_frames(&why);
  CHECK(ok);
}

TEST_CASE("a sprite job out on the worker when a takeover opens is cancelled, not finished") {
  // D-083: nothing is composed under a takeover. A job already handed to the worker is asked to
  // stop when the takeover opens (as a pause does), comes back unfinished after the close, is
  // discarded, and the tile is built again from fresh captures.
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  ManualWorker worker;
  Rig rig(c, 64U * 1024U * 1024U, 1, &worker);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  for (int i = 0; i < 1000 && !rig.screen->bake_ready(); ++i) (void)rig.screen->prepare_step();
  REQUIRE(rig.screen->bake_ready());
  rig.screen->update(vm, rig.header, 1000);
  for (int i = 0; i < 4 && !worker.busy(WorkLane::Sprites); ++i) (void)rig.screen->prepare_step();
  REQUIRE(worker.busy(WorkLane::Sprites));  // out: the worker has it
  ViewModel open = vm;
  OverlayView ov;
  ov.pin_index = 1;
  open.overlay = ov;
  rig.screen->update(open, rig.header, 1000);
  const Worker::Stats before = worker.stats();
  worker.run_all();  // the worker's turn, under the takeover
  CHECK(worker.stats().cancelled == before.cancelled + 1);
  CHECK(worker.stats().completed == before.completed);
  rig.screen->update(vm, rig.header, 1000);  // closed
  PulseCounters p = rig.screen->pulse_counters();
  for (int i = 0; i < 400 && p.rings_shown == 0; ++i) {
    (void)rig.screen->prepare_step();
    worker.run_all();
    p = rig.screen->pulse_counters();
  }
  CHECK(p.sets_discarded == 1);
  CHECK(p.sets_built == 1);
  CHECK(p.rings_shown == 1);
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

TEST_CASE("pulse sprites stay inside their memory budget while frames are recomposed") {
  // The old set keeps playing while its replacement is composed: both must fit, at every budget.
  for (std::size_t budget : {256U * 1024U, 400U * 1024U, 700U * 1024U, 1200U * 1024U}) {
    CAPTURE(budget);
    Rig rig(test::small_config(), budget, 1);
    ViewModel vm = test::temperature_vm(rig.config);
    vm.pins[0].active_value = 33.0;
    vm.pins[0].active_severity = Severity::Danger;
    vm.rooms[0].pulse = Severity::Danger;
    vm.rooms[1].pulse = Severity::Warn;
    std::size_t peak = 0;
    rig.screen->update(vm, rig.header, 1000);
    for (int round = 0; round < 3; ++round) {
      while (rig.screen->prepare_step()) {
        peak = std::max(peak, rig.screen->pulse_counters().tile_bytes);
      }
      peak = std::max(peak, rig.screen->pulse_counters().tile_bytes);
      rig.new_heat();  // every tile recomposed, the old sets kept meanwhile
      rig.display.set_time_ms(static_cast<std::uint32_t>(100 * (round + 1)));
      rig.display.run_timers();
    }
    MESSAGE("budget " << budget << ", peak " << peak);
    if (budget >= 700U * 1024U) CHECK(peak > 0);  // something was admitted to measure
    CHECK(peak <= budget);
  }
}

TEST_CASE("fallback invalidations stay under LVGL's area limit until a refresh") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  for (auto& r : vm.rooms) r.pulse = Severity::Danger;  // dozens of outline cells
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  rig.display.render();
  NoPresenter none;  // every frame falls back
  lv_display_t* disp = rig.display.display();
  std::uint32_t most = 0;
  bool whole = false;
  for (std::uint32_t t = 16; t <= 1600; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    // The main loop drains the queue on every pass, several times between two refreshes.
    for (int pass = 0; pass < 3; ++pass) {
      Screen::ShownFrames tally;
      rig.screen->show_due_frames(none, &tally);
      most = std::max(most, disp->inv_p);
      const lv_area_t& a = disp->inv_areas[0];
      whole = whole || (disp->inv_p == 1 && a.x1 == 0 && a.y1 == 0 && a.x2 == 1279 && a.y2 == 799);
    }
    rig.display.render();
  }
  MESSAGE("most invalidated areas before a refresh: " << most);
  CHECK(most > 0);
  CHECK(most <= 20);
  CHECK_FALSE(whole);  // LVGL never gave up and repainted the whole screen
}

TEST_CASE("a held press is never captured into a pulse sprite") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;  // pin 0's ring tile holds the press ring's area
  rig.show(vm);
  const std::int32_t x = 40 + 216, y = 76 + 180;  // pin 0
  rig.display.render();
  const std::vector<std::uint16_t> before = rig.display.framebuffer();
  // Pressed and held while the sprites are recaptured (a new heat image under them).
  rig.display.press(x, y);
  rig.screen->invalidate_heat();
  while (rig.screen->prepare_step()) {
  }
  rig.display.release();
  rig.display.render();
  // Released: the ring tile shows no trace of the press ring (same frame time as before).
  const std::vector<std::uint16_t>& after = rig.display.framebuffer();
  int differ = 0;
  for (std::int32_t yy = y - 40; yy <= y + 40; ++yy) {
    for (std::int32_t xx = x - 40; xx <= x + 40; ++xx) {
      const auto i = static_cast<std::size_t>(yy) * 1280U + static_cast<std::size_t>(xx);
      differ += before[i] != after[i] ? 1 : 0;
    }
  }
  CHECK(differ == 0);
}

namespace {

struct CountingPresenter final : Presenter {
  int calls = 0;
  bool present(int, int, const View565& tile) override {
    ++calls;
    return tile.px != nullptr;
  }
};

}  // namespace

namespace {

// A ring pulsing on a Rig with a present table, run until its pieces are admitted. Returns a
// published slot whose piece is the ring's, or table.slots() when none was admitted.
std::size_t admit_ring(Rig& rig, PresentTable& table, Presenter& presenter, std::uint32_t& t) {
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  rig.display.render();
  for (; t <= 400; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter);
  }
  for (std::size_t s = 0; s < table.slots(); ++s) {
    if (table.published(s)) return s;
  }
  return table.slots();
}

bool meets(const AnimPiece& p, const lv_area_t& a) {
  return p.x <= a.x2 && a.x1 < p.x + p.w && p.y <= a.y2 && a.y1 < p.y + p.h;
}

}  // namespace

TEST_CASE("frames listed before deferral is turned off are invalidated, never admitted again") {
  // Deferred, the pulse clock lists every changed frame for show_due_frames(). Turned off, LVGL
  // owns presentation: what was listed meanwhile must go to LVGL (descriptor moved, tile
  // invalidated), not to the table, or the player would push again (review, round 3).
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  CountingPresenter presenter;
  std::uint32_t t = 0;
  REQUIRE(admit_ring(rig, table, presenter, t) < table.slots());
  // The clock moves on: admitted pieces' frames are listed again, waiting for the next call.
  rig.display.set_time_ms(t + 100);
  rig.display.run_timers();
  rig.screen->set_frames_deferred(false);
  rig.screen->show_due_frames(presenter);
  std::size_t published = 0;
  for (std::size_t s = 0; s < table.slots(); ++s) published += table.published(s) ? 1U : 0U;
  CHECK(published == 0);
  // And the tile shows the frame its clock chose: descriptor and the layer's own check agree.
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

TEST_CASE("a Screen moved after it was built admits no piece at its old position") {
  // The library never moves its tree, and an embedder must not move the Screen's parent (the
  // captures and pieces are in display coordinates from construction). If one does, the guard
  // stops the present path: nothing stays or becomes admitted, frames fall back to LVGL.
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  CountingPresenter presenter;
  std::uint32_t t = 0;
  REQUIRE(admit_ring(rig, table, presenter, t) < table.slots());  // admitted before the move
  lv_obj_set_pos(rig.w().root, 8, 0);
  lv_obj_update_layout(rig.w().root);
  std::size_t published = 0;
  Screen::ShownFrames tally;
  for (std::uint32_t end = t + 400; t <= end; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
    for (std::size_t s = 0; s < table.slots(); ++s) published += table.published(s) ? 1U : 0U;
    rig.display.render();
  }
  CHECK(tally.invalidated > 0);  // frames were due, and went to LVGL
  CHECK(tally.admitted == 0);
  CHECK(published == 0);
}

namespace {
/// Takes nothing: every piece must be drawn by LVGL.
struct RefusingPresenter final : Presenter {
  bool present(int, int, const View565&) override { return false; }
  bool accepts(int, int, int, int) const override { return false; }
};
}  // namespace

TEST_CASE("a piece refused as partly covered is not checked again until something changes there") {
  // A box drawn after the ring covers part of it, and the presenter takes nothing: the piece is
  // refused and drawn by LVGL with each frame, but its check (a walk of the object tree) runs
  // once, not once a frame; a change over it (the box moving) has it checked again.
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  lv_obj_update_layout(rig.w().root);
  lv_area_t ring;
  lv_obj_get_coords(rig.w().pin_pulse[0], &ring);
  lv_obj_t* card = lv_obj_create(rig.w().root);  // after the map: drawn over the ring
  lv_obj_remove_style_all(card);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_pos(card, ring.x1 + 20, ring.y1 + 20);  // over its lower right part
  lv_obj_set_size(card, 300, 300);
  rig.display.render();
  RefusingPresenter presenter;
  Screen::ShownFrames tally;
  std::uint32_t t = 0;
  for (; t <= 1600; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
  }
  MESSAGE("checks " << tally.checks << ", fallbacks " << tally.invalidated);
  CHECK(tally.invalidated > 20);  // drawn by LVGL, frame after frame
  CHECK(tally.checks <= 2);       // checked once (twice if the first frame raced the box)
  // The box moves away: the change over the piece has it checked again, and it is shown whole.
  const std::uint32_t checks = tally.checks;
  lv_obj_set_pos(card, 1000, 700);
  for (const std::uint32_t end = t + 400; t <= end; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
  }
  CHECK(tally.checks > checks);
  rig.display.render();
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
  lv_obj_delete(card);
}

TEST_CASE("in LVGL's full-refresh mode an invalidation still revokes, and clears refusals") {
  // ESPHome's `full_refresh: true` puts LVGL in FULL render mode, where lv_inv_area() sends no
  // LV_EVENT_INVALIDATE_AREA (it queues the whole screen and sends LV_EVENT_REFR_REQUEST). Every
  // rule D-082 hangs on an invalidation must still hold there: a refused piece is checked again
  // once what covered it goes (here a box hidden, as the press marker is on release), and an
  // admitted piece is revoked at the invalidation, not only when the refresh starts.
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  rig.display.use_full_refresh();
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  lv_obj_update_layout(rig.w().root);
  lv_area_t ring;
  lv_obj_get_coords(rig.w().pin_pulse[0], &ring);
  lv_obj_t* card = lv_obj_create(rig.w().root);  // after the map: drawn over the ring
  lv_obj_remove_style_all(card);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_pos(card, ring.x1 + 20, ring.y1 + 20);
  lv_obj_set_size(card, 300, 300);
  rig.display.render();
  RefusingPresenter refusing;
  Screen::ShownFrames tally;
  std::uint32_t t = 0;
  for (; t <= 800; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(refusing, &tally);
  }
  REQUIRE(tally.checks >= 1);
  REQUIRE(tally.checks <= 2);  // refused once, not checked frame after frame
  const std::uint32_t checks = tally.checks;
  lv_obj_set_hidden(card, true);  // what covered it goes: an invalidation, in FULL mode
  CountingPresenter counting;
  for (const std::uint32_t end = t + 400; t <= end; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(counting, &tally);
  }
  CHECK(tally.checks > checks);  // checked again, and now admitted
  std::size_t admitted = table.slots();
  for (std::size_t s = 0; s < table.slots(); ++s) {
    if (table.published(s)) {
      admitted = s;
      break;
    }
  }
  REQUIRE(admitted < table.slots());
  // An invalidation anywhere repaints the whole screen in FULL mode: it revokes at once.
  const lv_area_t far{1200, 760, 1279, 799};
  lv_inv_area(rig.display.display(), &far);
  CHECK_FALSE(table.published(admitted));
  lv_obj_delete(card);
}

TEST_CASE("opening a takeover revokes every admitted piece itself, without LVGL's events") {
  // D-083: the player pushes nothing while a takeover is open. The Screen revokes the table when
  // the takeover opens, not by way of the card's invalidation: LVGL sends no invalidation event
  // in some modes (FULL) or at all (invalidation disabled, as here, which isolates this path from
  // both display callbacks).
  Config c = test::small_config();
  c.detail.presentation = DetailPresentation::Takeover;
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(c, 0, 1, nullptr, &table);
  CountingPresenter presenter;
  std::uint32_t t = 0;
  const std::size_t slot = admit_ring(rig, table, presenter, t);
  REQUIRE(slot < table.slots());
  ViewModel open = test::temperature_vm(rig.config);
  open.pins[0].active_value = 33.0;
  open.pins[0].active_severity = Severity::Danger;
  OverlayView ov;
  ov.pin_index = 1;
  open.overlay = ov;
  lv_display_t* disp = rig.display.display();
  lv_display_enable_invalidation(disp, false);
  rig.screen->update(open, rig.header, 1000);
  for (std::size_t s = 0; s < table.slots(); ++s) CHECK_FALSE(table.published(s));
  lv_display_enable_invalidation(disp, true);
}

TEST_CASE("an LVGL invalidation touching an admitted piece revokes it; one elsewhere does not") {
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  CountingPresenter presenter;
  std::uint32_t t = 0;
  const std::size_t slot = admit_ring(rig, table, presenter, t);
  REQUIRE(slot < table.slots());
  const AnimPiece p = table.piece(slot);
  lv_display_t* disp = rig.display.display();
  // Far from the piece: it stays admitted (the positive control for the probe below).
  const lv_area_t far{1200, 760, 1279, 799};
  REQUIRE_FALSE(meets(p, far));
  lv_inv_area(disp, &far);
  CHECK(table.published(slot));
  // One pixel of the piece: revoked at once, before any refresh draws there.
  const lv_area_t touch{p.x + p.w - 1, p.y, p.x + p.w + 20, p.y + 3};
  lv_inv_area(disp, &touch);
  CHECK_FALSE(table.published(slot));
}

TEST_CASE(
    "an admitted piece inside an area LVGL joined for its refresh is revoked before it draws") {
  // Two invalidations that each miss the piece, placed so LVGL joins them into one rectangle
  // that covers it (joined area smaller than the two together): the refresh repaints the piece
  // from LVGL's own frame, so it must not stay admitted.
  NoBusLock lock;
  PresentTable table(lock);
  Rig rig(test::small_config(), 0, 1, nullptr, &table);
  CountingPresenter presenter;
  std::uint32_t t = 0;
  const std::size_t slot = admit_ring(rig, table, presenter, t);
  REQUIRE(slot < table.slots());
  const AnimPiece p = table.piece(slot);
  constexpr std::int32_t kArm = 300;
  // Arms towards the side with room: a horizontal band past one end of the piece's rows and a
  // vertical band past one side of its columns, meeting in the corner beyond both.
  const bool left = p.x >= kArm, up = p.y >= kArm;
  const std::int32_t cx = left ? p.x - kArm : p.x + p.w;  // the far corner's x range
  const std::int32_t cx2 = left ? p.x - 1 : p.x + p.w + kArm - 1;
  const std::int32_t cy = up ? p.y - kArm : p.y + p.h;
  const std::int32_t cy2 = up ? p.y - 1 : p.y + p.h + kArm - 1;
  const lv_area_t band_h{std::min(cx, p.x), cy, std::max(cx2, p.x + p.w - 1), cy2};
  const lv_area_t band_v{cx, std::min(cy, p.y), cx2, std::max(cy2, p.y + p.h - 1)};
  REQUIRE_FALSE(meets(p, band_h));
  REQUIRE_FALSE(meets(p, band_v));
  lv_display_t* disp = rig.display.display();
  lv_inv_area(disp, &band_h);
  lv_inv_area(disp, &band_v);
  REQUIRE(table.published(slot));  // neither invalidation touched it
  REQUIRE(disp->inv_p >= 2);
  lv_refr_now(disp);  // LVGL joins the two and repaints the joined rectangle (no other area)
  CHECK_FALSE(table.published(slot));
}

TEST_CASE("a present table the Screen cannot finish setting up is released, not left half made") {
  // The table's own reservation succeeds, then the Screen's planning buffers are refused: the
  // Screen must not keep a table it will never admit into, and must leave it empty, so the
  // embedder sees no slots and starts no player (a player owning the presenter would refuse
  // every frame the Screen then presents itself).
  std::size_t slots = 0;
  {
    NoBusLock lock;
    PresentTable table(lock);
    Rig rig(test::small_config(), 0, 1, nullptr, &table);
    slots = table.slots();
  }
  REQUIRE(slots > 0);
  struct RefusePlanRects final : BulkMemory {
    std::size_t refuse_bytes = 0;
    std::size_t refused = 0;
    void* allocate(std::size_t bytes, std::size_t align) override {
      if (bytes == refuse_bytes) {
        ++refused;
        return nullptr;
      }
      return system_bulk_memory().allocate(bytes, align);
    }
    void deallocate(void* p, std::size_t bytes) override {
      system_bulk_memory().deallocate(p, bytes);
    }
  } mem;
  mem.refuse_bytes = slots * sizeof(PlanRect);
  REQUIRE(set_bulk_memory(&mem));
  {
    NoBusLock lock;
    PresentTable table(lock);
    Rig rig(test::small_config(), 0, 1, nullptr, &table);
    CHECK(mem.refused >= 1);
    CHECK(table.slots() == 0);
    // Frames then take the path without a table: presented one by one, as before D-082.
    CountingPresenter presenter;
    std::uint32_t t = 0;
    (void)admit_ring(rig, table, presenter, t);
    CHECK(presenter.calls > 0);
  }
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("a present table refused part way gives back the planner buffers it had taken") {
  std::size_t slots = 0;
  {
    NoBusLock lock;
    PresentTable table(lock);
    Rig rig(test::small_config(), 0, 1, nullptr, &table);
    slots = table.slots();
  }
  REQUIRE(slots > 0);
  // Refuses the third planner buffer (PlannedBatch per slot: a size nothing else asks for), after
  // the first two (PlanRect, slot index per slot) were granted; counts live blocks by size.
  struct RefuseThird final : BulkMemory {
    std::size_t refuse_bytes = 0, watch_bytes = 0;
    int refused = 0, live_watched = 0;
    void* allocate(std::size_t bytes, std::size_t align) override {
      if (bytes == refuse_bytes) {
        ++refused;
        return nullptr;
      }
      if (bytes == watch_bytes) ++live_watched;
      return system_bulk_memory().allocate(bytes, align);
    }
    void deallocate(void* p, std::size_t bytes) override {
      if (p != nullptr && bytes == watch_bytes) --live_watched;
      system_bulk_memory().deallocate(p, bytes);
    }
  } mem;
  mem.refuse_bytes = slots * sizeof(PlannedBatch);
  mem.watch_bytes = slots * sizeof(PlanRect);
  REQUIRE(set_bulk_memory(&mem));
  {
    NoBusLock lock;
    PresentTable table(lock);
    Rig rig(test::small_config(), 0, 1, nullptr, &table);
    CHECK(mem.refused >= 1);
    CHECK(table.slots() == 0);
    CHECK(mem.live_watched == 0);  // the PlanRect buffer went back with the rest
  }
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("deferred pulse frames are presented when nothing covers them, without invalidating") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  lv_display_add_event_cb(rig.display.display(), count_invalidation, LV_EVENT_INVALIDATE_AREA,
                          nullptr);
  rig.display.render();
  g_invalidated = 0;
  CountingPresenter presenter;
  Screen::ShownFrames tally;
  for (std::uint32_t t = 0; t <= 1600; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
  }
  MESSAGE("presented " << tally.presented << ", fell back " << tally.invalidated);
  CHECK(tally.presented >= 10);  // a ring's frames, straight to the panel
  CHECK(presenter.calls == static_cast<int>(tally.presented));
  CHECK(tally.invalidated == 0);
  CHECK(g_invalidated == 0);  // and LVGL was asked to repaint nothing

  // A presenter that refuses: every frame falls back to an invalidation, so none is lost.
  NoPresenter none;
  Screen::ShownFrames refused;
  for (std::uint32_t t = 1616; t <= 2400; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(none, &refused);
  }
  CHECK(refused.presented == 0);
  CHECK(refused.invalidated >= 10);
  CHECK(g_invalidated > 0);
}

namespace {

// A clock that moves one microsecond every time it is read, so each timed span reads 1 us.
std::uint32_t g_fake_us = 0;
std::uint32_t fake_micros() {
  return ++g_fake_us;
}

}  // namespace

TEST_CASE("showing due frames counts and times every check and push for the perf log") {
  Rig rig;
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  rig.screen.reset();  // a Screen with a clock, on the same display
  rig.micros = fake_micros;
  rig.init();
  rig.show(vm);
  rig.screen->set_frames_deferred(true);
  rig.display.render();
  CountingPresenter presenter;
  Screen::ShownFrames tally;
  for (std::uint32_t t = 0; t <= 1600; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
  }
  REQUIRE(tally.presented >= 10);
  // One check per frame shown either way; each check and each push timed (1 us on this clock).
  CHECK(tally.checks == tally.presented + tally.invalidated);
  CHECK(tally.check_us == tally.checks);
  CHECK(tally.present_us == static_cast<std::uint64_t>(presenter.calls));
  const ScreenWidgets& w = rig.w();
  const std::uint64_t ring_px = static_cast<std::uint64_t>(lv_obj_get_width(w.pin_pulse[0])) *
                                static_cast<std::uint64_t>(lv_obj_get_height(w.pin_pulse[0]));
  CHECK(tally.presented_px == ring_px * tally.presented);
  CHECK(tally.elapsed_us > tally.check_us + tally.present_us);

  // A presenter that refuses: still checked and timed, nothing counted as pushed.
  NoPresenter none;
  Screen::ShownFrames refused;
  for (std::uint32_t t = 1616; t <= 2400; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(none, &refused);
  }
  CHECK(refused.checks >= 10);
  CHECK(refused.presented_px == 0);
  CHECK(refused.present_us == refused.checks);  // refused calls are timed too
}

namespace {

/// The system heap behind a switch: while `refuse` is set every allocation is refused, as a full
/// PSRAM would refuse it on the panel.
struct SwitchedMemory final : BulkMemory {
  bool refuse = false;
  std::size_t refused = 0;
  void* allocate(std::size_t bytes, std::size_t align) override {
    if (refuse) {
      ++refused;
      return nullptr;
    }
    return system_bulk_memory().allocate(bytes, align);
  }
  void deallocate(void* p, std::size_t bytes) override {
    system_bulk_memory().deallocate(p, bytes);
  }
};

}  // namespace

namespace {

/// The system heap, checking at every free that no piece admitted to `table` points into the
/// block being freed (D-082: a piece is revoked before its frames go).
struct TableGuardMemory final : BulkMemory {
  PresentTable* table = nullptr;
  std::size_t violations = 0;
  void* allocate(std::size_t bytes, std::size_t align) override {
    return system_bulk_memory().allocate(bytes, align);
  }
  void deallocate(void* p, std::size_t bytes) override {
    if (table != nullptr && p != nullptr) {
      const auto* lo = static_cast<const std::uint8_t*>(p);
      for (std::size_t s = 0; s < table->slots(); ++s) {
        if (!table->published(s)) continue;
        const auto* at = reinterpret_cast<const std::uint8_t*>(table->piece(s).px);
        if (at >= lo && at < lo + bytes) ++violations;
      }
    }
    system_bulk_memory().deallocate(p, bytes);
  }
};

void walk_admitted(std::size_t memory) {
  CAPTURE(memory);
  TableGuardMemory mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    NoBusLock lock;
    PresentTable table(lock);
    mem.table = &table;
    {  // the Screen goes while the guard still watches: its destructor frees every set
      Rig rig(test::small_config(), memory, 1, nullptr, &table);
      ViewModel vm = test::temperature_vm(rig.config);
      vm.pins[0].active_value = 33.0;
      vm.pins[0].active_severity = Severity::Danger;
      vm.rooms[0].pulse = Severity::Danger;
      vm.rooms[1].pulse = Severity::Danger;
      vm.rooms[2].pulse = Severity::Warn;
      rig.show(vm);
      rig.screen->set_frames_deferred(true);
      CountingPresenter presenter;  // accepts every block: pieces are admitted
      Screen::ShownFrames tally;
      std::uint32_t t = 0;
      for (std::size_t k = 0; t < 20000; ++k) {
        t += 16;
        rig.display.set_time_ms(t);
        if (k % 50 == 10) rig.new_heat();
        if (k % 50 == 20) {
          vm.rooms[1].pulse = vm.rooms[1].pulse == Severity::Ok ? Severity::Danger : Severity::Ok;
          rig.screen->update(vm, rig.header, 1000);
        }
        if (k % 50 == 30 || k % 50 == 40) {
          Severity& s = vm.pins[k % 50 == 30 ? 1 : 0].active_severity;
          s = s == Severity::Danger ? Severity::Ok : Severity::Danger;
          rig.screen->update(vm, rig.header, 1000);
        }
        rig.display.run_timers();
        for (int i = 0; i < 40; ++i) (void)rig.screen->prepare_step();
        rig.screen->show_due_frames(presenter, &tally);
        if (k % 3 == 0) rig.display.render();
      }
      MESSAGE("admitted " << tally.admitted << ", sets built "
                          << rig.screen->pulse_counters().sets_built);
      CHECK(tally.admitted > 20);
      CHECK(rig.screen->pulse_counters().sets_built > 20);
    }
    CHECK(mem.violations == 0);
    mem.table = nullptr;  // before the table's own buffers go
  }
  REQUIRE(set_bulk_memory(nullptr));
}

}  // namespace

TEST_CASE("an admitted piece's frames are never freed while it is admitted") {
  walk_admitted(64U * 1024U * 1024U);
  walk_admitted(1536U * 1024U);  // memory pressure: rates change, sets are given up
}

TEST_CASE("sprite buffers the memory port refuses stop the animation, never break a frame") {
  SwitchedMemory mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
    ViewModel vm = test::temperature_vm(rig.config);
    vm.pins[0].active_value = 33.0;
    vm.pins[0].active_severity = Severity::Danger;
    vm.rooms[0].pulse = Severity::Danger;
    rig.show(vm);
    REQUIRE(rig.screen->pulse_counters().rings_shown == 1);
    REQUIRE(rig.screen->pulse_counters().alloc_failures == 0);
    const char* why = "";

    // Everything under the sprites changes while the port refuses: preparation ends (no tile
    // asks again at once), every tile steps aside, and no frame shown is anything but whole.
    mem.refuse = true;
    rig.new_heat();
    int steps = 0;
    while (rig.screen->prepare_step() && steps < 10000) ++steps;
    CHECK(steps < 10000);
    CHECK(mem.refused > 0);
    PulseCounters c = rig.screen->pulse_counters();
    CHECK(c.alloc_failures > 0);
    CHECK(c.rings_shown == 0);
    CHECK(c.rooms_animated == 0);
    rig.display.set_time_ms(500);
    rig.display.run_timers();
    rig.display.render();
    CHECK(rig.screen->verify_pulse_frames(&why));
    INFO(why);
    CHECK(rig.screen->pulse_canary_failures() == 0);

    // Memory again, and the next change under them brings the pulses back.
    mem.refuse = false;
    rig.new_heat();
    while (rig.screen->prepare_step()) {
    }
    c = rig.screen->pulse_counters();
    CHECK(c.rings_shown == 1);
    CHECK(c.rooms_animated == 1);
    CHECK(rig.screen->verify_pulse_frames(&why));
  }
  CHECK(bulk_stats().in_use == 0);
  REQUIRE(set_bulk_memory(nullptr));
}

namespace {

/// The system heap; while `refuse_small` is set it refuses every block under 512 bytes, the
/// size of the small containers a vector grows into, and passes pixel-sized ones.
struct SmallRefusingMemory final : BulkMemory {
  bool refuse_small = false;
  std::size_t refused = 0;
  void* allocate(std::size_t bytes, std::size_t align) override {
    if (refuse_small && bytes < 512) {
      ++refused;
      return nullptr;
    }
    return system_bulk_memory().allocate(bytes, align);
  }
  void deallocate(void* p, std::size_t bytes) override {
    system_bulk_memory().deallocate(p, bytes);
  }
};

}  // namespace

TEST_CASE("building pulse sprites never grows a container the port could refuse") {
  // A refused BulkVector growth aborts (memory.h), so the pulse layer's per-tile lists are
  // sized when it is built; building sprites afterwards allocates only pixel-sized buffers,
  // which fail softly.
  SmallRefusingMemory mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Config c = test::small_config();
    c.pins[1].position = MapPoint{0.25, 0.33};  // the fern's ring overlaps the west pin's
    feeds_temperature(c, {1, 3});
    Rig rig(c, 64U * 1024U * 1024U, 1);
    mem.refuse_small = true;
    ViewModel vm = test::temperature_vm(rig.config);
    for (std::size_t i : {0U, 1U, 3U}) {
      vm.pins[i].on_active_layer = true;
      vm.pins[i].active_value = 33.0;
      vm.pins[i].active_severity = Severity::Danger;
    }
    vm.rooms[0].pulse = Severity::Danger;
    vm.rooms[1].pulse = Severity::Warn;
    rig.show(vm);  // aborted in a ring's or a cell's list before they were sized up front
    const PulseCounters pc = rig.screen->pulse_counters();
    CHECK(pc.rings_shown == 3);
    CHECK(pc.rooms_animated == 2);
    CHECK(pc.alloc_failures == 0);
    CHECK(rig.screen->bake_ready());  // the bake's lists were taken before the port refused
    const char* why = "";
    CHECK(rig.screen->verify_pulse_frames(&why));
    INFO(why);
    // A ring and a room stop and start again: their lists keep what they were given.
    vm.pins[1].active_severity = Severity::Ok;
    vm.rooms[0].pulse = Severity::Ok;
    rig.show(vm);
    vm.pins[1].active_severity = Severity::Danger;
    vm.rooms[0].pulse = Severity::Danger;
    rig.show(vm);
    CHECK(rig.screen->pulse_counters().rings_shown == 3);
    CHECK(rig.screen->pulse_counters().rooms_animated == 2);
    CHECK(mem.refused == 0);
    mem.refuse_small = false;
  }
  CHECK(bulk_stats().in_use == 0);
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("a plant overlay opened with the port refusing small blocks falls back, never aborts") {
  // The round-cut overlay photo is made on first opening, long after start-up: its holder as
  // well as its pixels must fail softly.
  SmallRefusingMemory mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Rig rig;
    // The fern's photo at the overlay disc's size (128 px), so it would be cut round.
    rig.photos.pixels.assign(128U * 128U * 2U, 0x55);
    rig.photos.dsc.header.w = 128;
    rig.photos.dsc.header.h = 128;
    rig.photos.dsc.header.stride = 256;
    rig.photos.dsc.data_size = static_cast<std::uint32_t>(rig.photos.pixels.size());
    rig.photos.dsc.data = rig.photos.pixels.data();
    mem.refuse_small = true;
    ViewModel vm = test::temperature_vm(rig.config);
    OverlayView ov;
    ov.pin_index = 1;
    ov.rows.push_back(test::row(
        test::fresh(Role::Moisture, 0.5, Severity::Ok, default_band(Layer::Soil)), "%", 1000));
    vm.overlay = ov;
    rig.show(vm, 1000);  // aborted in make_bulk before the holder could fail softly
    CHECK(mem.refused > 0);
    CHECK(text(rig.w().overlay_title) == "Fern");
    // Without the 96 px round copy the 128 px photo would need scaling, which the panel cannot
    // do for RGB565: the disc shows the leaf rather than nothing.
    CHECK(rgb565_needing_transform(rig.w().overlay_card) == 0);
    mem.refuse_small = false;
    // The positive control: allowed, the round copy is made and shown at its own size.
    vm.overlay.reset();
    rig.show(vm, 1000);
    vm.overlay = ov;
    rig.show(vm, 1000);
    CHECK(rgb565_needing_transform(rig.w().overlay_card) == 0);
  }
  CHECK(bulk_stats().in_use == 0);
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("paused sprite builds start nothing; the sets already built keep playing") {
  Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  REQUIRE(rig.screen->pulse_counters().rings_shown == 1);
  const std::uint32_t captures = rig.screen->pulse_counters().captures;

  rig.screen->set_sprite_builds_paused(true);
  CHECK(rig.screen->pulse_counters().builds_paused);
  // A room starts pulsing while paused: nothing is captured for it, and the ring plays on.
  vm.rooms[0].pulse = Severity::Danger;
  rig.screen->update(vm, rig.header, 1000);
  CHECK_FALSE(rig.screen->prepare_step());
  CHECK(rig.screen->pulse_counters().captures == captures);
  CHECK(rig.screen->pulse_counters().rings_shown == 1);
  CHECK(rig.screen->pulse_counters().rooms_animated == 0);

  // A set half built when the pause comes is dropped, and built whole after it.
  rig.screen->set_sprite_builds_paused(false);
  CHECK(rig.screen->prepare_step());
  CHECK(rig.screen->prepare_step());
  rig.screen->set_sprite_builds_paused(true);
  CHECK_FALSE(rig.screen->prepare_step());
  rig.screen->set_sprite_builds_paused(false);
  while (rig.screen->prepare_step()) {
  }
  const PulseCounters c = rig.screen->pulse_counters();
  CHECK_FALSE(c.builds_paused);
  CHECK(c.rooms_animated == 1);
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

TEST_CASE("a room admitted while builds are paused does not take a playing ring's frames") {
  // Room for one ring at the full frame rate; a room outline as well needs a coarser rate, and
  // coarsening gives every set up. Paused, nothing could be rebuilt, so the ring would vanish.
  constexpr std::size_t kBudget = 4U * 1024U * 1024U;
  Rig rig(test::small_config(), kBudget, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].on_active_layer = true;
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  rig.show(vm);
  REQUIRE(rig.screen->pulse_counters().rings_shown == 1);
  REQUIRE(rig.screen->pulse_counters().frame_divisor == 1);

  rig.screen->set_sprite_builds_paused(true);
  vm.rooms[0].pulse = Severity::Danger;
  rig.screen->update(vm, rig.header, 1000);
  CHECK_FALSE(rig.screen->prepare_step());
  CHECK(rig.screen->pulse_counters().rings_shown == 1);  // still playing
  CHECK(rig.screen->pulse_counters().frame_divisor == 1);
  const char* why = "";
  CHECK(rig.screen->verify_pulse_frames(&why));
  INFO(why);

  // Resumed: the rate drops to fit both, and both are built.
  rig.screen->set_sprite_builds_paused(false);
  while (rig.screen->prepare_step()) {
  }
  const PulseCounters c = rig.screen->pulse_counters();
  CHECK(c.frame_rate3 > 3);
  CHECK(c.rings_shown == 1);
  CHECK(c.rooms_animated == 1);
  CHECK(c.tile_bytes <= kBudget);
  CHECK(rig.screen->verify_pulse_frames(&why));
}

TEST_CASE("a ring admitted from the waiting list is drawn into the tiles of rings it overlaps") {
  // Room for two rings, not three, at a fixed rate (min divisor 8: the rate never changes, so
  // nothing else recomposes every tile). The fern's ring overlaps the west pin's, so those two
  // need less than two rings far apart (D-085: the overlap is stored once): the budget is
  // exactly what two far apart need.
  Config c = test::small_config();
  c.pins[1].position = MapPoint{0.25, 0.33};
  feeds_temperature(c, {1, 3});
  auto danger_in = [](ViewModel& m, std::size_t i, bool on) {
    m.pins[i].on_active_layer = true;
    m.pins[i].active_value = 33.0;
    m.pins[i].active_severity = on ? Severity::Danger : Severity::Ok;
  };
  std::size_t budget = 0;
  {
    Rig probe(c, 64U * 1024U * 1024U, 8);
    ViewModel two = test::temperature_vm(probe.config);
    danger_in(two, 0, true);
    danger_in(two, 3, true);
    probe.show(two);
    budget = probe.screen->pulse_counters().need_bytes[4];
  }
  Rig rig(c, budget, 8);
  ViewModel vm = test::temperature_vm(rig.config);
  auto danger = [&](std::size_t i, bool on) { danger_in(vm, i, on); };
  danger(0, true);  // B, overlapped by the waiting ring
  danger(3, true);  // D, far from both
  rig.show(vm);
  REQUIRE(rig.screen->pulse_counters().rings_shown == 2);
  danger(1, true);  // W: over budget, waits
  rig.show(vm);
  REQUIRE(rig.screen->pulse_counters().rings_shown == 2);

  // D stops; W gets its memory. The pieces B's tile shares with W's must be recomposed too, or
  // W never shows (a ring shows only once every piece of its tile shows it, D-085); W's own
  // pieces are built; nothing outside W's tile is captured: exactly one capture per piece of
  // W's tile (every one of them draws W now), and none of B's pieces outside it.
  const std::uint32_t before = rig.screen->pulse_counters().captures;
  danger(3, false);
  rig.show(vm);
  const PulseCounters pc = rig.screen->pulse_counters();
  CHECK(pc.rings_shown == 2);
  const std::size_t w_pieces = rig.screen->pulse_ring_pieces(1).size();
  REQUIRE(w_pieces >= 2U);  // W's tile is cut by B's: shared pieces and its own
  CHECK(pc.captures - before == w_pieces);
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

namespace {

/// Every shown pulse image (ring pieces in the map, outline pieces in their container), screen px.
std::vector<std::pair<lv_obj_t*, lv_area_t>> shown_pulse_images(const ScreenWidgets& w) {
  std::vector<std::pair<lv_obj_t*, lv_area_t>> out;
  auto take = [&](lv_obj_t* parent) {
    const std::uint32_t n = lv_obj_get_child_count(parent);
    for (std::uint32_t i = 0; i < n; ++i) {
      lv_obj_t* o = lv_obj_get_child(parent, static_cast<std::int32_t>(i));
      if (lv_obj_is_hidden(o) || !lv_obj_check_type(o, &lv_image_class)) continue;
      if (lv_image_get_src(o) == nullptr) continue;
      lv_area_t a;
      lv_obj_get_coords(o, &a);
      out.emplace_back(o, a);
    }
  };
  lv_obj_update_layout(w.root);
  take(w.map);
  take(w.ring_pulse);
  take(w.outline_pulse);
  return out;
}

/// Takes every frame it is offered.
struct VerdictPresenter final : Presenter {
  bool present(int, int, const View565&) override { return true; }
};

}  // namespace

TEST_CASE(
    "a tile overlapped by a later one shows through pieces: nothing covers, nothing is lost") {
  // Pin 1's ring overlaps pin 0's (pin 0 drawn first); pin 3 sits by the corner where the west,
  // east and balcony walls meet, so its ring crosses the corners of pulsing rooms' outline cells.
  Config c = test::small_config();
  c.pins[1].position = MapPoint{0.25, 0.33};
  c.pins[3].position = MapPoint{0.53, 0.47};
  Rig rig(c, 64U * 1024U * 1024U, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  auto danger = [&](std::size_t i, bool on) {
    vm.pins[i].on_active_layer = true;
    vm.pins[i].active_value = 33.0;
    vm.pins[i].active_severity = on ? Severity::Danger : Severity::Ok;
  };
  vm.rooms[0].pulse = Severity::Danger;
  vm.rooms[1].pulse = Severity::Warn;
  // Plants in danger would put a scaled photo in the HUD, which LVGL may draw over the map's east
  // edge (its extra draw size): a cover the cut is not about. Pin 1 is the fern: no HUD here.
  vm.hud = Hud{};
  danger(0, true);
  rig.show(vm);
  lv_obj_update_layout(rig.w().root);
  lv_area_t a0;
  lv_obj_get_coords(rig.w().pin_pulse[0], &a0);  // pin 0's whole tile, nothing over it yet
  danger(1, true);
  danger(3, true);
  rig.show(vm);
  lv_area_t a1;
  lv_obj_get_coords(rig.w().pin_pulse[1], &a1);
  REQUIRE(overlap(a0, a1));  // the case under test

  const auto shown = shown_pulse_images(rig.w());
  // Every shown piece draws its own descriptor at its own size (an lv_image keeps the size it
  // read when its source was set: a piece re-cut while showing must be told again).
  bool sized = true;
  for (const auto& s : shown) {
    const auto* d = static_cast<const lv_image_dsc_t*>(lv_image_get_src(s.first));
    sized = sized && lv_image_get_src_width(s.first) == lv_area_get_width(&s.second) &&
            lv_image_get_src_height(s.first) == lv_area_get_height(&s.second) &&
            static_cast<std::int32_t>(d->header.w) == lv_area_get_width(&s.second);
  }
  CHECK(sized);
  // No two shown pulse images overlap.
  bool disjoint = true;
  for (std::size_t i = 0; i < shown.size(); ++i) {
    for (std::size_t j = i + 1; j < shown.size(); ++j) {
      disjoint = disjoint && !overlap(shown[i].second, shown[j].second);
    }
  }
  CHECK(disjoint);
  // Pin 0's tile is still drawn whole: every pixel of it lies in a shown pulse image (its own
  // pieces, or pin 1's tile, which draws pin 0's ring where they overlap).
  std::size_t holes = 0;
  for (std::int32_t y = a0.y1; y <= a0.y2; ++y) {
    for (std::int32_t x = a0.x1; x <= a0.x2; ++x) {
      bool in = false;
      for (const auto& s : shown) {
        in = in || (x >= s.second.x1 && x <= s.second.x2 && y >= s.second.y1 && y <= s.second.y2);
      }
      holes += in ? 0U : 1U;
    }
  }
  CHECK(holes == 0U);
  CHECK(lv_area_get_size(&a0) > 0);

  // Through three seconds of frames every one is presented: none refused as covered.
  rig.screen->set_frames_deferred(true);
  VerdictPresenter presenter;
  Screen::ShownFrames tally;
  const char* why = "";
  bool ok = true;
  for (std::uint32_t t = 16; t <= 3000; t += 16) {
    rig.display.set_time_ms(t);
    rig.display.run_timers();
    rig.screen->show_due_frames(presenter, &tally);
    ok = ok && rig.screen->verify_pulse_frames(&why);
  }
  INFO(std::string(why));
  CHECK(ok);
  CHECK(tally.presented > 100U);
  CHECK(tally.blocked[static_cast<std::size_t>(PresentBlock::Covered)] == 0U);
  CHECK(tally.invalidated == 0U);

  // Pin 1 stops: pin 0's tile is whole again (one piece, its full area).
  danger(1, false);
  rig.show(vm);
  lv_obj_update_layout(rig.w().root);
  lv_area_t again;
  lv_obj_get_coords(rig.w().pin_pulse[0], &again);
  CHECK(again.x1 == a0.x1);
  CHECK(again.y2 == a0.y2);
  CHECK(lv_area_get_size(&again) == lv_area_get_size(&a0));
}

TEST_CASE("a piece low in its tile claims no memory past its frame set, in the last frame") {
  // Pin 1's ring covers the lower left of pin 0's tile, so pin 0 keeps a piece on its right that
  // reaches the tile's bottom row at an offset: its descriptor's stride * h span, from the last
  // frame, runs past the frames by that offset. verify_pulse_frames() checks it fits the set.
  Config c = test::small_config();
  c.pins[1].position = MapPoint{0.20, 0.33};
  feeds_temperature(c, {1});
  Rig rig(c, 64U * 1024U * 1024U, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  auto danger = [&](std::size_t i) {
    vm.pins[i].on_active_layer = true;
    vm.pins[i].active_value = 33.0;
    vm.pins[i].active_severity = Severity::Danger;
  };
  vm.hud = Hud{};
  danger(0);
  rig.show(vm);
  lv_obj_update_layout(rig.w().root);
  lv_area_t a0, a1;
  lv_obj_get_coords(rig.w().pin_pulse[0], &a0);  // pin 0's whole tile, nothing over it yet
  danger(1);
  rig.show(vm);
  lv_obj_update_layout(rig.w().root);
  lv_obj_get_coords(rig.w().pin_pulse[1], &a1);
  // The case under test: a shown piece of pin 0's tile on its bottom row, more than the 16 guard
  // words in from its left edge (so the old allocation was too short for its claim).
  bool low_right_piece = false;
  for (const auto& sp : shown_pulse_images(rig.w())) {
    const lv_area_t& p = sp.second;
    low_right_piece = low_right_piece || (p.y2 == a0.y2 && p.x1 > a0.x1 + 16 && p.x1 > a1.x2 &&
                                          p.x2 <= a0.x2 && p.y1 >= a0.y1);
  }
  CHECK(low_right_piece);
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

namespace {

/// The system heap, refusing allocations of exactly `size` bytes while armed.
struct RefuseSize final : BulkMemory {
  std::size_t size = 0;
  /// 0: any; otherwise only allocations of this alignment (alignof(std::uint16_t): a pixel
  /// buffer, never a container whose element size happens to give the same bytes).
  std::size_t align_only = 0;
  bool armed = false;
  std::uint32_t refused = 0;
  void* allocate(std::size_t bytes, std::size_t align) override {
    if (armed && bytes == size && (align_only == 0 || align == align_only)) {
      ++refused;
      return nullptr;
    }
    return system_bulk_memory().allocate(bytes, align);
  }
  void deallocate(void* p, std::size_t bytes) override {
    system_bulk_memory().deallocate(p, bytes);
  }
};

/// The largest pulse tile of a scene, in pixels (a ring's, whole: nothing over it).
std::size_t largest_tile_px(const Config& c) {
  Rig rig(c, 64U * 1024U * 1024U, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  std::size_t most = 0;
  for (std::size_t i = 0; i < vm.pins.size(); ++i) {
    ViewModel one = vm;
    one.pins[i].on_active_layer = true;
    one.pins[i].active_value = 33.0;
    one.pins[i].active_severity = Severity::Danger;
    one.hud = Hud{};
    rig.show(one);
    lv_obj_update_layout(rig.w().root);
    most = std::max(most, static_cast<std::size_t>(lv_obj_get_width(rig.w().pin_pulse[i])) *
                              static_cast<std::size_t>(lv_obj_get_height(rig.w().pin_pulse[i])));
  }
  return most;
}

}  // namespace

TEST_CASE("the capture staging buffers count against the sprite budget") {
  // Nothing pulses, so the only sprite memory is the staging the layer holds from the start.
  Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
  rig.show(test::temperature_vm(rig.config));
  const std::size_t largest = largest_tile_px(test::small_config());
  CHECK(rig.screen->pulse_counters().rings_shown == 0);
  CHECK(rig.screen->pulse_counters().tile_bytes == 2U * largest * sizeof(std::uint16_t));
}

TEST_CASE("staging the port refused at start-up is asked for again at the next capture") {
  const std::size_t largest = largest_tile_px(test::small_config());
  RefuseSize mem;
  mem.size = largest * sizeof(std::uint16_t);
  // Pixel buffers only: the layer's list of outline cells came to the same byte count once a
  // cell grew by eight bytes (review of PR 55), and refusing a container aborts (memory.h).
  mem.align_only = alignof(std::uint16_t);
  REQUIRE(set_bulk_memory(&mem));
  {
    mem.armed = true;  // only while the Screen (and its pulse layer) is built
    Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
    mem.armed = false;
    REQUIRE(mem.refused > 0);
    ViewModel vm = test::temperature_vm(rig.config);
    vm.pins[0].active_value = 33.0;
    vm.pins[0].active_severity = Severity::Danger;
    rig.show(vm);
    CHECK(rig.screen->pulse_counters().rings_shown == 1);
    const char* why = "";
    CHECK(rig.screen->verify_pulse_frames(&why));
  }
  (void)set_bulk_memory(nullptr);
}

namespace {

/// The system heap, counting the bytes it holds for the port's users now.
struct CountingMemory final : BulkMemory {
  std::size_t held = 0;
  void* allocate(std::size_t bytes, std::size_t align) override {
    void* p = system_bulk_memory().allocate(bytes, align);
    if (p != nullptr) held += bytes;
    return p;
  }
  void deallocate(void* p, std::size_t bytes) override {
    if (p != nullptr) held -= bytes;
    system_bulk_memory().deallocate(p, bytes);
  }
};

/// The frame pin `pin`'s ring tile shows now, copied out of its pieces (D-085) into one frame
/// of the tile's size; empty if it has no pieces or a piece shows nothing (hidden, or no frame),
/// so an empty answer never compares equal to a real frame.
std::vector<std::uint16_t> ring_frame(const Rig& rig, std::size_t pin) {
  lv_area_t tile;
  lv_obj_get_coords(rig.w().pin_pulse[pin], &tile);
  const auto tw = static_cast<std::size_t>(lv_area_get_width(&tile));
  const std::vector<lv_obj_t*> pieces = rig.screen->pulse_ring_pieces(pin);
  if (pieces.empty()) return {};
  std::vector<std::uint16_t> out(tw * static_cast<std::size_t>(lv_area_get_height(&tile)));
  for (lv_obj_t* img : pieces) {
    const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
    if (dsc == nullptr || dsc->data == nullptr || lv_obj_is_hidden(img)) return {};
    lv_area_t a;
    lv_obj_get_coords(img, &a);
    const auto* px = reinterpret_cast<const std::uint16_t*>(dsc->data);
    for (std::uint32_t y = 0; y < dsc->header.h; ++y) {
      const std::uint16_t* row = px + static_cast<std::size_t>(y) * dsc->header.stride / 2U;
      std::copy(row, row + dsc->header.w,
                out.begin() + static_cast<std::ptrdiff_t>(
                                  (static_cast<std::size_t>(a.y1 - tile.y1) + y) * tw +
                                  static_cast<std::size_t>(a.x1 - tile.x1)));
    }
  }
  return out;
}

ViewModel one_ring(const Rig& rig) {
  ViewModel vm = test::temperature_vm(rig.config);
  vm.pins[0].active_value = 33.0;
  vm.pins[0].active_severity = Severity::Danger;
  return vm;
}

}  // namespace

TEST_CASE("a built pulse set holds no tables; the need counts them for one tile in composition") {
  // One ring, nothing else pulsing: its tile has exactly one table, its own distance table (2
  // bytes a pixel). Once its set is built, the sprites hold the staging, the tile's two captures
  // and its frames, and the port agrees; the table is back. The need at /1 adds one replacement
  // set and that table, and a rebuild reaches exactly that (D-053's need, amended).
  CountingMemory mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
    rig.show(test::temperature_vm(rig.config));  // the same scene, nothing pulsing
    const std::size_t idle = rig.screen->pulse_counters().tile_bytes;
    const std::size_t held0 = mem.held;
    rig.show(one_ring(rig));
    lv_obj_update_layout(rig.w().root);
    const auto w = static_cast<std::size_t>(lv_obj_get_width(rig.w().pin_pulse[0]));
    const auto h = static_cast<std::size_t>(lv_obj_get_height(rig.w().pin_pulse[0]));
    const std::size_t px = w * h;
    // 48 frames at /1, 16 guard words either side, a row of padding (FrameSet).
    const std::size_t frames = (px * 48U + 32U + w) * 2U;
    PulseCounters c = rig.screen->pulse_counters();
    REQUIRE(c.rings_shown == 1);
    REQUIRE(c.frame_rate3 == 3);
    CHECK(c.tile_bytes == idle + px * 4U + frames);  // no table: px * 2 more before
    CHECK(mem.held - held0 == c.tile_bytes - idle);  // what the port really holds
    CHECK(c.need_bytes[0] == c.tile_bytes + frames + px * 2U);

    // A frame before any rebuild, to compare with the same scene rebuilt from refilled tables.
    rig.display.set_time_ms(400);
    rig.display.run_timers();
    const std::vector<std::uint16_t> before = ring_frame(rig, 0);
    REQUIRE(before.size() == px);

    // A new heat image under the ring, then the old one back: two rebuilds, each with its table
    // allocated again and freed after. The peak is exactly the need: old set, new set, table.
    std::size_t peak = 0, peak_held = 0;
    for (int round = 0; round < 2; ++round) {
      rig.new_heat();  // the XOR twice gives the first image back
      bool more = true;
      while (more) {
        more = rig.screen->prepare_step();
        peak = std::max(peak, rig.screen->pulse_counters().tile_bytes);
        peak_held = std::max(peak_held, mem.held - held0);
      }
    }
    c = rig.screen->pulse_counters();
    CHECK(c.sets_built >= 3);
    CHECK(peak == c.need_bytes[0]);
    CHECK(peak_held == c.need_bytes[0] - idle);
    CHECK(c.tile_bytes == idle + px * 4U + frames);
    CHECK(mem.held - held0 == c.tile_bytes - idle);
    rig.display.set_time_ms(400 + 1584);  // the same moment of the next cycle
    rig.display.run_timers();
    const std::vector<std::uint16_t> after = ring_frame(rig, 0);
    REQUIRE(after.size() == px);
    CHECK(after == before);
    const char* why = "";
    const bool ok = rig.screen->verify_pulse_frames(&why);
    INFO(std::string(why));
    CHECK(ok);
    CHECK(rig.screen->pulse_counters().tile_bytes == c.tile_bytes);  // its tables went again
  }
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("the need is the exact peak of a rebuild with overlapping rings and outlines") {
  // Rings that reach each other's tiles and pulsing rooms: tiles with several tables of both
  // kinds. A heat change rebuilds every tile while the old sets play; the largest tile in
  // composition (its new set and its tables) is the peak, and the need must be exactly it.
  Config cfg = test::small_config();
  cfg.pins[1].position = MapPoint{cfg.pins[0].position.x + 0.03, cfg.pins[0].position.y};
  feeds_temperature(cfg, {1});
  Rig rig(cfg, 64U * 1024U * 1024U, 1);
  ViewModel vm = one_ring(rig);
  vm.pins[1].on_active_layer = true;
  vm.pins[1].active_value = 33.0;
  vm.pins[1].active_severity = Severity::Danger;
  for (auto& r : vm.rooms) r.pulse = Severity::Danger;
  rig.show(vm);
  PulseCounters c = rig.screen->pulse_counters();
  REQUIRE(c.rings_shown == 2);
  REQUIRE(c.frame_rate3 == 3);
  const std::size_t built = c.tile_bytes;
  rig.new_heat();
  std::size_t peak = 0;
  bool more = true;
  while (more) {
    more = rig.screen->prepare_step();
    peak = std::max(peak, rig.screen->pulse_counters().tile_bytes);
  }
  c = rig.screen->pulse_counters();
  CHECK(c.sets_kept == 0);
  CHECK(c.tile_bytes == built);  // tables back after every build
  CHECK(peak == c.need_bytes[0]);
  const char* why = "";
  const bool ok = rig.screen->verify_pulse_frames(&why);
  INFO(std::string(why));
  CHECK(ok);
}

TEST_CASE("a table the port refuses at a rebuild fails safe as a refused set does") {
  // The ring's set is built; at the rebuild after a heat change its distance table (px * 2 bytes,
  // the only allocation of that size then: the captures and staging are already held) is
  // refused. As with a refused set, the tile gives its memory back and steps aside, and waits for
  // the next change; nothing reads a table that is not there. The next change builds it again.
  RefuseSize mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Rig rig(test::small_config(), 64U * 1024U * 1024U, 1);
    const std::size_t idle = rig.screen->pulse_counters().tile_bytes;
    rig.show(one_ring(rig));
    lv_obj_update_layout(rig.w().root);
    const std::size_t px = static_cast<std::size_t>(lv_obj_get_width(rig.w().pin_pulse[0])) *
                           static_cast<std::size_t>(lv_obj_get_height(rig.w().pin_pulse[0]));
    REQUIRE(rig.screen->pulse_counters().rings_shown == 1);
    const std::uint32_t failures = rig.screen->pulse_counters().alloc_failures;
    mem.size = px * sizeof(std::uint16_t);
    mem.armed = true;
    rig.new_heat();
    while (rig.screen->prepare_step()) {
    }
    mem.armed = false;
    PulseCounters c = rig.screen->pulse_counters();
    CHECK(mem.refused == 1);
    CHECK(c.alloc_failures == failures + 1);
    CHECK(c.rings_shown == 0);
    CHECK(hidden(rig.w().pin_pulse[0]));
    CHECK(c.tile_bytes == idle);                      // captures, set and tables all given back
    for (std::uint32_t t = 16; t <= 1600; t += 16) {  // the clock runs over it: nothing shown
      rig.display.set_time_ms(t);
      rig.display.run_timers();
    }
    rig.display.render();
    const char* why = "";
    CHECK(rig.screen->verify_pulse_frames(&why));
    rig.new_heat();  // the next change under it
    while (rig.screen->prepare_step()) {
    }
    c = rig.screen->pulse_counters();
    CHECK(c.rings_shown == 1);
    CHECK_FALSE(hidden(rig.w().pin_pulse[0]));
    const bool ok = rig.screen->verify_pulse_frames(&why);
    INFO(std::string(why));
    CHECK(ok);
  }
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("a reference frame whose tables the port refuses fails the check and holds nothing") {
  // verify_pulse_frames() composes reference frames from tables filled again for the purpose.
  // Refused, it reports so (rather than reading a freed table) and keeps nothing.
  RefuseSize mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Config cfg = test::small_config();
    cfg.pins[0].position = MapPoint{0.47, 0.25};  // its ring reaches the west room's east wall
    Rig rig(cfg, 64U * 1024U * 1024U, 1);
    rig.show(one_ring(rig));
    lv_obj_update_layout(rig.w().root);
    const std::size_t px = static_cast<std::size_t>(lv_obj_get_width(rig.w().pin_pulse[0])) *
                           static_cast<std::size_t>(lv_obj_get_height(rig.w().pin_pulse[0]));
    const char* why = "";
    REQUIRE(rig.screen->verify_pulse_frames(&why));  // its reference buffer is held from here
    const std::size_t held = rig.screen->pulse_counters().tile_bytes;
    mem.size = px * sizeof(std::uint16_t);
    mem.armed = true;
    const bool refused_ok = rig.screen->verify_pulse_frames(&why);
    mem.armed = false;
    CHECK(mem.refused == 1);
    CHECK_FALSE(refused_ok);
    CHECK(std::string(why).find("tables of a reference frame") != std::string::npos);
    CHECK(rig.screen->pulse_counters().tile_bytes == held);
    CHECK(rig.screen->verify_pulse_frames(&why));

    // A second table refused after a first was granted: the first goes back too. Every room
    // pulses, so the ring's tile has its distance table (granted) and a room's coverage (px
    // bytes, refused).
    ViewModel vm = one_ring(rig);
    for (auto& r : vm.rooms) r.pulse = Severity::Danger;
    rig.show(vm);
    REQUIRE(rig.screen->verify_pulse_frames(&why));
    const std::size_t held2 = rig.screen->pulse_counters().tile_bytes;
    mem.refused = 0;
    mem.size = px;
    mem.armed = true;
    const bool second_ok = rig.screen->verify_pulse_frames(&why);
    mem.armed = false;
    REQUIRE(mem.refused >= 1);
    CHECK_FALSE(second_ok);
    CHECK(std::string(why).find("tables of a reference frame") != std::string::npos);
    CHECK(rig.screen->pulse_counters().tile_bytes == held2);
    CHECK(rig.screen->verify_pulse_frames(&why));
  }
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("pulse invalidations stay under LVGL's area limit when tiles show through pieces") {
  // Not deferred: every tile whose frame moves is invalidated in the tick, a call per piece.
  // Rings by every room's corners cut many outline cells into pieces.
  Config c = test::small_config();
  c.pins[1].position = MapPoint{0.52, 0.48};
  c.pins[3].position = MapPoint{0.48, 0.52};
  c.pins[4].position = MapPoint{0.02, 0.48};
  Rig rig(c, 64U * 1024U * 1024U, 1);
  ViewModel vm = test::temperature_vm(rig.config);
  for (auto& r : vm.rooms) r.pulse = Severity::Danger;
  for (std::size_t i = 0; i < vm.pins.size(); ++i) {
    vm.pins[i].on_active_layer = true;
    vm.pins[i].active_value = 33.0;
    vm.pins[i].active_severity = Severity::Danger;
  }
  vm.hud = Hud{};
  rig.show(vm);
  rig.display.render();
  lv_display_t* disp = rig.display.display();
  // Invalidations asked for between two refreshes (LVGL keeps 32 and then repaints everything).
  static std::uint32_t asked = 0;
  asked = 0;
  lv_display_add_event_cb(disp, [](lv_event_t*) { ++asked; }, LV_EVENT_INVALIDATE_AREA, nullptr);
  std::uint32_t most = 0;
  for (std::uint32_t t = 16; t <= 3200; t += 16) {
    asked = 0;
    rig.display.set_time_ms(t);
    lv_timer_t* refr = lv_display_get_refr_timer(disp);
    lv_timer_pause(refr);  // the pulse timer runs; the refresh waits, so its areas add up
    rig.display.run_timers();
    lv_timer_resume(refr);
    most = std::max(most, asked);
    rig.display.render();
  }
  MESSAGE("most areas asked for in one pulse tick: " << most);
  CHECK(most > 0);
  CHECK(most <= 20);  // PulseLayer::kMaxInvalidationsPerTick, counted in areas
}

// ---- the overlay's history graphs (D-081) ------------------------------------------------------

namespace {

constexpr std::uint16_t kPrimary565 = 0xE77E;  // theme::current().text_primary (0xE6EDF3) in RGB565
// The fixture's map area ends at 904: the detail is the sidebar, whose plot is 312 columns.
constexpr std::size_t kSidebarColumns = 312;

HistoryView graph(Role role, int value, int lo, int hi) {
  HistoryView h;
  h.kept = true;
  h.role = role;
  h.available = true;
  h.samples = 300;
  h.columns.assign(kSidebarColumns, static_cast<std::int16_t>(value));
  for (std::size_t i = 0; i < 40; ++i) h.columns[i] = kSparkGap;
  h.scale_min = static_cast<std::int16_t>(lo);
  h.scale_max = static_cast<std::int16_t>(hi);
  h.low = static_cast<std::int16_t>(value - 1000);
  h.high = static_cast<std::int16_t>(value + 2000);
  h.low_column = 100;
  h.high_column = 200;
  h.latest = static_cast<std::int16_t>(value);
  h.latest_column = static_cast<std::int16_t>(kSidebarColumns - 2);
  h.day_ticks = 7;
  for (std::size_t k = 0; k < 7; ++k) {
    h.day_tick_columns[k] = static_cast<std::int16_t>(20 + 44 * k);
    h.day_tick_weekdays[k] = static_cast<std::uint8_t>(k);  // Monday ..
  }
  return h;
}

ViewModel plant_overlay_vm(const Config& c, bool with_history) {
  ViewModel vm = test::temperature_vm(c);
  OverlayView ov;
  ov.pin_index = 1;
  ov.rows.push_back(test::row(
      test::fresh(Role::Moisture, 0.5, Severity::Ok, default_band(Layer::Soil)), "%", 1000));
  vm.overlay = ov;
  if (with_history) {
    vm.overlay_history[0] = graph(Role::Moisture, 5000, 3000, 9000);
    vm.overlay_history[0].band = std::make_pair<std::int16_t, std::int16_t>(4000, 6000);
  } else {
    vm.overlay_history[0].kept = true;  // a plant with too little history
  }
  return vm;
}

// The west climate pin: temperature (main graph) and humidity (second).
ViewModel climate_overlay_vm(const Config& c, int stats) {
  ViewModel vm = test::temperature_vm(c);
  OverlayView ov;
  ov.pin_index = 0;
  ov.rows.push_back(test::row(test::fresh(Role::Temperature, 21.5, Severity::Ok), "C", 900));
  if (stats > 1)
    ov.rows.push_back(test::row(test::fresh(Role::Humidity, 50, Severity::Ok), "%", 900));
  for (int k = 2; k < stats; ++k) {
    ov.rows.push_back(test::row(test::fresh(Role::Battery, 90, Severity::Ok), "%", 900));
  }
  vm.overlay = ov;
  vm.overlay_history[0] = graph(Role::Temperature, 2150, 1800, 2500);
  vm.overlay_history[1] = graph(Role::Humidity, 5000, 3000, 7000);
  return vm;
}

const std::uint16_t* graph_pixels(lv_obj_t* img) {
  const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(img));
  return dsc == nullptr ? nullptr : reinterpret_cast<const std::uint16_t*>(dsc->data);
}

lv_area_t coords(lv_obj_t* o) {
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  return a;
}

}  // namespace

TEST_CASE("fewer than two samples: the overlay says No history yet, and draws no graph") {
  Rig rig;
  rig.show(plant_overlay_vm(rig.config, false));
  const auto& w = rig.w();
  REQUIRE(w.overlay_sparkline != nullptr);
  REQUIRE(w.overlay_history_none != nullptr);
  CHECK(hidden(w.overlay_sparkline));
  CHECK_FALSE(hidden(w.overlay_history_none));
  CHECK(text(w.overlay_history_none) == "No history yet");
  CHECK(hidden(w.overlay_sparkline2));  // a plant keeps one series
  CHECK(hidden(w.overlay_history2_title));
}

TEST_CASE("a plant's graph is the sidebar's main thing: 328 x 232, opaque, aligned") {
  const std::size_t bulk_before = bulk_stats().in_use;
  Rig rig;
  rig.show(plant_overlay_vm(rig.config, true));
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  CHECK_FALSE(hidden(w.overlay_sparkline));
  CHECK(hidden(w.overlay_history_none));
  const lv_area_t a = coords(w.overlay_sparkline);
  const lv_area_t card = coords(w.overlay_card);
  // The mock-up's numbers (issue 49): the card less 8 px each side, 312 plot columns, and as
  // tall as the 720 px card leaves under a plant's rows.
  CHECK(lv_area_get_width(&a) == 328);
  CHECK(lv_area_get_height(&a) == 232);
  CHECK(a.x1 == card.x1 + 8);
  CHECK(rig.screen->history_columns() == 312U);
  CHECK(a.x1 % theme::kTileAlign == 0);
  CHECK(a.y1 % theme::kTileAlign == 0);
  CHECK((a.y2 <= card.y2 - 12));
  // The scale: its top and bottom values inside the plot, over its left edge.
  CHECK(text(w.overlay_history_scale_hi) == "90%");
  CHECK(text(w.overlay_history_scale_lo) == "30%");
  const lv_area_t hi = coords(w.overlay_history_scale_hi);
  const lv_area_t lo = coords(w.overlay_history_scale_lo);
  CHECK(hi.x1 >= a.x1);
  CHECK(lo.x1 >= a.x1);
  CHECK(std::abs(hi.y1 - a.y1) <= 4);
  CHECK(std::abs(lo.y2 - a.y2) <= 4);
  // Inside it, away from the scale values, nothing underneath is drawn.
  lv_area_t inside{a.x1 + 120, a.y1 + 40, a.x1 + 127, a.y1 + 47};
  CHECK(lv_refr_get_top_obj(&inside, rig.display.screen()) == w.overlay_sparkline);
  CHECK(bulk_stats().in_use >= bulk_before + 328U * 232U * 2U);
  // The text around it: title, then low and high on their own line, the time axis.
  CHECK(text(w.overlay_history_title) == "Soil moisture, 7 days");
  CHECK(text(w.overlay_history_range) == "low 40%   high 70%");
  CHECK(coords(w.overlay_history_range).y1 > coords(w.overlay_history_title).y2);
  CHECK(coords(w.overlay_history_range).y2 < a.y1);
  CHECK(text(w.overlay_history_start) == "-7d");
  CHECK(text(w.overlay_history_now) == "now 50%");
  std::size_t letters = 0;
  for (lv_obj_t* d : w.overlay_history_days) letters += hidden(d) ? 0U : 1U;
  CHECK(letters >= 3);  // the ticks clear of "-7d" and "now 50%" (312 px: three of seven here)
  CHECK(text(w.overlay_history_days[1]) == "T");  // Tuesday's tick
  CHECK(coords(w.overlay_history_start).y1 > a.y2);
  // The newest value is on the glass, at the right edge.
  rig.display.render();
  const int row = (4000 * (lv_area_get_height(&a) - 1) + 3000) / 6000 + 1;  // 50 of 30..90 %
  const std::uint16_t latest =
      rig.display.framebuffer()[static_cast<std::size_t>(a.y1 + row) * 1280U +
                                static_cast<std::size_t>(a.x2 - 9)];
  CHECK(latest == kPrimary565);
  CHECK(hidden(w.overlay_sparkline2));
}

TEST_CASE("the detail's text: title 30, a 20 px floor, readings one to a row") {
  Rig rig;
  rig.show(plant_overlay_vm(rig.config, true));
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  const Fonts f = builtin_fonts();
  CHECK(lv_obj_get_style_text_font(w.overlay_title, LV_PART_MAIN) == f.px30);
  CHECK(lv_obj_get_style_text_font(w.overlay_subtitle, LV_PART_MAIN) == f.px20);
  CHECK(lv_obj_get_style_text_font(w.overlay_seen, LV_PART_MAIN) == f.px20);
  CHECK(lv_obj_get_style_text_font(w.overlay_verdict, LV_PART_MAIN) == f.px24);
  // A short verdict leaves room for the whole label.
  CHECK(text(lv_obj_get_child(w.overlay_thirst, 0)) == "Soil moisture");
  CHECK(coords(lv_obj_get_child(w.overlay_thirst, 0)).x2 + 8 < coords(w.overlay_verdict).x1);
  CHECK(lv_obj_get_style_text_font(w.overlay_stat_value[0], LV_PART_MAIN) == f.px22);
  CHECK(lv_obj_get_style_text_font(w.overlay_history_range, LV_PART_MAIN) == f.px20);
  // One reading a row (three side by side do not fit 312 px): label left, value right.
  const lv_area_t l0 = coords(w.overlay_stat_label[0]);
  const lv_area_t l1 = coords(w.overlay_stat_label[1]);
  const lv_area_t v0 = coords(w.overlay_stat_value[0]);
  CHECK(l1.y1 > l0.y2);
  CHECK(l0.x1 == l1.x1);
  CHECK(v0.x2 == coords(w.overlay_thirst).x2);
}

TEST_CASE("a climate pin shows its layer's quantity large and the other below, smaller") {
  Rig rig;
  rig.show(climate_overlay_vm(rig.config, 2));
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  CHECK_FALSE(hidden(w.overlay_sparkline));
  CHECK_FALSE(hidden(w.overlay_sparkline2));
  const lv_area_t a = coords(w.overlay_sparkline);
  const lv_area_t b = coords(w.overlay_sparkline2);
  const lv_area_t card = coords(w.overlay_card);
  // The mock-up's numbers: 192 and 128 under a climate pin's two readings.
  CHECK(lv_area_get_height(&a) == 192);
  CHECK(lv_area_get_height(&b) == 128);
  CHECK(lv_area_get_width(&b) == 328);
  CHECK(b.y1 % theme::kTileAlign == 0);
  CHECK(b.x1 == a.x1);
  CHECK(b.y1 > coords(w.overlay_history_start).y2);
  CHECK((b.y2 <= card.y2 - 12));
  CHECK(text(w.overlay_history_title) == "Temperature, 7 days");
  CHECK(text(w.overlay_history_range) == "low 11.5\xC2\xB0   high 41.5\xC2\xB0");
  CHECK(text(w.overlay_history_now) == "now 21.5\xC2\xB0");
  CHECK(text(w.overlay_history2_title) == "Humidity");
  CHECK(text(w.overlay_history2_range) == "low 40%   high 70%");  // no room for "now" here
  CHECK(text(w.overlay_history_scale_hi) == "25.0\xC2\xB0");
  CHECK(text(w.overlay_history_scale_lo) == "18.0\xC2\xB0");
  // The second graph has no scale values in the sidebar: its range line says low and high.
  CHECK(hidden(w.overlay_history2_scale_hi));
  CHECK(hidden(w.overlay_history2_scale_lo));
  // More readings take more rows: the main graph gives way, still taller than the second.
  rig.show(climate_overlay_vm(rig.config, 6));
  lv_obj_update_layout(rig.display.screen());
  const lv_area_t a2 = coords(w.overlay_sparkline);
  const lv_area_t b2 = coords(w.overlay_sparkline2);
  CHECK(lv_area_get_height(&a2) < lv_area_get_height(&a));
  CHECK(lv_area_get_height(&a2) > lv_area_get_height(&b2));
  CHECK(a2.y1 % theme::kTileAlign == 0);
  CHECK((b2.y2 <= card.y2 - 12));
  // A pin with temperature only: one graph, no second title.
  ViewModel one = climate_overlay_vm(rig.config, 3);
  one.overlay_history[1] = HistoryView{};
  rig.show(one);
  CHECK(hidden(w.overlay_sparkline2));
  CHECK(hidden(w.overlay_history2_title));
  CHECK(hidden(w.overlay_history2_none));
  // Kept but too short: the second says so in its own place.
  ViewModel short2 = climate_overlay_vm(rig.config, 3);
  short2.overlay_history[1].available = false;
  short2.overlay_history[1].columns.clear();
  rig.show(short2);
  CHECK(hidden(w.overlay_sparkline2));
  CHECK_FALSE(hidden(w.overlay_history2_none));
  CHECK(text(w.overlay_history2_none) == "No history yet");
}

TEST_CASE("a graph is redrawn only when it changes") {
  Rig rig;
  ViewModel vm = plant_overlay_vm(rig.config, true);
  rig.show(vm, 1000);
  const auto& w = rig.w();
  const std::uint16_t* px = graph_pixels(w.overlay_sparkline);
  REQUIRE(px != nullptr);
  const std::size_t before = rig.screen->writes();
  // Time passing (the subtitle) and an identical graph: nothing is touched.
  rig.show(vm, 1000);
  CHECK(rig.screen->writes() == before);
  // A bucket lands: one column moves; one redraw, from the same buffer, no label rewritten.
  const std::size_t c = 300;
  const std::size_t x = static_cast<std::size_t>(8 + c);  // kGraphMargin + c
  const std::uint16_t was = px[x];                        // row 0
  vm.overlay_history[0].columns[c] = 9000;
  rig.show(vm, 1000);
  CHECK(rig.screen->writes() == before + 1);
  CHECK(graph_pixels(w.overlay_sparkline) == px);
  CHECK(px[x] != was);  // row 0 now carries the line
  // The newest value changes its label too.
  vm.overlay_history[0].latest = 5500;
  rig.show(vm, 1000);
  CHECK(text(w.overlay_history_now) == "now 55%");
  // The history ages out: back to the text.
  vm.overlay_history[0] = HistoryView{};
  vm.overlay_history[0].kept = true;
  rig.show(vm, 1000);
  CHECK(hidden(w.overlay_sparkline));
  CHECK_FALSE(hidden(w.overlay_history_none));
  CHECK(hidden(w.overlay_history_start));
  CHECK(hidden(w.overlay_history_scale_hi));
  CHECK(hidden(w.overlay_history_scale_lo));
}

TEST_CASE("a graph the memory port refuses says so instead of claiming no history") {
  struct Refusing final : BulkMemory {
    bool refuse = false;
    void* allocate(std::size_t bytes, std::size_t align) override {
      return refuse && bytes >= kSidebarColumns * 2U ? nullptr
                                                     : system_bulk_memory().allocate(bytes, align);
    }
    void deallocate(void* p, std::size_t bytes) override {
      system_bulk_memory().deallocate(p, bytes);
    }
  } mem;
  REQUIRE(set_bulk_memory(&mem));
  {
    Rig rig;
    mem.refuse = true;
    rig.show(plant_overlay_vm(rig.config, true));
    const auto& w = rig.w();
    CHECK(hidden(w.overlay_sparkline));
    CHECK_FALSE(hidden(w.overlay_history_none));
    CHECK(text(w.overlay_history_none) == "History not shown: out of memory");
    mem.refuse = false;
  }
  CHECK(bulk_stats().in_use == 0);
  REQUIRE(set_bulk_memory(nullptr));
}

TEST_CASE("weekday letters sit in the middle of the day they name") {
  Rig rig;
  rig.show(plant_overlay_vm(rig.config, true));
  lv_obj_update_layout(rig.display.screen());
  const auto& w = rig.w();
  const lv_area_t a = coords(w.overlay_sparkline);
  // Ticks every 44 columns from 20: Tuesday runs from column 64 to 108.
  lv_obj_t* tue = w.overlay_history_days[1];
  REQUIRE_FALSE(hidden(tue));
  const lv_area_t l = coords(tue);
  const int centre = (l.x1 + l.x2 + 1) / 2 - (a.x1 + 8);
  CHECK(centre >= 84);
  CHECK(centre <= 88);
}

TEST_CASE("a graph with history, then a pin without: no text of the first is left showing") {
  // A plant with a week of history, then a climate pin with none (a different layout: the
  // graphs move). Its range, scale, axis and weekday letters must all go, not keep the plant's.
  Rig rig;
  rig.show(plant_overlay_vm(rig.config, true));
  const auto& w = rig.w();
  REQUIRE(text(w.overlay_history_range) == "low 40%   high 70%");
  std::size_t letters = 0;
  for (lv_obj_t* d : w.overlay_history_days) letters += hidden(d) ? 0U : 1U;
  REQUIRE(letters > 0);
  ViewModel none = climate_overlay_vm(rig.config, 6);  // two stat rows: another layout
  none.overlay_history[0].available = false;
  none.overlay_history[0].columns.clear();
  none.overlay_history[1] = HistoryView{};
  rig.show(none);
  CHECK(hidden(w.overlay_sparkline));
  CHECK_FALSE(hidden(w.overlay_history_none));
  CHECK((hidden(w.overlay_history_range) || text(w.overlay_history_range).empty()));
  CHECK(hidden(w.overlay_history_scale_hi));
  CHECK(hidden(w.overlay_history_start));
  CHECK(hidden(w.overlay_history_now));
  for (lv_obj_t* d : w.overlay_history_days) CHECK(hidden(d));
  // And back: the plant's graph and its labels return in full.
  rig.show(plant_overlay_vm(rig.config, true));
  CHECK(text(w.overlay_history_range) == "low 40%   high 70%");
  letters = 0;
  for (lv_obj_t* d : w.overlay_history_days) letters += hidden(d) ? 0U : 1U;
  CHECK(letters > 0);
}
