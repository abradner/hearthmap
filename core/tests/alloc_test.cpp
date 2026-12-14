// No allocation once warmed up (docs/decisions.md D-022): build_view_model() and heat_samples()
// into reused storage must not touch the heap on a steady-state frame.
//
// A separate executable, because it replaces the global operator new to count allocations.
#include <doctest/doctest.h>

#include <cstddef>
#include <cstdlib>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "flat_fixture.h"
#include "hearthmap/view_model.h"

namespace {
bool g_counting = false;
std::size_t g_allocations = 0;
}  // namespace

void* operator new(std::size_t size) {
  if (g_counting) ++g_allocations;
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
  std::free(p);
}

using namespace hearthmap;
using namespace hearthmap::test;

namespace {
std::size_t allocations_during(void (*fn)(void*), void* ctx) {
  g_allocations = 0;
  g_counting = true;
  fn(ctx);
  g_counting = false;
  return g_allocations;
}
}  // namespace

TEST_CASE("the counter sees allocations (positive control)") {
  struct Ctx {
    std::vector<int> v;
  } ctx;
  CHECK(allocations_during([](void* c) { static_cast<Ctx*>(c)->v.resize(100); }, &ctx) > 0);
}

// The contract (view_model.h, build_view_model): no allocation once warm while the overlay
// state is unchanged. Opening or switching an overlay may allocate, so nothing is asserted
// about the frame on which selected_pin changes.
struct VmCtx {
  Config config = flat_config();
  Readings readings = flat_thirsty_many();
  UiState ui{Layer::Soil, std::nullopt};
  ViewModel vm;
};

void vm_frame(void* c) {
  auto* x = static_cast<VmCtx*>(c);
  build_view_model(x->config, x->readings, kFlatNow, x->ui, x->vm);
}

TEST_CASE("a warmed-up build_view_model with no overlay does not allocate") {
  VmCtx ctx;
  vm_frame(&ctx);  // warm up
  CHECK(allocations_during(vm_frame, &ctx) == 0);
  // New readings (same entities) and another layer, still no overlay.
  ctx.readings = flat_humid_bathroom();
  ctx.ui.active_layer = Layer::Humidity;
  CHECK(allocations_during(vm_frame, &ctx) == 0);
}

TEST_CASE("a warmed-up build_view_model with the same overlay open does not allocate") {
  VmCtx ctx;
  ctx.ui.selected_pin = std::string("plant_fiddle");
  vm_frame(&ctx);  // warm up, overlay open
  REQUIRE(ctx.vm.overlay.has_value());
  CHECK(allocations_during(vm_frame, &ctx) == 0);
  // New readings and another layer; the same overlay stays open.
  ctx.readings = flat_humid_bathroom();
  ctx.ui.active_layer = Layer::Humidity;
  CHECK(allocations_during(vm_frame, &ctx) == 0);
  REQUIRE(ctx.vm.overlay.has_value());
}

TEST_CASE("a closed overlay stays allocation-free on later frames") {
  VmCtx ctx;
  ctx.ui.selected_pin = std::string("plant_fiddle");
  vm_frame(&ctx);
  ctx.ui.selected_pin.reset();
  vm_frame(&ctx);  // the closing frame: not asserted
  CHECK_FALSE(ctx.vm.overlay.has_value());
  CHECK(allocations_during(vm_frame, &ctx) == 0);
}

TEST_CASE("warmed up on healthy readings, plants turning thirsty does not allocate") {
  // The HUD's storage must not depend on how many plants were thirsty during warm-up.
  for (const bool overlay : {false, true}) {
    INFO("overlay open: " << overlay);
    VmCtx ctx;
    ctx.readings = flat_all_ok();
    if (overlay) ctx.ui.selected_pin = std::string("plant_fiddle");
    vm_frame(&ctx);  // warm up: HUD empty
    REQUIRE(ctx.vm.hud.items.empty());
    CHECK(allocations_during(vm_frame, &ctx) == 0);
    ctx.readings = flat_thirsty_many();
    CHECK(allocations_during(vm_frame, &ctx) == 0);
    CHECK_FALSE(ctx.vm.hud.items.empty());
  }
}

