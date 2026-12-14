// pulse_measure.cpp — pulse sprite memory and rebuild cost for N thirsty plants (D-085).
//
// Not a test: a measuring tool, built with the host tests and never run by ctest.
//
//   hearthmap_pulse_measure [example | rows | <config.json>] [all | N,N,...]
//   hearthmap_pulse_measure [example | rows | <config.json>] frames [N,N,...] [layer]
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
//
// `frames` prints instead a hash of the whole screen as LVGL draws it at 48 moments of a cycle,
// for each N (worst order) and each rate step (the budget set to that step's own need): two
// builds that print the same hashes show the same pixels (D-085 compared its pieces with the
// per-tile code this way, and ctest's pulse.frames.* cases hold them to hashes the per-tile code
// printed). On a layer other than soil (temperature, humidity, air), N of the indoor pins feeding
// it are put at danger and the others in their comfort band.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "app.h"
#include "headless.h"
#include "hearthmap/calibration.h"
#include "hearthmap/severity.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/present.h"
#include "json_config.h"
#include "scenarios.h"

using namespace hearthmap;
using namespace hearthmap::host;
using namespace hearthmap::host::test;

namespace {

constexpr double kReach = 58.0;          // pulse_layer.cpp's kRingReach
constexpr double kComposeMpxPerS = 6.0;  // the device's composing rate (D-085's model)
constexpr std::size_t kMuch = 512U * 1024U * 1024U;

struct Plant {
  std::size_t pin;
  double x, y;  // map px
};

double kib(std::size_t b) {
  return static_cast<double>(b) / 1024.0;
}

// One reading per entity, whichever pins bind it: a config may bind one entity to two pins
// (config.cpp allows it), and when they need different values the scene asked for cannot be
// made, so the tool says so rather than measure another (the later pin's value would win).
struct Writer {
  const Config& c;
  Readings& r;
  Timestamp now;
  std::map<std::string, std::pair<double, std::size_t>> set;  // value, and the pin that set it
  void put(std::size_t pin, const std::string& entity, double v) {
    const auto it = set.find(entity);
    if (it != set.end() && it->second.first != v) {
      std::fprintf(stderr,
                   "hearthmap_pulse_measure: pins %zu and %zu share an entity but need different "
                   "readings (%g, %g): this scene cannot be made from this config\n",
                   it->second.second, pin, it->second.first, v);
      std::exit(2);
    }
    set[entity] = {v, pin};
    Reading rd;
    rd.state = ReadingState::Value;
    rd.value = v;
    // A minute old, or fresh at the pin's own timeout if that is shorter: a short stale_after_s
    // (a valid per-pin override) must not turn the scene's readings stale (Severity::Stale, no
    // pulse) under the tool. The default timeouts keep the minute, so the hashes stand.
    rd.last_updated = now - std::min<Seconds>(60, effective_stale_after(c.pins[pin], c));
    r.by_entity[entity] = rd;
  }
};

// The readings with exactly the pins in `dry` thirsty, the other plants in their happy range:
// the middle of their calibration (or of happy_min and happy_max when both are set) when core
// judges that Ok against the plant's own band, and otherwise the middle of its comfort band (a
// happy_min alone, say 80 of 0 to 100, makes the calibration's middle thirsty).
Readings with_dry(const Config& c, Readings r, const std::vector<std::size_t>& dry, Timestamp now) {
  Writer w{c, r, now, {}};
  for (std::size_t i = 0; i < c.pins.size(); ++i) {
    const Pin& p = c.pins[i];
    if (p.kind != PinKind::Plant) continue;
    const Calibration cal = p.calibration.value_or(Calibration{});
    double v = (cal.dry + cal.wet) / 2.0;
    if (cal.happy_min && cal.happy_max) v = (*cal.happy_min + *cal.happy_max) / 2.0;
    const Band band = effective_soil_band(c.layer(Layer::Soil).band, cal);
    const std::optional<double> t = thirst(cal, v);
    if (t && classify(band, *t) != Severity::Ok) {
      v = cal.dry + (1.0 - (band.comfort_min + band.comfort_max) / 2.0) * (cal.wet - cal.dry);
    }
    if (std::find(dry.begin(), dry.end(), i) != dry.end()) v = cal.dry;
    for (const EntityBinding& e : p.entities) {
      if (e.role == Role::Moisture) w.put(i, e.entity_id, v);
    }
  }
  return r;
}

// The pins that can pulse on `layer`: plants on soil (as the tool always measured), and every
// indoor pin with a binding that feeds the layer on the others.
bool candidate(const Config& c, const Pin& p, Layer layer) {
  if (layer == Layer::Soil) return p.kind == PinKind::Plant;
  for (const Room& r : c.rooms) {
    if (r.id == p.room_id && r.outdoor) return false;  // never judged against indoor bands
  }
  for (const EntityBinding& e : p.entities) {
    if (layer_of(e.role) == layer && feeds_layer(p.kind, e.role)) return true;
  }
  return false;
}

// The readings with exactly the pins in `danger` at danger on `layer` (not soil), every other
// pin feeding it in its comfort band.
Readings with_danger(const Config& c, Readings r, Layer layer,
                     const std::vector<std::size_t>& danger, Timestamp now) {
  const Band& b = c.layer(layer).band;
  Writer w{c, r, now, {}};
  for (std::size_t i = 0; i < c.pins.size(); ++i) {
    const Pin& p = c.pins[i];
    for (const EntityBinding& e : p.entities) {
      if (layer_of(e.role) != layer || !feeds_layer(p.kind, e.role)) continue;
      double v = (b.comfort_min + b.comfort_max) / 2.0;
      if (std::find(danger.begin(), danger.end(), i) != danger.end()) {
        v = b.danger_above ? *b.danger_above + 1.0 : b.danger_below.value_or(b.scale_min) - 1.0;
      }
      w.put(i, e.entity_id, v);
    }
  }
  return r;
}

// Writes every push into a panel-sized buffer, batching up to the panel's 128 x 128 block, and
// counts pushes and pixels.
struct CountingPresenter final : ui::Presenter {
  std::vector<std::uint16_t> panel = std::vector<std::uint16_t>(1280U * 800U, 0);
  std::uint64_t pushes = 0, px = 0;
  void put(int x, int y, const ui::View565& v) {
    for (int r = 0; r < v.h; ++r)
      for (int c = 0; c < v.w; ++c)
        panel[static_cast<std::size_t>(y + r) * 1280U + static_cast<std::size_t>(x + c)] =
            v.px[r * v.stride + c];
  }
  bool present(int x, int y, const ui::View565& t) override {
    put(x, y, t);
    ++pushes;
    px += static_cast<std::uint64_t>(t.w) * static_cast<std::uint64_t>(t.h);
    return true;
  }
  bool present_parts(int, int, int w, int h, const ui::PresentPart* parts, std::size_t n) override {
    for (std::size_t i = 0; i < n; ++i) put(parts[i].x, parts[i].y, parts[i].src);
    ++pushes;
    px += static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h);
    return true;
  }
  std::size_t max_block_px() const override { return 128U * 128U; }
};

