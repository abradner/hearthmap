// What the UI takes from the default heap while it runs (docs/decisions.md D-064).
//
// On the panel, ESP-IDF's CONFIG_SPIRAM_USE_MALLOC sends every malloc() and `new` under 16 KiB to
// internal RAM first, and internal RAM is also where the hosted Wi-Fi driver must find its DMA
// frames. A UI that keeps making 4-12 KiB buffers (sprite captures, coverage tables, frames)
// fills it, and the Wi-Fi link dies with nothing in the log. So the UI's bulk storage goes
// through the embedder's memory port (hearthmap/ui/memory.h), PSRAM on the panel, and this test
// holds what is left on the default heap to a small fixed budget: this executable replaces the
// global operator new and delete with counting ones, runs the panel-shaped house through a long
// walk (every tab, pulses starting and stopping, heat images rebuilt, the overlay opened and
// closed), and checks that after the warm-up
//   - the default heap's bytes in use never rise more than kGrowthBudget above where they stood,
//   - no single default-heap allocation is larger than kLargestAllowed, and
//   - the bulk went through the port instead (a positive control: the walk did real work).
// The probe's own positive control: a 64 KiB vector made inside the counted window is seen.
//
// Set HEARTHMAP_HEAP_TRACE=1 to print a backtrace for every allocation over kLargestAllowed.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define HEARTHMAP_HAVE_BACKTRACE 1
#endif

#include "app.h"
#include "headless.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker_thread.h"
#include "scenarios.h"

namespace {

// ---- the counting default heap ------------------------------------------------------------------

constexpr std::size_t kLargestAllowed = 1024;
constexpr std::size_t kGrowthBudget = 16U * 1024U;
// CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL's default: blocks this size or smaller stay in internal RAM.
constexpr std::size_t kInternalClass = 16U * 1024U;

struct HeapCounter {
  std::atomic<std::size_t> in_use{0};
  std::atomic<std::size_t> peak{0};
  std::atomic<std::size_t> largest{0};  ///< while counting
  std::atomic<std::size_t> over{0};     ///< allocations over kLargestAllowed while counting
  std::atomic<std::size_t> over_bytes{0};
  std::atomic<std::size_t> small_in_use{0};  ///< in blocks of kInternalClass or less
  std::atomic<std::size_t> small_peak{0};
  std::atomic<bool> counting{false};
  bool trace = false;
};

HeapCounter& counter() {
  static HeapCounter c;  // trivially destructible members: safe to use during static teardown
  return c;
}

struct Header {
  std::size_t size;
  void* raw;
};

void note_alloc(std::size_t n) {
  HeapCounter& c = counter();
  const std::size_t now = c.in_use.fetch_add(n, std::memory_order_relaxed) + n;
  const std::size_t small =
      n <= kInternalClass ? c.small_in_use.fetch_add(n, std::memory_order_relaxed) + n : 0;
  if (!c.counting.load(std::memory_order_relaxed)) return;
  std::size_t sp = c.small_peak.load(std::memory_order_relaxed);
  while (small > sp && !c.small_peak.compare_exchange_weak(sp, small, std::memory_order_relaxed)) {
  }
  std::size_t p = c.peak.load(std::memory_order_relaxed);
  while (now > p && !c.peak.compare_exchange_weak(p, now, std::memory_order_relaxed)) {
  }
  std::size_t l = c.largest.load(std::memory_order_relaxed);
  while (n > l && !c.largest.compare_exchange_weak(l, n, std::memory_order_relaxed)) {
  }
  if (n > kLargestAllowed) {
    c.over.fetch_add(1, std::memory_order_relaxed);
    c.over_bytes.fetch_add(n, std::memory_order_relaxed);
#ifdef HEARTHMAP_HAVE_BACKTRACE
    if (c.trace) {
      c.counting.store(false);  // the trace itself allocates
      void* frames[16];
      const int k = backtrace(frames, 16);
      std::fprintf(stderr, "default heap: %zu bytes from\n", n);
      backtrace_symbols_fd(frames, k, 2);
      c.counting.store(true);
    }
#endif
  }
}

void* counted_new(std::size_t n, std::size_t align, bool nothrow) {
  align = std::max<std::size_t>(align, 2 * sizeof(Header));
  void* raw = nullptr;
  if (posix_memalign(&raw, align, n + align) != 0) raw = nullptr;
  if (raw == nullptr) {
    if (nothrow) return nullptr;
    std::abort();  // exceptions are off (D-002): what operator new does on the panel
  }
  auto* p = static_cast<unsigned char*>(raw) + align;
  reinterpret_cast<Header*>(p)[-1] = Header{n, raw};
  note_alloc(n);
  return p;
}

void counted_delete(void* p) noexcept {
  if (p == nullptr) return;
  const Header h = static_cast<Header*>(p)[-1];
  counter().in_use.fetch_sub(h.size, std::memory_order_relaxed);
  if (h.size <= kInternalClass) counter().small_in_use.fetch_sub(h.size, std::memory_order_relaxed);
  std::free(h.raw);
}

// ---- the port, counted
// ---------------------------------------------------------------------------

/// The system's memory, with a tally: what the UI asked of the port.
class CountingBulk final : public hearthmap::ui::BulkMemory {
 public:
  void* allocate(std::size_t bytes, std::size_t align) override {
    void* p = hearthmap::ui::system_bulk_memory().allocate(bytes, align);
    if (p != nullptr) {
      in_use += bytes;
      peak = std::max(peak, in_use);
      ++allocations;
    }
    return p;
  }
  void deallocate(void* p, std::size_t bytes) override {
    if (p == nullptr) return;
    in_use -= bytes;
    hearthmap::ui::system_bulk_memory().deallocate(p, bytes);
  }
  std::size_t in_use = 0, peak = 0, allocations = 0;
};

/// Takes every frame (the panel's presenter path) and reads nothing.
class Accepting final : public hearthmap::ui::Presenter {
 public:
  bool present(int, int, const hearthmap::ui::View565&) override { return true; }
};

}  // namespace