TEST_CASE("same overlay open, a missing reading arrives with a unit within capacity") {
  REQUIRE(kOverlayUnitCapacity == 16);
  VmCtx ctx;
  ctx.readings = flat_all_ok();
  ctx.readings.by_entity.erase("sensor.example_fiddle_battery");
  ctx.ui.selected_pin = std::string("plant_fiddle");
  vm_frame(&ctx);  // warm up with the battery row empty
  CHECK(allocations_during(vm_frame, &ctx) == 0);
  // The reading arrives with a unit of exactly the capacity: longer than libstdc++'s inline
  // string buffer (15), so an unreserved row would allocate here.
  Reading battery;
  battery.state = ReadingState::Value;
  battery.value = 80;
  battery.unit = std::string(kOverlayUnitCapacity, 'u');
  battery.last_updated = kFlatNow;
  ctx.readings.by_entity["sensor.example_fiddle_battery"] = battery;
  CHECK(allocations_during(vm_frame, &ctx) == 0);
  bool shown = false;
  for (const auto& row : ctx.vm.overlay->rows) {
    if (row.assessment.role == Role::Battery) {
      shown = true;
      CHECK(row.unit == battery.unit);
    }
  }
  CHECK(shown);
}

TEST_CASE("a unit longer than the capacity is still shown in full") {
  // Allowed to allocate (view_model.h); only correctness is checked.
  VmCtx ctx;
  ctx.readings = flat_all_ok();
  ctx.ui.selected_pin = std::string("plant_fiddle");
  vm_frame(&ctx);
  const std::string long_unit(3 * kOverlayUnitCapacity, 'w');
  ctx.readings.by_entity["sensor.example_fiddle_battery"].unit = long_unit;
  vm_frame(&ctx);
  bool shown = false;
  for (const auto& row : ctx.vm.overlay->rows) {
    if (row.assessment.role == Role::Battery) {
      shown = true;
      CHECK(row.unit == long_unit);
    }
  }
  CHECK(shown);
}

TEST_CASE("a warmed-up heat_samples does not allocate") {
  struct Ctx {
    Config config = flat_config();
    Readings readings = flat_all_ok();
    std::vector<HeatSample> out;
  } ctx;
  auto frame = [](void* c) {
    auto* x = static_cast<Ctx*>(c);
    heat_samples(x->config, x->readings, kFlatNow, Layer::Temperature, x->out);
  };
  frame(&ctx);
  CHECK(allocations_during(frame, &ctx) == 0);
  CHECK(ctx.out.size() == 7);
}

// The sparkline (D-081): its columns are reserved when the overlay opens, so a warm rebuild
// with history does not allocate, including on the frame where the history becomes available.
struct HistCtx {
  Config config = flat_config();
  Readings readings = flat_all_ok();
  UiState ui{Layer::Soil, std::string("plant_basil")};
  ViewModel vm;
  std::vector<HistoryCode> storage;
  History history;  // every series of the example, as the panel keeps them
  Timestamp now = kFlatNow;
};

void hist_frame(void* c) {
  auto* x = static_cast<HistCtx*>(c);
  build_view_model(x->config, x->readings, x->now, x->ui, x->vm,
                   HistorySource{&x->history, 592, 0});
}

TEST_CASE("a warmed-up overlay with a sparkline does not allocate, as it fills or empties") {
  HistCtx ctx;
  const std::size_t basil = pin_index(ctx.config, "plant_basil");
  history_series(ctx.config, ctx.history.series);
  const std::size_t each = HistoryRing::storage_size(kDefaultHistoryBuckets);
  ctx.storage.resize(ctx.history.series.size() * each);
  for (std::size_t i = 0; i < ctx.history.series.size(); ++i) {
    ctx.history.series[i].ring = HistoryRing(
        ctx.storage.data() + i * each, kDefaultHistoryBuckets, kDefaultHistoryBucketSeconds,
        history_encoding(ctx.history.series[i].role, ctx.config.temperature_unit));
  }
  hist_frame(&ctx);  // warm up (opening may allocate): no history yet
  REQUIRE(ctx.vm.overlay.has_value());
  CHECK_FALSE(ctx.vm.overlay_history[0].available);
  CHECK(allocations_during(hist_frame, &ctx) == 0);
  // Two buckets of data land: the sparkline appears, with no allocation.
  HistoryRing& ring = *ctx.history.find(basil, Role::Moisture);
  ring.observe(kFlatNow, 0.4);
  ring.observe(kFlatNow + 1800, 0.5);
  ctx.now = kFlatNow + 2 * 1800;
  CHECK(allocations_during(hist_frame, &ctx) == 0);
  CHECK(ctx.vm.overlay_history[0].available);
  CHECK(ctx.vm.overlay_history[0].columns.size() == 592);
  // A week later the samples have aged out: it goes again, still with no allocation.
  ctx.now = kFlatNow + 400 * 1800;
  CHECK(allocations_during(hist_frame, &ctx) == 0);
  CHECK_FALSE(ctx.vm.overlay_history[0].available);
}