void settle(App& app) {
  while (app.screen().prepare_step()) {
  }
}

std::uint64_t fnv(const std::vector<std::uint16_t>& px) {
  std::uint64_t h = 1469598103934665603ULL;
  for (std::uint16_t v : px) {
    h = (h ^ (v & 0xFFU)) * 1099511628211ULL;
    h = (h ^ (v >> 8U)) * 1099511628211ULL;
  }
  return h;
}

// The screen's hash at 48 moments of a cycle, at every rate step, with exactly `dry` thirsty
// (or, on another layer, at danger).
void frame_hashes(const Scenario& s, const std::vector<std::size_t>& dry, std::size_t n,
                  Layer layer) {
  const Readings readings = layer == Layer::Soil
                                ? with_dry(s.config, s.readings, dry, s.now)
                                : with_danger(s.config, s.readings, layer, dry, s.now);
  std::array<std::size_t, 5> need{};
  {
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    App app(display.screen(), s.config, readings, s.now, 0, &photos, kMuch);
    app.set_layer(layer);
    need = app.screen().pulse_counters().need_bytes;
  }
  for (std::size_t step = 0; step < 5; ++step) {
    HeadlessDisplay display(1280, 800);
    SizedPhotos photos;
    App app(display.screen(), s.config, readings, s.now, 0, &photos, need[step]);
    app.set_layer(layer);
    settle(app);
    const ui::PulseCounters c = app.screen().pulse_counters();
    // Deferred, the clock lists every frame that changed (undeferred it moves at most 20 tiles a
    // tick); turning deferral off then hands every listed frame to LVGL.
    app.screen().set_frames_deferred(true);
    for (std::uint32_t k = 0; k < 48; ++k) {
      display.set_time_ms(15840U + k * 33U + 5U);
      display.run_timers();
      app.screen().set_frames_deferred(false);
      app.screen().set_frames_deferred(true);
      lv_obj_invalidate(display.screen());
      display.render();
      std::printf("N %zu rate3 %u shown %zu moment %u hash %016llx\n", n, c.frame_rate3,
                  c.rings_shown, k, static_cast<unsigned long long>(fnv(display.framebuffer())));
    }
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
  const bool frames = argc > 2 && std::string(argv[2]) == "frames";
  // `frames` takes a layer after the list (soil by default): its pins are made to pulse.
  Layer layer = Layer::Soil;
  if (frames && argc > 4) {
    const std::string l = argv[4];
    if (l == "temperature") {
      layer = Layer::Temperature;
    } else if (l == "humidity") {
      layer = Layer::Humidity;
    } else if (l == "air") {
      layer = Layer::Air;
    } else if (l != "soil") {
      std::fprintf(stderr, "unknown layer %s\n", l.c_str());
      return 1;
    }
  }
  std::vector<Plant> plants;  // the pins that can pulse on `layer` (plants on soil)
  for (std::size_t i = 0; i < base.pins.size(); ++i) {
    const Pin& p = base.pins[i];
    if (candidate(base, p, layer)) plants.push_back(Plant{i, p.position.x * mw, p.position.y * mh});
  }
  const std::size_t total = plants.size();
  if (total == 0) {
    std::fprintf(stderr, "no plants\n");
    return 1;
  }
  std::vector<std::size_t> ns;
  const std::string list = argc > (frames ? 3 : 2) ? argv[frames ? 3 : 2] : "";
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

  if (frames) {
    for (std::size_t n : ns) frame_hashes(s, pins_of(worst, n), n, layer);
    return 0;
  }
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
  // The panel's present path at this step: two cycles to admit and plan, two measured.
  {
    HeadlessDisplay pdisplay(1280, 800);
    SizedPhotos pphotos;
    ui::NoBusLock lock;
    ui::PresentTable table(lock);
    App papp(pdisplay.screen(), base, with_dry(base, s.readings, all, s.now), s.now, 0, &pphotos,
             need2, nullptr, &table);
    papp.set_layer(Layer::Soil);
    settle(papp);
    papp.screen().set_frames_deferred(true);
    CountingPresenter pres;
    ui::FramePlayer player(table, pres);
    ui::Screen::ShownFrames tally;
    const std::uint32_t warm = 2U * 1584U, end = warm + 2U * 1584U;
    std::uint64_t p0 = 0, px0 = 0;
    for (std::uint32_t t = 0; t <= end; t += 16) {
      pdisplay.set_time_ms(t);
      pdisplay.run_timers();
      papp.screen().show_due_frames(pres, &tally);
      player.tick(t);
      if (t < warm) {
        p0 = pres.pushes;
        px0 = pres.px;
      }
    }
    const double secs = (end - warm) / 1000.0;
    const ui::PulseCounters pc = papp.screen().pulse_counters();
    std::printf("cut on soil: %zu pieces, %zu with a side of 8 px or less; %zu crowded\n",
                pc.ring_pieces, pc.ring_slivers, pc.crowded_pieces);
    std::printf("player at rate3 %u: %.0f pushes/s, %.2f Mpx/s, %u admitted, %u batches\n",
                pc.frame_rate3, static_cast<double>(pres.pushes - p0) / secs,
                static_cast<double>(pres.px - px0) / secs / 1e6, tally.admitted, tally.batches);
  }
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