// The replaceable global allocation functions ([new.delete]): every `new` in this executable,
// core's, ui_lvgl's and the host's included, comes through here.
void* operator new(std::size_t n) {
  return counted_new(n, alignof(std::max_align_t), false);
}
void* operator new[](std::size_t n) {
  return counted_new(n, alignof(std::max_align_t), false);
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
  return counted_new(n, alignof(std::max_align_t), true);
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
  return counted_new(n, alignof(std::max_align_t), true);
}
void* operator new(std::size_t n, std::align_val_t a) {
  return counted_new(n, static_cast<std::size_t>(a), false);
}
void* operator new[](std::size_t n, std::align_val_t a) {
  return counted_new(n, static_cast<std::size_t>(a), false);
}
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return counted_new(n, static_cast<std::size_t>(a), true);
}
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return counted_new(n, static_cast<std::size_t>(a), true);
}
void operator delete(void* p) noexcept {
  counted_delete(p);
}
void operator delete[](void* p) noexcept {
  counted_delete(p);
}
void operator delete(void* p, std::size_t) noexcept {
  counted_delete(p);
}
void operator delete[](void* p, std::size_t) noexcept {
  counted_delete(p);
}
void operator delete(void* p, const std::nothrow_t&) noexcept {
  counted_delete(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
  counted_delete(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
  counted_delete(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  counted_delete(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
  counted_delete(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
  counted_delete(p);
}
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept {
  counted_delete(p);
}
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept {
  counted_delete(p);
}

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;

namespace {

void long_walk(hearthmap::ui::Worker* worker, bool present_table = false) {
  HeapCounter& heap = counter();
  heap.trace = std::getenv("HEARTHMAP_HEAP_TRACE") != nullptr;
  CountingBulk bulk;
  ui::set_bulk_memory(&bulk);  // the embedder installs its port before it builds the UI
  // Whatever ends the walk (a failed REQUIRE included), the port goes back to the system's once
  // everything below has given its memory back: `bulk` dies with this frame.
  struct RestorePort {
    ~RestorePort() { ui::set_bulk_memory(nullptr); }
  } restore_port;
  {
    Scenario s = panel_like();
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    // With a present table (D-082) the panel's frame player runs too, inline as on one core: the
    // table and the player's copy of it come from the port, and a tick allocates nothing.
    ui::NoBusLock bus;
    ui::PresentTable table(bus);
    App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory, worker,
            present_table ? &table : nullptr);
    // A week of moisture for every plant, so each overlay the walk opens draws a sparkline
    // (D-081): its pixels must come from the port too.
    {
      FixtureHistory week;
      for (const Pin& pin : s.config.pins) {
        for (const EntityBinding& b : pin.entities) {
          if (b.role != Role::Moisture) continue;
          std::vector<std::optional<double>>& v = week[b.entity_id];
          for (int k = 0; k < 336; ++k) v.emplace_back(20.0 + (k * 7) % 50);
        }
      }
      app.seed_history(week);
    }
    std::size_t sparklines = 0;
    app.screen().set_frames_deferred(true);
    Accepting presenter;
    ui::FramePlayer player(table, presenter);
    if (present_table) REQUIRE(player.ok());
    std::uint32_t t = 0;
    // The panel's main loop, ms at a time: LVGL's timers, the frames they chose, a slice of
    // sprite preparation.
    auto run = [&](std::uint32_t ms) {
      for (const std::uint32_t end = t + ms; t < end; t += 16) {
        display.set_time_ms(t);
        display.run_timers();
        app.screen().show_due_frames(presenter);
        if (present_table) player.tick(t);
        for (int i = 0; i < 40 && app.screen().prepare_step(); ++i) {
        }
        // A second thread works in real time: let it keep up with the simulated clock.
        for (int i = 0; worker != nullptr && i < 20000 && app.screen().prepare_step(); ++i) {
          std::this_thread::yield();
        }
      }
    };
    const CanvasRect& area = s.config.canvas.map_area;
    auto tap_pin = [&](std::size_t pin) {
      const MapPoint p = s.config.pins[pin].position;
      display.tap(static_cast<std::int32_t>(area.x + p.x * area.width),
                  static_cast<std::int32_t>(area.y + p.y * area.height));
      (void)app.process_events();
    };
    // Readings for round `k`: plants and rooms swing between fine and in danger, so pulses start
    // and stop and every heat image changes.
    auto readings_for = [&](int k) {
      Readings r = s.readings;
      int i = 0;
      for (auto& [entity, reading] : r.by_entity) {
        if (reading.state == ReadingState::Value && (i++ + k) % 3 == 0) {
          reading.value = reading.value < 10.0 ? 60.0 : (reading.value > 30.0 ? 21.0 : 33.0);
        }
      }
      return r;
    };
    const Layer layers[] = {Layer::Temperature, Layer::Humidity, Layer::Soil, Layer::Air};

    // Warm-up: every tab, the overlay once, some animation. What is sized once is sized now.
    for (Layer l : layers) {
      app.set_layer(l);
      run(500);
    }
    tap_pin(8);
    run(200);
    display.tap(20, 780);  // the map, no pin near: the sidebar closes (D-083)
    (void)app.process_events();
    REQUIRE_FALSE(app.ui_state().selected_pin.has_value());  // closed, not switched
    run(200);

    const std::size_t baseline = heap.in_use.load();
    const std::size_t small_baseline = heap.small_in_use.load();
    heap.small_peak = small_baseline;
    const std::size_t bulk_baseline = bulk.in_use;
    heap.peak = baseline;
    heap.largest = 0;
    heap.over = 0;
    heap.over_bytes = 0;
    bulk.peak = bulk.in_use;
    heap.counting = true;
    std::size_t sprite_peak = 0;
    for (int round = 0; round < 3; ++round) {
      for (Layer l : layers) {
        app.set_layer(l);
        run(800);
        app.set_readings(readings_for(round * 4 + static_cast<int>(index_of(l))),
                         s.now + 60 * (round + 1));
        run(800);
        app.screen().invalidate_heat();  // every sprite recomposed over a new image
        run(400);
        sprite_peak = std::max(sprite_peak, app.screen().pulse_counters().tile_bytes);
      }
      tap_pin(8 + static_cast<std::size_t>(round));
      sparklines += app.view_model().overlay_history[0].available ? 1U : 0U;
      run(300);
      display.tap(20, 780);
      (void)app.process_events();
      REQUIRE_FALSE(app.ui_state().selected_pin.has_value());  // each round reopens it
      run(300);
    }
    const std::size_t peak = heap.peak.load();
    const std::size_t small_peak = heap.small_peak.load();
    const std::size_t largest = heap.largest.load();
    const std::size_t over = heap.over.load();
    const std::size_t end = heap.in_use.load();
    // The probe's positive control: an allocation it must see, in the same counting state.
    std::size_t probe_largest = 0;
    std::size_t probe_over = 0;
    {
      std::vector<char> big(64U * 1024U);
      probe_largest = heap.largest.load();
      probe_over = heap.over.load() - over;
      big[0] = 1;
    }
    heap.counting = false;

    std::printf(
        "memory walk: default heap %zu B at the baseline, peak +%zu B, end %+lld B; largest "
        "single allocation %zu B; %zu allocations over %zu B (%zu B in all)\n",
        baseline, peak - baseline, static_cast<long long>(end) - static_cast<long long>(baseline),
        largest, over, kLargestAllowed, heap.over_bytes.load() - probe_largest);
    std::printf(
        "memory walk: in blocks of %zu B or less (internal RAM on the panel): %zu B at the "
        "baseline, peak +%zu B\n",
        kInternalClass, small_baseline, small_peak - small_baseline);
    std::printf(
        "memory walk: the port held %zu B at the baseline, peaked at %zu B over %zu allocations; "
        "sprites peaked at %zu B\n",
        bulk_baseline, bulk.peak, bulk.allocations, sprite_peak);

    CHECK(probe_largest >= 64U * 1024U);  // the counter sees what it must
    CHECK(probe_over == 1U);
    CHECK(peak - baseline <= kGrowthBudget);
    CHECK(small_peak - small_baseline <= kGrowthBudget);
    CHECK(over == 0U);
    CHECK(largest <= kLargestAllowed);
    CHECK(end <= baseline + kGrowthBudget);
    // The walk did the work the budget is about, and that work went through the port.
    CHECK(sprite_peak > 1024U * 1024U);
    CHECK(sparklines == 3U);
    if (present_table) CHECK(player.stats().pushes > 100U);  // the player really pushed
    CHECK(bulk.peak > bulk_baseline + 1024U * 1024U);
  }
  ui::set_bulk_memory(nullptr);
  CHECK(bulk.in_use == 0);  // everything taken from the port was given back to it
}

}  // namespace

TEST_CASE("memory: the UI's bulk storage stays off the default heap through a long walk") {
  long_walk(nullptr);
}

// The same with sprite tables and frames built on a second thread (D-069): its jobs allocate
// nothing (their caller sized every buffer through the port), so the budget is the same. The
// thread itself is made before the counted window, as the panel makes its task at boot.
TEST_CASE("memory: with sprites built on a worker thread, the default heap's budget still holds") {
  hearthmap::ui::ThreadWorker worker;
  long_walk(&worker);
}

// The same walk with the present table and the frame player (D-082): the same budget.
TEST_CASE(
    "memory: with the present table and frame player, the default heap's budget still holds") {
  long_walk(nullptr, true);
}

namespace {

// The owner's house as the history budget counts it (D-081): 30 plants, and 8 climate pins that
// bind temperature and humidity. Fictional ids, like every house here.
Config house_for_history() {
  Config c;
  c.rooms.push_back(Room{"room_a", "Room A", {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, false});
  for (int k = 0; k < 30; ++k) {
    Pin p;
    p.id = "plant_" + std::to_string(k);
    p.kind = PinKind::Plant;
    p.name = "Plant " + std::to_string(k);
    p.position = MapPoint{0.5, 0.5};
    p.room_id = "room_a";
    p.calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
    p.entities = {{Role::Moisture, "sensor.example_m_" + std::to_string(k)}};
    c.pins.push_back(p);
  }
  for (int k = 0; k < 8; ++k) {
    Pin p;
    p.id = "clim_" + std::to_string(k);
    p.kind = PinKind::Temperature;
    p.name = "Climate " + std::to_string(k);
    p.position = MapPoint{0.5, 0.5};
    p.room_id = "room_a";
    p.entities = {{Role::Temperature, "sensor.example_t_" + std::to_string(k)},
                  {Role::Humidity, "sensor.example_h_" + std::to_string(k)}};
    c.pins.push_back(p);
  }
  return c;
}

}  // namespace

TEST_CASE("memory: the house's 46 history rings live in the port; their bookkeeping is stated") {
  HeapCounter& heap = counter();
  CountingBulk bulk;
  ui::set_bulk_memory(&bulk);
  {
    const Config config = house_for_history();
    const std::size_t heap_before = heap.in_use.load();
    const std::size_t small_before = heap.small_in_use.load();
    const std::size_t bulk_before = bulk.in_use;
    // What the panel's component and the host App do at boot (start_history_, App()).
    History history;
    history_series(config, history.series);
    const std::size_t each = HistoryRing::storage_size(kDefaultHistoryBuckets);
    ui::BulkVector<HistoryCode> storage;
    storage.assign(history.series.size() * each, kHistoryMissing);
    for (std::size_t i = 0; i < history.series.size(); ++i) {
      history.series[i].ring = HistoryRing(
          storage.data() + i * each, kDefaultHistoryBuckets, kDefaultHistoryBucketSeconds,
          history_encoding(history.series[i].role, config.temperature_unit));
    }
    REQUIRE(history.series.size() == 46);
    // The samples: 337 two-byte buckets a ring, in the port (PSRAM on the panel), nothing else.
    CHECK(bulk.in_use - bulk_before == 46U * 337U * 2U);
    // The bookkeeping: one block on the default heap, exactly one series record per ring.
    const std::size_t heap_delta = heap.in_use.load() - heap_before;
    CHECK(history.series.capacity() == 46);
    CHECK(heap_delta == 46U * sizeof(HistorySeries));
    CHECK(heap.small_in_use.load() - small_before == heap_delta);  // internal RAM on the panel
    std::printf(
        "history for 46 rings: %zu B in the port (PSRAM), %zu B on the default heap "
        "(internal RAM; %zu B a series record on this host)\n",
        bulk.in_use - bulk_before, heap_delta, sizeof(HistorySeries));
  }
  ui::set_bulk_memory(nullptr);
}

// A theme switch (D-084) tears the Screen down before it builds the next one, so the port never
// holds two themes' Screens: the peak across a switch is at most a fresh build's in the new theme,
// and the sprites stay inside the budget they are sized against (PulseCounters::need_bytes and
// budget_bytes, need_at() in the pulse layer). Measured on the panel-shaped house, pulses running.
TEST_CASE("memory: a theme switch never holds two themes' Screens; its peak is a fresh build's") {
  using hearthmap::ui::theme::ThemeId;
  CountingBulk bulk;
  ui::set_bulk_memory(&bulk);
  struct RestorePort {
    ~RestorePort() {
      (void)ui::theme::select(ThemeId::Dark);
      ui::set_bulk_memory(nullptr);
    }
  } restore_port;
  const Scenario s = panel_like();
  SizedPhotos photos;
  // A fresh light build: what it takes at its peak and holds once built.
  std::size_t fresh_peak = 0;
  std::size_t fresh_held = 0;
  {
    REQUIRE(ui::theme::select(ThemeId::Light));
    HeadlessDisplay display(1280, 800);
    const std::size_t before = bulk.in_use;
    bulk.peak = bulk.in_use;
    App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory);
    app.set_layer(Layer::Soil);
    fresh_peak = bulk.peak - before;
    fresh_held = bulk.in_use - before;
    REQUIRE(app.screen().pulse_counters().tile_bytes > 0);
  }
  REQUIRE(ui::theme::select(ThemeId::Dark));
  {
    HeadlessDisplay display(1280, 800);
    const std::size_t before = bulk.in_use;
    App app(display.screen(), s.config, s.readings, s.now, 0, &photos, kPanelPulseMemory);
    app.set_layer(Layer::Soil);
    const std::size_t dark_held = bulk.in_use - before;
    const ui::PulseCounters dark = app.screen().pulse_counters();
    REQUIRE(dark.tile_bytes > 0);
    bulk.peak = bulk.in_use;
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(app.set_theme(ThemeId::Light));
    const auto t1 = std::chrono::steady_clock::now();
    const std::size_t switch_peak = bulk.peak - before;
    const ui::PulseCounters light = app.screen().pulse_counters();
    // Never the old Screen and the new one at once: holding both would put the peak near
    // dark_held + the new Screen, far over a fresh build's.
    CHECK(switch_peak <= fresh_peak);
    CHECK(bulk.in_use - before == fresh_held);  // and afterwards exactly what a fresh build holds
    // The sprites, before and after, inside the budget the ladder judges them by.
    CHECK(dark.tile_bytes <= dark.budget_bytes);
    CHECK(light.tile_bytes <= light.budget_bytes);
    CHECK(light.budget_bytes == dark.budget_bytes);
    std::printf(
        "theme switch, panel-shaped house: %.1f ms on this host; port peak %zu KiB across it "
        "(fresh light build %zu KiB; dark held %zu KiB before, light %zu KiB after); sprites %zu "
        "KiB of a %zu KiB budget\n",
        std::chrono::duration<double, std::milli>(t1 - t0).count(), switch_peak / 1024U,
        fresh_peak / 1024U, dark_held / 1024U, (bulk.in_use - before) / 1024U,
        light.tile_bytes / 1024U, light.budget_bytes / 1024U);
  }
}