// The plateau soil rule (D-086) allocates nothing: a warm build and heat samples with it on,
// over a week of history, the detail open, a pot judged on its plateau, one held while its
// history is pending, and the samples taken from the view model.
TEST_CASE("with the plateau soil rule on, a warm build and heat samples do not allocate") {
  struct Ctx {
    Config config = flat_config();
    Readings readings = flat_all_ok();
    UiState ui{Layer::Soil, std::string("plant_basil")};
    ViewModel vm;
    std::vector<HeatSample> samples;
    std::vector<HistoryCode> storage;
    History history;
    Timestamp now = kFlatNow;
    HistorySource source() const {
      HistorySource s{&history, 592, 0};
      s.mornings = morning_windows_fixed(now, 0);
      return s;
    }
  } ctx;
  ctx.config.soil.rule = SoilRule::Plateau;
  const std::size_t basil = pin_index(ctx.config, "plant_basil");
  const std::size_t lavender = pin_index(ctx.config, "plant_lavender");
  ctx.config.pins[basil].calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
  ctx.config.pins[lavender].calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
  history_series(ctx.config, ctx.history.series);
  const std::size_t each = HistoryRing::storage_size(kDefaultHistoryBuckets);
  ctx.storage.resize(ctx.history.series.size() * each);
  for (std::size_t i = 0; i < ctx.history.series.size(); ++i) {
    HistorySeries& s = ctx.history.series[i];
    s.ring = HistoryRing(ctx.storage.data() + i * each, kDefaultHistoryBuckets,
                         kDefaultHistoryBucketSeconds,
                         history_encoding(s.role, ctx.config.temperature_unit));
    if (s.role != Role::Moisture) continue;
    for (Timestamp t = kFlatNow - 7 * 86400; t < kFlatNow; t += 1800) s.ring.observe(t, 0.5);
    s.pending = s.pin == lavender;
  }
  // Both dry live (10 %), both with a 50 % plateau: judged on it (lavender's pending flag
  // matters only when there is no plateau, below).
  ctx.readings.by_entity["sensor.example_basil_moisture"] = value_reading(10.0, kFlatNow, "%");
  ctx.readings.by_entity["sensor.example_lavender_moisture"] = value_reading(10.0, kFlatNow, "%");
  auto frame = [](void* c) {
    auto* x = static_cast<Ctx*>(c);
    build_view_model(x->config, x->readings, x->now, x->ui, x->vm, x->source());
    heat_samples(x->config, x->readings, x->now, Layer::Soil, x->samples, x->source(), &x->vm);
  };
  frame(&ctx);  // warm up (opening the detail may allocate)
  REQUIRE(ctx.vm.pins[basil].soil);
  REQUIRE(ctx.vm.pins[basil].soil->from_plateau);
  CHECK(allocations_during(frame, &ctx) == 0);
  // The rule's own heat path, without the view model, allocates nothing either.
  auto bare = [](void* c) {
    auto* x = static_cast<Ctx*>(c);
    heat_samples(x->config, x->readings, x->now, Layer::Soil, x->samples, x->source());
  };
  CHECK(allocations_during(bare, &ctx) == 0);
  // A pot held for its pending history (no plateau: the windows unknown) allocates nothing.
  auto held = [](void* c) {
    auto* x = static_cast<Ctx*>(c);
    build_view_model(x->config, x->readings, x->now, x->ui, x->vm,
                     HistorySource{&x->history, 592, 0});
  };
  held(&ctx);
  REQUIRE(ctx.vm.pins[lavender].soil);
  REQUIRE(ctx.vm.pins[lavender].soil->held);
  CHECK(allocations_during(held, &ctx) == 0);
}
