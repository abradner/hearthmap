// pulse_measure.cpp — pulse sprite memory and rebuild cost for N thirsty plants (D-084).
//
// Not a test: a measuring tool, built with the host tests and never run by ctest.
//
//   hearthmap_pulse_measure [example | rows | <config.json>] [all | N,N,...]
//
// `example` (the default) is examples/flat; `rows` is the host tests' fictional plant_rows()
// house (30 plants); a path loads any config at run time, so a private house can be measured
// without anything of it entering this repo. Plants are made thirsty in two orders: "worst"
// (each next plant the one whose ring tile overlaps the chosen ones most) and "typical"
// (farthest-point sampling from the plant nearest the map's centre). For each N the real Screen
// is built through App, on the soil layer, with memory to spare, and the tool prints need_at()
// for every rate step (what the budget is judged against), the sprite units holding ring frames
// and their pixels. Then, with every plant thirsty and the budget at the /2 step's need, the
// densest plant is watered and made thirsty again: the pixels composed and captured by each
// rebuild. Pins and rooms are named by index only.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "app.h"
#include "headless.h"
#include "json_config.h"
#include "scenarios.h"

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;

namespace {

constexpr double kReach = 58.0;          // pulse_layer.cpp's kRingReach
constexpr double kComposeMpxPerS = 6.0;  // the device's composing rate (D-084's model)
constexpr std::size_t kMuch = 512U * 1024U * 1024U;

struct Plant {
  std::size_t pin;
  double x, y;  // map px
};

double kib(std::size_t b) {
  return static_cast<double>(b) / 1024.0;
}

// The readings with exactly the pins in `dry` thirsty, the other plants in their happy range.
Readings with_dry(const Config& c, Readings r, const std::vector<std::size_t>& dry, Timestamp now) {
  for (std::size_t i = 0; i < c.pins.size(); ++i) {
    const Pin& p = c.pins[i];
    if (p.kind != PinKind::Plant) continue;
    const Calibration cal = p.calibration.value_or(Calibration{});
    double v = (cal.dry + cal.wet) / 2.0;
    if (cal.happy_min && cal.happy_max) v = (*cal.happy_min + *cal.happy_max) / 2.0;
    if (std::find(dry.begin(), dry.end(), i) != dry.end()) v = cal.dry;
    for (const EntityBinding& e : p.entities) {
      if (e.role != Role::Moisture) continue;
      Reading rd;
      rd.state = ReadingState::Value;
      rd.value = v;
      rd.last_updated = now - 60;
      r.by_entity[e.entity_id] = rd;
    }
  }
  return r;
}

void settle(App& app) {
  while (app.screen().prepare_step()) {
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string which = argc > 1 ? argv[1] : "example";
  Scenario s;
  if (which == "rows") {
    s = plant_rows();
  } else {
    const std::string file =
        which == "example" ? std::string(HEARTHMAP_EXAMPLES_DIR) + "/flat/config.json" : which;
    const auto loaded = JsonConfigSource(slurp(file)).load();
    if (!loaded.config) {
      std::fprintf(stderr, "the config did not load\n");
      return 1;
    }
    s.config = *loaded.config;
    s.now = 1'000'000;
  }
  const Config& base = s.config;
  const double mw = base.canvas.map_area.width, mh = base.canvas.map_area.height;
  std::vector<Plant> plants;
  for (std::size_t i = 0; i < base.pins.size(); ++i) {
    const Pin& p = base.pins[i];
    if (p.kind == PinKind::Plant) plants.push_back(Plant{i, p.position.x * mw, p.position.y * mh});
  }
  const std::size_t total = plants.size();
  if (total == 0) {
    std::fprintf(stderr, "no plants\n");
    return 1;
  }
  std::vector<std::size_t> ns;
  const std::string list = argc > 2 ? argv[2] : "";
  if (list == "all") {
    for (std::size_t n = 1; n <= total; ++n) ns.push_back(n);
  } else if (!list.empty()) {
    for (std::size_t at = 0; at < list.size();) {
      const std::size_t comma = std::min(list.find(',', at), list.size());
      const auto n =
          static_cast<std::size_t>(std::strtoul(list.substr(at, comma - at).c_str(), nullptr, 10));
      if (n >= 1 && n <= total) ns.push_back(n);
      at = comma + 1;
    }
  } else {
    for (std::size_t n : {4U, 8U, 12U, 16U, 20U, 24U, 28U, 33U}) {
      if (n <= total) ns.push_back(n);
    }
    if (ns.empty() || ns.back() != total) ns.push_back(total);
  }

  // The two orders.
  auto overlap = [](const Plant& a, const Plant& b) {
    const double ox = std::max(0.0, 2.0 * kReach - std::fabs(a.x - b.x));
    const double oy = std::max(0.0, 2.0 * kReach - std::fabs(a.y - b.y));
    return ox * oy;
  };
  std::vector<std::size_t> worst, typical;  // indices into plants
  {
    std::vector<double> dens(total, 0);
    for (std::size_t i = 0; i < total; ++i)
      for (std::size_t j = 0; j < total; ++j)
        if (i != j) dens[i] += overlap(plants[i], plants[j]) > 0 ? 1 : 0;
    std::vector<bool> used(total, false);
    for (std::size_t n = 0; n < total; ++n) {
      std::size_t best = total;
      double bs = -1, bd = -1;
      for (std::size_t i = 0; i < total; ++i) {
        if (used[i]) continue;
        double sc = 0;
        for (std::size_t j : worst) sc += overlap(plants[i], plants[j]);
        if (sc > bs || (sc == bs && dens[i] > bd)) {
          best = i;
          bs = sc;
          bd = dens[i];
        }
      }
      used[best] = true;
      worst.push_back(best);
    }
    std::fill(used.begin(), used.end(), false);
    std::size_t first = 0;
    double near = 1e18;
    for (std::size_t i = 0; i < total; ++i) {
      const double d = std::hypot(plants[i].x - mw / 2, plants[i].y - mh / 2);
      if (d < near) {
        near = d;
        first = i;
      }
    }
    typical.push_back(first);
    used[first] = true;
    while (typical.size() < total) {
      std::size_t best = total;
      double far = -1;
      for (std::size_t i = 0; i < total; ++i) {
        if (used[i]) continue;
        double dmin = 1e18;
        for (std::size_t j : typical)
          dmin = std::min(dmin, std::hypot(plants[i].x - plants[j].x, plants[i].y - plants[j].y));
        if (dmin > far) {
          far = dmin;
          best = i;
        }
      }
      used[best] = true;
      typical.push_back(best);
    }
  }
  auto pins_of = [&](const std::vector<std::size_t>& order, std::size_t n) {
    std::vector<std::size_t> v;
    for (std::size_t i = 0; i < n; ++i) v.push_back(plants[order[i]].pin);
    std::sort(v.begin(), v.end());
    return v;
  };

  std::printf("pins %zu, plants %zu, map %.0f x %.0f\n", base.pins.size(), total, mw, mh);
  std::printf("order  N  | need KiB  /1  4/3  /2  /4  /8 | ring units, px | shown, refused\n");
  for (int o = 0; o < 2; ++o) {
    const auto& order = o == 0 ? worst : typical;
    for (std::size_t n : ns) {
      HeadlessDisplay display(1280, 800);
      SizedPhotos photos;
      App app(display.screen(), base, with_dry(base, s.readings, pins_of(order, n), s.now), s.now,
              0, &photos, kMuch);
      app.set_layer(Layer::Soil);
      settle(app);
      const ui::PulseCounters c = app.screen().pulse_counters();
      std::printf("%-7s %2zu |", o == 0 ? "worst" : "typical", n);
      for (std::size_t k = 0; k < 5; ++k) std::printf(" %6.0f", kib(c.need_bytes[k]));
      std::printf(" | %3zu %7zu | %zu %u\n", c.ring_units, c.ring_unit_px, c.rings_shown,
                  c.alloc_failures);
    }
  }

  // Rebuild cost at /2 with every plant thirsty: the densest plant watered, then thirsty again.
  const std::vector<std::size_t> all = pins_of(worst, total);
  std::size_t need2 = 0;
  {
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    App app(display.screen(), base, with_dry(base, s.readings, all, s.now), s.now, 0, &photos,
            kMuch);
    app.set_layer(Layer::Soil);
    need2 = app.screen().pulse_counters().need_bytes[2];
  }
  HeadlessDisplay display(1280, 800);
  SizedPhotos photos;
  App app(display.screen(), base, with_dry(base, s.readings, all, s.now), s.now, 0, &photos, need2);
  app.set_layer(Layer::Soil);
  settle(app);
  const std::size_t dense = plants[worst.front()].pin;
  std::vector<std::size_t> rest;
  for (std::size_t p : all) {
    if (p != dense) rest.push_back(p);
  }
  for (int step = 0; step < 2; ++step) {
    const ui::PulseCounters a = app.screen().pulse_counters();
    app.set_readings(with_dry(base, s.readings, step == 0 ? rest : all, s.now), s.now);
    settle(app);
    const ui::PulseCounters b = app.screen().pulse_counters();
    const double mpx = static_cast<double>(b.composed_px - a.composed_px) / 1e6;
    std::printf(
        "rebuild at rate3 %u, pin %zu %s: composed %.2f Mpx-frames (%.0f ms at %.0f Mpx/s), "
        "captured %.1f kpx, sets built %u, kept %u\n",
        b.frame_rate3, dense, step == 0 ? "watered" : "thirsty again", mpx,
        mpx / kComposeMpxPerS * 1000.0, kComposeMpxPerS,
        static_cast<double>(b.captured_px - a.captured_px) / 1e3, b.sets_built - a.sets_built,
        b.sets_kept - a.sets_kept);
  }
  return 0;
}
