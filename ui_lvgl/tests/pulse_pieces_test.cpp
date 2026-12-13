// The pulse layer's ring pieces (docs/decisions.md D-085): rings are drawn by the pieces of a
// fixed cut of every pin's ring tile, each holding its own frames. These tests drive the layer
// directly over a plain LVGL map (coloured blocks, pin discs, room outlines), so every piece can
// be compared with what the per-tile layer composed for the same pixels.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "headless.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker.h"
#include "pulse_layer.h"

using namespace hearthmap;
using namespace hearthmap::ui;
using hearthmap::host::HeadlessDisplay;
using hearthmap::ui::detail::PulseBudget;
using hearthmap::ui::detail::PulseLayer;
using hearthmap::ui::detail::PulsePieceView;
using hearthmap::ui::detail::PulseStats;

namespace {

constexpr std::size_t kMuch = 256U * 1024U * 1024U;
constexpr lv_point_t kMapAt{32, 24};
constexpr lv_point_t kMapSize{640, 480};

/// Pins (map px), the rooms' outlines (map px, closed), and which pins and rooms pulse.
struct Scene {
  std::vector<lv_point_t> pins;
  std::vector<std::vector<lv_point_precise_t>> rooms;
  std::vector<std::size_t> rings_on;
  std::vector<std::size_t> rooms_on;
  /// Per pin, the layers it can pulse on (PulseLayer's pin_layers); empty: every pin on layer 0.
  std::vector<std::uint8_t> layers;
};

std::vector<lv_point_precise_t> rect_outline(lv_value_precise_t x0, lv_value_precise_t y0,
                                             lv_value_precise_t x1, lv_value_precise_t y1) {
  return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}, {x0, y0}};
}

/// Two rings whose tiles overlap, with a third pin (not pulsing) cutting both.
Scene two_rings() {
  Scene s;
  s.pins = {{200, 200}, {244, 214}, {222, 150}};
  s.rings_on = {0, 1};
  return s;
}

/// Three rings in a triangle: pixels three tiles hold.
Scene three_rings() {
  Scene s;
  s.pins = {{300, 240}, {340, 240}, {320, 276}};
  s.rings_on = {0, 1, 2};
  return s;
}

/// A dense row of six rings 32 px apart, two watered pins between them and below.
Scene dense_row() {
  Scene s;
  for (int i = 0; i < 6; ++i) s.pins.push_back(lv_point_t{140 + 32 * i, 120});
  s.pins.push_back(lv_point_t{190, 170});
  s.pins.push_back(lv_point_t{290, 180});
  s.rings_on = {0, 1, 2, 3, 4, 5};
  return s;
}

/// Two overlapping rings over the walls of two pulsing rooms that share one.
Scene rings_over_rooms() {
  Scene s;
  s.pins = {{400, 300}, {430, 330}, {150, 400}};
  s.rooms = {rect_outline(300, 220, 420, 380), rect_outline(420, 220, 560, 380)};
  s.rings_on = {0, 1};
  s.rooms_on = {0, 1};
  return s;
}

/// A map with something to capture (blocks of colour, a pin disc per pin) and a pulse layer.
struct Fixture {
  HeadlessDisplay display{800, 600};
  lv_obj_t* map = nullptr;
  std::vector<lv_obj_t*> blocks;  ///< the background: recolour() changes every capture
  std::vector<lv_obj_t*> pins;
  std::unique_ptr<PulseLayer> layer;

  Fixture(const Scene& s, std::size_t memory, std::uint32_t min_divisor = 1,
          std::uint32_t max_invalidations = PulseLayer::kMaxInvalidationsPerTick,
          Worker* worker = nullptr) {
    map = lv_obj_create(display.screen());
    lv_obj_remove_style_all(map);
    lv_obj_set_pos(map, kMapAt.x, kMapAt.y);
    lv_obj_set_size(map, kMapSize.x, kMapSize.y);
    blocks.push_back(block(0, 0, kMapSize.x, kMapSize.y, 0x203040));
    for (int i = 0; i < 6; ++i) {
      blocks.push_back(block(40 + 100 * i, 60 + 37 * i, 90, 260,
                             0x305020 + 0x101010 * static_cast<std::uint32_t>(i)));
    }
    for (const lv_point_t& p : s.pins) {
      lv_obj_t* pin = block(p.x - 9, p.y - 9, 18, 18, 0xE0D0B0);
      lv_obj_set_style_radius(pin, LV_RADIUS_CIRCLE, 0);
      pins.push_back(pin);
    }
    PulseBudget b;
    b.memory_bytes = memory;
    b.min_divisor = min_divisor;
    b.max_invalidations = max_invalidations;
    b.worker = worker;
    layer = std::make_unique<PulseLayer>(map, kMapAt, kMapSize, s.rooms, s.pins, pins, b,
                                         cpu_sprite_composer(), s.layers);
    lv_obj_update_layout(display.screen());
  }

  lv_obj_t* block(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h,
                  std::uint32_t colour) {
    lv_obj_t* o = lv_obj_create(map);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
  }

  void recolour() {
    for (lv_obj_t* b : blocks) {
      const lv_color_t c = lv_obj_get_style_bg_color(b, LV_PART_MAIN);
      lv_obj_set_style_bg_color(b, lv_color_hex(lv_color_to_u32(c) ^ 0x102030U), 0);
    }
  }

  void start(const Scene& s) {
    for (std::size_t r : s.rooms_on) layer->set_room(r, true, 0xE04030);
    for (std::size_t p : s.rings_on) layer->set_ring(p, true);
    settle();
  }
  void settle() {
    while (layer->prepare_step()) {
    }
  }
  PulseStats stats() const { return layer->stats(); }
};

/// What every rate step needs for `s` once everything in it pulses.
std::array<std::size_t, 5> needs(const Scene& s) {
  Fixture f(s, kMuch);
  f.start(s);
  return f.stats().need_bytes;
}

/// Every frame of every live piece against the per-tile composition of the same moment, cropped
/// to the piece. The tile is the one the per-tile layer showed there, decided here and not by the
/// layer: the last ring of `on` (the pulsing rings, in config order) whose tile holds the piece.
/// Returns the frames compared; `bad` counts those that differ.
std::size_t compare_with_tiles(Fixture& f, const std::vector<std::size_t>& on, std::size_t& bad) {
  std::map<std::pair<std::size_t, std::uint32_t>, BulkBuffer<std::uint16_t>> refs;
  std::size_t compared = 0;
  for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
    const PulsePieceView v = f.layer->piece_view(i);
    if (!v.live) continue;
    REQUIRE(v.frames != nullptr);
    constexpr std::size_t kNone = ~std::size_t{0};
    std::size_t top = kNone;
    for (std::size_t r : on) {
      const lv_area_t a = f.layer->ring_tile(r);
      if (v.area.x1 >= a.x1 && v.area.x2 <= a.x2 && v.area.y1 >= a.y1 && v.area.y2 <= a.y2) {
        top = r;
      }
    }
    REQUIRE(top != kNone);  // a live piece lies inside a pulsing ring's tile
    const lv_area_t tile = f.layer->ring_tile(top);
    const auto pw = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const auto ph = static_cast<std::size_t>(lv_area_get_height(&v.area));
    const auto tw = static_cast<std::size_t>(lv_area_get_width(&tile));
    for (std::uint32_t k = 0; k < v.count; ++k) {
      const std::uint32_t moment = k * v.frame_ms;
      auto& ref = refs[{top, moment}];
      if (ref.empty()) REQUIRE(f.layer->tile_reference(top, moment, ref));
      const std::uint16_t* frame = v.frames + static_cast<std::size_t>(k) * pw * ph;
      bool same = true;
      for (std::size_t y = 0; y < ph && same; ++y) {
        const std::uint16_t* row = ref.data() +
                                   (static_cast<std::size_t>(v.area.y1 - tile.y1) + y) * tw +
                                   static_cast<std::size_t>(v.area.x1 - tile.x1);
        same = std::equal(row, row + pw, frame + y * pw);
      }
      bad += same ? 0U : 1U;
      ++compared;
    }
  }
  return compared;
}

/// The screen at `t_ms` as LVGL draws it, every ring piece on the frame the layer's clock picks.
void draw_at(Fixture& f, std::uint32_t t_ms) {
  f.display.set_time_ms(t_ms);
  f.layer->set_defer(true);  // no cap on how many pieces move in one tick
  f.layer->tick(t_ms);
  for (const PulseLayer::Due& d : f.layer->take_due()) {
    d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
    lv_obj_invalidate(d.image);
  }
  lv_obj_invalidate(f.display.screen());
  f.display.render();
}

/// Every screen pixel inside a pulsing ring's tile, at `t_ms`, against what the per-tile layer
/// showed there, decided here and not by the layer's planning: the tile on top at a pixel is the
/// last pulsing ring's, in config order, whose tile holds it (tiles were drawn in config order,
/// D-070), and it showed its own composition for the moment its clock picked (the frame time at
/// this rate step, counted from the start of the cycle). Returns the pixels that differ;
/// `checked` and `overlap` count the pixels compared and those two or more tiles hold.
std::size_t screen_against_tiles(Fixture& f, const Scene& s, std::uint32_t t_ms,
                                 std::uint32_t rate3, std::size_t& checked, std::size_t& overlap) {
  draw_at(f, t_ms);
  const std::uint32_t fm = PulseLayer::kRingFrameMs * rate3 / 3U;
  const std::uint32_t moment = (t_ms % PulseLayer::kCycleMs) / fm * fm;
  std::map<std::size_t, BulkBuffer<std::uint16_t>> refs;
  const std::vector<std::uint16_t>& fb = f.display.framebuffer();
  const auto sw = static_cast<std::size_t>(f.display.width());
  std::size_t bad = 0;
  for (std::int32_t y = 0; y < f.display.height(); ++y) {
    for (std::int32_t x = 0; x < f.display.width(); ++x) {
      std::size_t top = s.pins.size(), holders = 0;
      for (std::size_t r : s.rings_on) {  // config order: s.rings_on is sorted
        const lv_area_t a = f.layer->ring_tile(r);
        if (x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) continue;
        ++holders;
        top = r;
      }
      if (holders == 0) continue;
      auto& ref = refs[top];
      if (ref.empty()) REQUIRE(f.layer->tile_reference(top, moment, ref));
      const lv_area_t a = f.layer->ring_tile(top);
      const auto tw = static_cast<std::size_t>(lv_area_get_width(&a));
      const std::uint16_t want =
          ref[static_cast<std::size_t>(y - a.y1) * tw + static_cast<std::size_t>(x - a.x1)];
      ++checked;
      overlap += holders > 1 ? 1U : 0U;
      bad += fb[static_cast<std::size_t>(y) * sw + static_cast<std::size_t>(x)] == want ? 0U : 1U;
    }
  }
  return bad;
}

std::size_t union_px(const Fixture& f, const std::vector<std::size_t>& rings) {
  std::vector<std::uint8_t> mask(800U * 600U, 0);
  std::size_t n = 0;
  for (std::size_t r : rings) {
    const lv_area_t a = f.layer->ring_tile(r);
    for (std::int32_t y = a.y1; y <= a.y2; ++y) {
      for (std::int32_t x = a.x1; x <= a.x2; ++x) {
        std::uint8_t& m = mask[static_cast<std::size_t>(y) * 800U + static_cast<std::size_t>(x)];
        n += m == 0 ? 1U : 0U;
        m = 1;
      }
    }
  }
  return n;
}

bool contains(const std::vector<std::size_t>& v, std::size_t x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

/// Counts the port's bytes held, so a peak can be read against need_at().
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

/// Installs a memory port for one test. restore() puts the system's back and says whether it
/// could (nothing still held from the port); if a fatal assertion skips it, the destructor puts
/// it back, so no later test allocates through a port that has gone. Declare it before the
/// fixtures, so they release their buffers first.
struct InstalledPort {
  explicit InstalledPort(BulkMemory* m) { REQUIRE(set_bulk_memory(m)); }
  ~InstalledPort() {
    if (!restored) (void)set_bulk_memory(nullptr);
  }
  InstalledPort(const InstalledPort&) = delete;
  InstalledPort& operator=(const InstalledPort&) = delete;
  bool restore() {
    restored = set_bulk_memory(nullptr);
    return restored;
  }
  bool restored = false;
};

}  // namespace

TEST_CASE("room outlines: the opacity table is the cosine ease, committed, within a margin") {
  // PulseLayer::kRoomOpa is committed as numbers so no libm's std::cos can move it (the float
  // expression it came from sits on a whole number at steps 4, 8, 16 and 20). Recomputed here in
  // long double: each entry is the truncated ease, or, where the ease lies within 1e-3 of a
  // whole number (where one ulp of float decides), that whole number or the one below it. And it
  // is symmetric, as a cosine is.
  constexpr std::size_t n = PulseLayer::kRoomOpa.size();
  REQUIRE(n == PulseLayer::kCycleMs / PulseLayer::kRoomStepMs);
  const long double lo = theme::kRoomPulseMinOpa;
  const long double two_pi = 6.283185307179586476925286766559L;
  std::size_t edges = 0;
  for (std::size_t s = 0; s < n; ++s) {
    CAPTURE(s);
    const long double ease =
        0.5L - 0.5L * std::cos(two_pi * static_cast<long double>(s) / static_cast<long double>(n));
    const long double v = lo + (255.0L - lo) * ease + 0.5L;
    const long double whole = std::round(v);
    const int got = PulseLayer::kRoomOpa[s];
    if (std::fabs(v - whole) < 1e-3L) {
      ++edges;
      CHECK((got == static_cast<int>(whole) || got == static_cast<int>(whole) - 1));
    } else {
      CHECK(got == static_cast<int>(std::floor(v)));
    }
    CHECK(PulseLayer::kRoomOpa[s] == PulseLayer::kRoomOpa[(n - s) % n]);
  }
  CHECK(edges == 4U);  // steps 4, 8, 16 and 20: the knife edges the table removes
}

TEST_CASE("ring pieces: disjoint, inside or outside every tile, and the union of the tiles") {
  const Scene s = dense_row();
  Fixture f(s, kMuch);
  std::vector<lv_area_t> areas;
  for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
    const PulsePieceView v = f.layer->piece_view(i);
    areas.push_back(v.area);
    // Inside every tile its cover names, and meeting no other.
    for (std::size_t r = 0; r < s.pins.size(); ++r) {
      const lv_area_t t = f.layer->ring_tile(r);
      const bool meets =
          v.area.x1 <= t.x2 && t.x1 <= v.area.x2 && v.area.y1 <= t.y2 && t.y1 <= v.area.y2;
      const bool inside =
          v.area.x1 >= t.x1 && v.area.x2 <= t.x2 && v.area.y1 >= t.y1 && v.area.y2 <= t.y2;
      CHECK(contains(v.cover, r) == inside);
      CHECK((meets == inside));
    }
    CHECK(lv_area_get_width(&v.area) <= 128);  // a presenter's block
    CHECK(lv_area_get_height(&v.area) <= 128);
    CHECK(v.area.x1 % theme::kTileAlign == 0);  // aligned (D-053)
    CHECK((v.area.x2 + 1) % theme::kTileAlign == 0);
  }
  std::size_t px = 0, overlaps = 0;
  for (std::size_t i = 0; i < areas.size(); ++i) {
    px += static_cast<std::size_t>(lv_area_get_size(&areas[i]));
    for (std::size_t j = i + 1; j < areas.size(); ++j) {
      const lv_area_t& a = areas[i];
      const lv_area_t& b = areas[j];
      overlaps += (a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2) ? 1U : 0U;
    }
  }
  std::vector<std::size_t> all;
  for (std::size_t r = 0; r < s.pins.size(); ++r) all.push_back(r);
  CHECK(overlaps == 0U);
  CHECK(px == union_px(f, all));
}

TEST_CASE("ring pieces: every frame equals the per-tile composition, at every rate step") {
  const std::vector<std::pair<const char*, Scene>> scenes = {
      {"two rings", two_rings()},
      {"three rings", three_rings()},
      {"a dense row", dense_row()},
      {"rings over pulsing rooms", rings_over_rooms()}};
  for (const auto& named : scenes) {
    const char* name = named.first;
    const Scene& s = named.second;
    const std::array<std::size_t, 5> need = needs(s);
    for (std::size_t step = 0; step < 5; ++step) {
      CAPTURE(name);
      CAPTURE(step);
      Fixture f(s, need[step]);  // exactly this step's need: the ladder takes this step
      f.start(s);
      const PulseStats st = f.stats();
      REQUIRE(st.frame_rate3 == PulseLayer::kRateLadder3[step]);
      REQUIRE(st.rings_shown == s.rings_on.size());
      std::size_t bad = 0;
      const std::size_t compared = compare_with_tiles(f, s.rings_on, bad);
      CHECK(compared >= 48U * 3U / PulseLayer::kRateLadder3[step]);
      CHECK(bad == 0U);
      const char* why = "";
      const bool ok = f.layer->verify_shown(&why);
      INFO(why);
      CHECK(ok);
    }
  }
}

TEST_CASE("ring pieces: the screen shows the tile on top at every pixel, at every rate step") {
  // Overlapping rings of different phases, drawn by LVGL at moments across the cycle (and between
  // frame boundaries): every pixel of every pulsing tile, and above all where tiles overlap, is
  // what the tile on top showed before frames were stored per piece. The tile on top is decided
  // by the test (screen_against_tiles()), so a wrong owner in the layer's planning shows here.
  const std::vector<std::pair<const char*, Scene>> scenes = {
      {"two rings", two_rings()},
      {"three rings", three_rings()},
      {"a dense row", dense_row()},
      {"rings over pulsing rooms", rings_over_rooms()}};
  for (const auto& named : scenes) {
    const char* name = named.first;
    const Scene& s = named.second;
    const std::array<std::size_t, 5> need = needs(s);
    for (std::size_t step = 0; step < 5; ++step) {
      CAPTURE(name);
      CAPTURE(step);
      Fixture f(s, need[step]);
      f.start(s);
      const PulseStats st = f.stats();
      REQUIRE(st.frame_rate3 == PulseLayer::kRateLadder3[step]);
      REQUIRE(st.rings_shown == s.rings_on.size());
      for (const std::uint32_t t : {0U, 205U, 433U, 811U, 1190U, 1583U, 1584U + 700U}) {
        CAPTURE(t);
        std::size_t checked = 0, overlap = 0;
        const std::size_t bad =
            screen_against_tiles(f, s, t, PulseLayer::kRateLadder3[step], checked, overlap);
        CHECK(overlap > 0U);
        CHECK(checked > overlap);
        CHECK(bad == 0U);
      }
    }
  }
}

TEST_CASE("ring pieces: the need is the measured peak of a rebuild, for 1 to 6 rings, every step") {
  // A dense row: every piece rebuilt while the old sets play (the whole background is
  // recoloured, so no recapture equals the last). The peak of what the layer says it holds, and
  // of what the memory port really holds, is exactly need_at() for the step it runs at.
  CountingMemory mem;
  InstalledPort port(&mem);
  {
    const Scene row = dense_row();
    for (std::size_t n = 1; n <= 6; ++n) {
      Scene s = row;
      s.rings_on.assign(row.rings_on.begin(),
                        row.rings_on.begin() + static_cast<std::ptrdiff_t>(n));
      s.rooms = {rect_outline(120, 100, 330, 260)};
      s.rooms_on = {0};
      const std::array<std::size_t, 5> need = needs(s);
      for (std::size_t step = 0; step < 5; ++step) {
        CAPTURE(n);
        CAPTURE(step);
        Fixture f(s, need[step]);
        const std::size_t idle = f.stats().tile_bytes;
        const std::size_t held0 = mem.held;
        f.start(s);
        PulseStats st = f.stats();
        REQUIRE(st.frame_rate3 == PulseLayer::kRateLadder3[step]);
        REQUIRE(st.rings_shown == n);
        CHECK(mem.held - held0 == st.tile_bytes - idle);  // the accounting is the port's
        const std::uint32_t kept = st.sets_kept;
        f.recolour();
        f.layer->mark_all_dirty(false);
        std::size_t peak = 0, peak_held = 0;
        bool more = true;
        while (more) {
          more = f.layer->prepare_step();
          peak = std::max(peak, f.stats().tile_bytes);
          peak_held = std::max(peak_held, mem.held - held0);
        }
        st = f.stats();
        CHECK(st.sets_kept == kept);  // every unit was rebuilt
        CHECK(peak == st.need_bytes[step]);
        CHECK(peak_held == peak - idle);
        CHECK(st.tile_bytes <= need[step]);
      }
    }
  }
  CHECK(port.restore());
}

TEST_CASE("ring pieces: the dense row holds each pixel's frames once, at /2") {
  // Pinned bytes: the staging, then per live piece its two captures and 24 frames with their
  // guard words and padding row; the pieces' pixels are the union of the tiles. A frame set per
  // tile held the overlap once per tile (the tiles here sum to well over their union).
  const Scene s = dense_row();
  Fixture f(s, kMuch, 2);
  f.start(s);
  const PulseStats st = f.stats();
  REQUIRE(st.frame_rate3 == 6);
  std::size_t tiles = 0;
  for (std::size_t r : s.rings_on) {
    const lv_area_t a = f.layer->ring_tile(r);
    tiles += static_cast<std::size_t>(lv_area_get_size(&a));
  }
  const std::size_t u = union_px(f, s.rings_on);
  REQUIRE(tiles > 2U * u);  // the case under test: heavy overlap
  std::size_t staging = 0, bytes = 0, px = 0;
  for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
    const PulsePieceView v = f.layer->piece_view(i);
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t n = static_cast<std::size_t>(lv_area_get_size(&v.area));
    staging = std::max(staging, n);
    if (!v.live) continue;
    px += n;
    bytes += n * 4U + (n * 24U + 32U + w) * 2U;
  }
  CHECK(px == u);
  CHECK(st.ring_unit_px == u);
  CHECK(st.tile_bytes == staging * 4U + bytes);
  MESSAGE("dense row at /2: " << st.tile_bytes << " bytes, " << u << " px of " << tiles
                              << " in the tiles");
  CHECK(st.tile_bytes == 1886496U);
}

TEST_CASE("ring pieces: a ring starting or stopping rebuilds only the pieces whose pixels change") {
  // The middle of the row (every piece of its tile is also a neighbour's) and its end (whose
  // tile has pieces no other ring holds).
  for (const std::size_t k : {std::size_t{2}, std::size_t{5}}) {
    CAPTURE(k);
    const Scene s = dense_row();
    Fixture f(s, kMuch);
    f.start(s);
    std::vector<bool> was_live;
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      was_live.push_back(f.layer->piece_view(i).live);
    }

    // Off: the pieces only its tile held are freed; the live pieces its ring reached are rebuilt
    // (they drew it); every other piece keeps its set, uncaptured (nothing else changed there).
    std::size_t freed = 0, rebuilt = 0;
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      bool live_after = false;
      for (std::size_t r : v.cover) live_after = live_after || (contains(s.rings_on, r) && r != k);
      if (was_live[i] && !live_after) ++freed;
      if (live_after && contains(v.near, k)) ++rebuilt;
    }
    REQUIRE((freed > 0U) == (k == 5));
    REQUIRE(rebuilt > 0U);
    PulseStats before = f.stats();
    f.layer->set_ring(k, false);
    f.settle();
    PulseStats after = f.stats();
    std::size_t freed_seen = 0;
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      if (was_live[i] && !v.live) freed_seen += v.frames == nullptr ? 1U : 0U;
    }
    CHECK(freed_seen == freed);
    CHECK(after.sets_built - before.sets_built == rebuilt);
    CHECK(after.captures - before.captures == rebuilt);
    CHECK(after.sets_kept == before.sets_kept);
    CHECK(after.rings_shown == s.rings_on.size() - 1U);

    // On again: the pieces it reaches are rebuilt, and those of its tile no other pulsing ring
    // held are built; the rest of its tile (held by a neighbour, out of its reach) keeps its set.
    std::size_t built = 0;
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      const bool in_tile = contains(v.cover, k);
      if ((in_tile && !v.live) || (v.live && contains(v.near, k))) ++built;
    }
    before = after;
    f.layer->set_ring(k, true);
    // While its pieces are rebuilt the ring stays hidden: it appears whole, with every piece of
    // its tile showing it (D-085).
    bool shown_early = false, more = true;
    while (more) {
      more = f.layer->prepare_step();
      if (!more) break;
      shown_early = shown_early || !lv_obj_is_hidden(f.layer->ring_objects()[k]);
    }
    CHECK_FALSE(shown_early);
    after = f.stats();
    CHECK(after.sets_built - before.sets_built == built);
    CHECK(after.captures - before.captures == built);
    CHECK(after.sets_kept == before.sets_kept);
    CHECK(after.rings_shown == s.rings_on.size());
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[k]));
    std::size_t bad = 0;
    CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
    CHECK(bad == 0U);
  }
}

TEST_CASE("ring pieces: a ring shows only once every piece of its tile shows it") {
  // Stepped one unit at a time after a ring starts: whenever its marker shows, every piece of its
  // tile shows a frame equal to the per-tile composition (with the new ring in it), and not one
  // step earlier. Two scenes: the last of three rings in a triangle, and a ring in the middle of
  // the dense row, every piece of whose tile a neighbour already shows (so each of those pieces
  // shows before the ring does, playing a set without it).
  const std::vector<std::pair<Scene, std::size_t>> cases = {{three_rings(), 2}, {dense_row(), 3}};
  for (const auto& c : cases) {
    const Scene& s = c.first;
    const std::size_t late = c.second;
    CAPTURE(late);
    Fixture f(s, kMuch);
    Scene first = s;
    first.rings_on.erase(std::find(first.rings_on.begin(), first.rings_on.end(), late));
    f.start(first);
    f.layer->set_ring(late, true);
    bool checked = false, more = true;
    std::size_t steps = 0, hidden_steps = 0;
    while (more) {
      more = f.layer->prepare_step();
      ++steps;
      // Shown means every piece of its tile plays a set built while it pulsed.
      bool all_current = true;
      for (std::size_t n : f.layer->pieces_of_ring(late)) {
        const PulsePieceView v = f.layer->piece_view(n);
        all_current = all_current && v.shown;
      }
      if (lv_obj_is_hidden(f.layer->ring_objects()[late])) {
        ++hidden_steps;
        continue;
      }
      checked = true;
      CHECK(all_current);
      std::size_t bad = 0;
      CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
      CHECK(bad == 0U);
    }
    CHECK(checked);
    CHECK(hidden_steps > 2U);  // it waited while its pieces were built
    CHECK(hidden_steps < steps);
  }
}

TEST_CASE("ring pieces: a ring left waiting for memory rebuilds nothing") {
  // Three rings of the row fit at /8, a fourth does not: starting it changes no piece's pulses
  // (it is not admitted), so nothing is captured or built, and the three keep showing.
  const Scene row = dense_row();
  Scene three = row;
  three.rings_on = {0, 1, 2};
  std::size_t budget = 0;
  {
    Fixture probe(three, kMuch, 8);
    probe.start(three);
    budget = probe.stats().need_bytes[4];
  }
  Fixture f(three, budget, 8);
  f.start(three);
  const PulseStats before = f.stats();
  REQUIRE(before.rings_shown == 3U);
  f.layer->set_ring(3, true);
  f.settle();
  const PulseStats after = f.stats();
  CHECK(after.rings_shown == 3U);
  CHECK(lv_obj_is_hidden(f.layer->ring_objects()[3]));
  CHECK(after.captures == before.captures);
  CHECK(after.sets_built == before.sets_built);
  CHECK(after.sets_kept == before.sets_kept);
  const char* why = "";
  const bool ok = f.layer->verify_shown(&why);
  INFO(why);
  CHECK(ok);
}

TEST_CASE("ring pieces: each layer's tiles are cut only by the pins that can pulse on it") {
  // The dense row's six rings pulse on layer 0; its two other pins (and a third, far away) only
  // on layer 1, as climate pins never pulse on soil. Layer 0's cut is the cut of its six tiles
  // alone: the two pins between them no longer split them into more, smaller pieces.
  Scene s = dense_row();
  s.pins.push_back(lv_point_t{520, 380});
  s.layers = {1, 1, 1, 1, 1, 1, 2, 2, 2};
  Scene alone = dense_row();  // the six rings' pins only
  alone.pins.resize(6);
  Fixture f(s, kMuch);
  Fixture ref(alone, kMuch);
  Fixture all_pins(dense_row(), kMuch);  // every pin cuts (no pin_layers)
  auto areas = [](const Fixture& x) {
    std::vector<std::array<std::int32_t, 4>> v;
    for (std::size_t i = 0; i < x.layer->piece_count(); ++i) {
      const lv_area_t a = x.layer->piece_view(i).area;
      v.push_back({a.x1, a.y1, a.x2, a.y2});
    }
    std::sort(v.begin(), v.end());
    return v;
  };
  CHECK(areas(f) == areas(ref));
  REQUIRE(all_pins.layer->piece_count() > f.layer->piece_count());
  const std::size_t slots = f.layer->present_slots();

  // Layer 0: every frame is the per-tile composition (the tile on top decided by the test).
  f.start(s);
  REQUIRE(f.stats().rings_shown == 6U);
  std::size_t bad = 0;
  CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
  CHECK(bad == 0U);

  // To layer 1 with the six still on (the Screen turns them off after the switch): the pieces
  // are laid out as layer 1's cut, none of the six shows, holds frames or counts in the need.
  f.layer->set_layer(1);
  CHECK(f.layer->present_slots() == slots);  // sized once, for the largest cut
  f.settle();
  PulseStats st = f.stats();
  CHECK(st.rings_shown == 0U);
  CHECK(st.ring_units == 0U);
  for (std::size_t r = 0; r < 6; ++r) CHECK(lv_obj_is_hidden(f.layer->ring_objects()[r]));
  std::vector<std::size_t> one;
  for (std::size_t r = 6; r < 9; ++r) one.push_back(r);
  for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
    for (std::size_t r : f.layer->piece_view(i).cover) CHECK(contains(one, r));
  }
  for (std::size_t r = 0; r < 6; ++r) f.layer->set_ring(r, false);
  for (std::size_t r : one) f.layer->set_ring(r, true);
  f.settle();
  st = f.stats();
  CHECK(st.rings_shown == 3U);
  CHECK(st.ring_unit_px == union_px(f, one));
  bad = 0;
  CHECK(compare_with_tiles(f, one, bad) > 0U);
  CHECK(bad == 0U);
  const char* why = "";
  bool ok = f.layer->verify_shown(&why);
  INFO(why);
  CHECK(ok);

  // And back: layer 0's cut again, its rings shown whole and right.
  for (std::size_t r : one) f.layer->set_ring(r, false);
  f.layer->set_layer(0);
  for (std::size_t r : s.rings_on) f.layer->set_ring(r, true);
  f.settle();
  CHECK(areas(f) == areas(ref));
  CHECK(f.stats().rings_shown == 6U);
  bad = 0;
  CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
  CHECK(bad == 0U);
  ok = f.layer->verify_shown(&why);
  CHECK(ok);
}

TEST_CASE("ring pieces: a layer no pin feeds has an empty cut, and switching to it lays none out") {
  // Pins on layer 0 only (Temperature, say), and layer 3 (Air) enabled with no pin feeding it:
  // set_layer(3) must leave no piece of layer 0's cut in place (the pieces, their images and
  // pieces_of_ring() would otherwise keep describing layer 0 under the Air tab).
  Scene s = two_rings();
  s.layers = {1, 1, 1};
  Fixture f(s, kMuch);
  f.start(s);
  REQUIRE(f.layer->piece_count() > 0U);
  REQUIRE_FALSE(f.layer->pieces_of_ring(0).empty());
  for (std::size_t r : s.rings_on) f.layer->set_ring(r, false);
  f.layer->set_layer(3);
  f.settle();
  CHECK(f.layer->piece_count() == 0U);
  CHECK(f.layer->pieces_of_ring(0).empty());
  CHECK(f.stats().ring_pieces == 0U);
  CHECK(f.stats().ring_units == 0U);
  // And back: layer 0's cut again, its rings shown and right.
  f.layer->set_layer(0);
  for (std::size_t r : s.rings_on) f.layer->set_ring(r, true);
  f.settle();
  CHECK(f.stats().rings_shown == s.rings_on.size());
  std::size_t bad = 0;
  CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
  CHECK(bad == 0U);
}

namespace {
/// Refuses, while armed, every allocation of exactly `bytes` (one piece's frame set), or with
/// `all`, every pixel-sized one (a container's growth cannot fail softly, so those are let by).
struct RefuseSize final : BulkMemory {
  std::size_t bytes = 0;
  bool armed = false;
  bool all = false;
  std::size_t refused = 0;
  void* allocate(std::size_t n, std::size_t align) override {
    if (armed && (n == bytes || (all && n >= 1024U))) {
      ++refused;
      return nullptr;
    }
    return system_bulk_memory().allocate(n, align);
  }
  void deallocate(void* p, std::size_t n) override { system_bulk_memory().deallocate(p, n); }
};

/// The outline cell images shown now.
std::size_t outline_cells_shown(const Fixture& f) {
  std::size_t n = 0;
  lv_obj_t* box = f.layer->outline_object();
  for (std::uint32_t i = 0; i < lv_obj_get_child_count(box); ++i) {
    n += lv_obj_is_hidden(lv_obj_get_child(box, static_cast<std::int32_t>(i))) ? 0U : 1U;
  }
  return n;
}
}  // namespace

TEST_CASE(
    "ring pieces: a refused rebuild of a shared piece frees it, hiding the rings sharing it") {
  // Both rings of two_rings() hold the pieces where their tiles overlap. One of those is rebuilt
  // (the map under it changed) and the port refuses its new frame set: the piece is freed, so
  // both rings wait for it, hidden (a ring appears whole), rather than show frames that are no
  // longer what would be built. It is counted as starved, nothing spins, and the next change
  // under it (or the retry) builds it, both rings back and right.
  RefuseSize mem;
  InstalledPort port(&mem);
  {
    const Scene s = two_rings();
    Fixture f(s, kMuch);
    f.start(s);
    REQUIRE(f.stats().rings_shown == 2U);
    std::size_t shared = f.layer->piece_count();
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      if (v.cover.size() == 2U) shared = i;
    }
    REQUIRE(shared < f.layer->piece_count());
    const PulsePieceView v = f.layer->piece_view(shared);
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
    mem.bytes = (px * v.count + 32U + w) * 2U;  // its set: frames, guard words, padding row
    mem.armed = true;
    const PulseStats before = f.stats();
    f.recolour();
    f.layer->mark_dirty(v.area);
    f.settle();
    PulseStats st = f.stats();
    CHECK(mem.refused >= 1U);
    CHECK(st.alloc_failures > before.alloc_failures);
    CHECK(st.sets_built == before.sets_built);
    CHECK(st.rings_shown == 0U);
    CHECK(st.starved_units == 1U);
    for (std::size_t r : s.rings_on) CHECK(lv_obj_is_hidden(f.layer->ring_objects()[r]));
    const PulsePieceView after = f.layer->piece_view(shared);
    CHECK_FALSE(after.shown);
    CHECK(after.frames == nullptr);  // the old set, no longer what would be built, is gone
    const char* why = "";
    bool ok = f.layer->verify_shown(&why);
    INFO(why);
    CHECK(ok);
    // It waits (no retry spinning under pressure) until something changes under it again.
    CHECK_FALSE(f.layer->pending());
    mem.armed = false;
    f.layer->mark_dirty(v.area);
    f.settle();
    st = f.stats();
    CHECK(st.sets_built == before.sets_built + 1U);
    CHECK(st.rings_shown == 2U);
    CHECK(st.starved_units == 0U);
    f.layer->mark_all_dirty(false);  // the rest of the map was recoloured too
    f.settle();
    std::size_t bad = 0;
    CHECK(compare_with_tiles(f, s.rings_on, bad) > 0U);
    CHECK(bad == 0U);
    ok = f.layer->verify_shown(&why);
    CHECK(ok);
  }
  CHECK(port.restore());
}

TEST_CASE(
    "ring pieces: a refused rebuild for a starting ring hides both rings, then both show right") {
  // two_rings(), ring 0 pulsing: a piece both tiles hold plays a set planned for ring 0 alone.
  // Ring 1 starts and the piece's new set is refused: the piece is freed, so ring 0 waits for it
  // too, and ring 1 never shows on frames that do not draw it. A recheck that changes nothing
  // (ring 2 starting and left waiting for memory) asks for it again and is refused again. Once
  // memory is back it is rebuilt with ring 1, and every frame is the per-tile composition.
  RefuseSize mem;
  InstalledPort port(&mem);
  {
    const Scene s = two_rings();
    std::size_t two = 0, three = 0;  // the coarsest step's need with rings 0, 1 and 0, 1, 2
    {
      Fixture g(s, kMuch);
      g.start(s);
      two = g.stats().need_bytes[4];
      g.layer->set_ring(2, true);
      three = g.stats().need_bytes[4];
    }
    REQUIRE(two < three);
    Scene first = s;
    first.rings_on = {0};
    Fixture f(s, (two + three) / 2);  // rings 0 and 1 fit; ring 2 is left waiting
    f.start(first);
    std::size_t shared = f.layer->piece_count();
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      if (v.cover.size() == 2U && contains(v.near, 2U)) shared = i;
    }
    REQUIRE(shared < f.layer->piece_count());
    const PulsePieceView v = f.layer->piece_view(shared);
    REQUIRE(v.shown);
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
    mem.bytes = (px * v.count + 32U + w) * 2U;
    mem.armed = true;
    f.layer->set_ring(1, true);
    f.settle();
    REQUIRE(mem.refused >= 1U);
    CHECK(f.layer->piece_view(shared).frames == nullptr);
    CHECK(lv_obj_is_hidden(f.layer->ring_objects()[1]));
    CHECK(lv_obj_is_hidden(f.layer->ring_objects()[0]));  // it shares the freed piece
    f.layer->set_ring(2, true);  // left waiting: nothing the piece plans changes
    f.settle();
    CHECK(f.stats().rings_shown == 0U);
    const char* why = "";
    bool ok = f.layer->verify_shown(&why);
    INFO(why);
    CHECK(ok);
    // Memory again: rebuilt with ring 1, and every frame is the per-tile composition.
    mem.armed = false;
    f.layer->set_ring(2, false);
    f.layer->mark_dirty(v.area);
    f.settle();
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[0]));
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[1]));
    std::size_t bad = 0;
    CHECK(compare_with_tiles(f, {0, 1}, bad) > 0U);
    CHECK(bad == 0U);
    ok = f.layer->verify_shown(&why);
    CHECK(ok);
  }
  CHECK(port.restore());
}

TEST_CASE(
    "ring pieces: a refused rebuild after a ring stops frees the piece and is retried on time") {
  // two_rings(), both pulsing. Ring 1 stops; a piece both tiles hold must be rebuilt without it,
  // and the port refuses the new set. At once the piece is freed: the stopped ring's arc is not
  // animated in it, ring 0 waits for it (hidden), the unit counts as starved, and nothing is
  // asked again at once. kStarveRetryMs later it is asked again whether or not anything changed
  // under it: given memory it is rebuilt without ring 1; refused again it stays freed and is
  // asked again after another period.
  RefuseSize mem;
  InstalledPort port(&mem);
  {
    const Scene s = two_rings();
    Fixture f(s, kMuch);
    std::uint32_t t = 10000;
    f.display.set_time_ms(t);
    f.start(s);
    REQUIRE(f.stats().rings_shown == 2U);
    std::size_t shared = f.layer->piece_count();
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      if (f.layer->piece_view(i).cover.size() == 2U) shared = i;
    }
    REQUIRE(shared < f.layer->piece_count());
    const PulsePieceView v = f.layer->piece_view(shared);
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
    mem.bytes = (px * v.count + 32U + w) * 2U;
    mem.armed = true;
    f.layer->set_ring(1, false);
    f.settle();
    const char* why = "";
    auto verified = [&f, &why]() { return f.layer->verify_shown(&why); };
    REQUIRE(mem.refused >= 1U);
    CHECK_FALSE(f.layer->piece_view(shared).shown);  // no stopped ring animated
    CHECK(f.layer->piece_view(shared).frames == nullptr);
    CHECK(lv_obj_is_hidden(f.layer->ring_objects()[0]));  // it waits for the piece, whole
    CHECK(lv_obj_is_hidden(f.layer->ring_objects()[1]));
    CHECK(f.stats().starved_units >= 1U);
    CHECK_FALSE(f.layer->pending());
    CHECK(verified());
    INFO(why);
    // Not asked again before its time.
    t += PulseLayer::kStarveRetryMs - PulseLayer::kTickMs;
    f.display.set_time_ms(t);
    f.layer->tick(t);
    CHECK_FALSE(f.layer->pending());
    t += PulseLayer::kTickMs;
    SUBCASE("the retry has memory: rebuilt without the stopped ring") {
      mem.armed = false;
      f.display.set_time_ms(t);
      f.layer->tick(t);
      CHECK(f.layer->pending());
      f.settle();
      CHECK(f.layer->piece_view(shared).shown);
      CHECK(f.stats().starved_units == 0U);
      CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[0]));
      std::size_t bad = 0;
      CHECK(compare_with_tiles(f, {0}, bad) > 0U);
      CHECK(bad == 0U);
      CHECK(verified());
    }
    SUBCASE("the retry is refused too: still freed, asked again after another period") {
      const std::size_t refused = mem.refused;
      f.display.set_time_ms(t);
      f.layer->tick(t);
      CHECK(f.layer->pending());
      f.settle();
      CHECK(mem.refused > refused);
      CHECK_FALSE(f.layer->piece_view(shared).shown);
      CHECK(lv_obj_is_hidden(f.layer->ring_objects()[0]));
      CHECK(f.stats().starved_units >= 1U);
      CHECK_FALSE(f.layer->pending());
      CHECK(verified());
      mem.armed = false;
      t += PulseLayer::kStarveRetryMs;
      f.display.set_time_ms(t);
      f.layer->tick(t);
      f.settle();
      CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[0]));
      std::size_t bad = 0;
      CHECK(compare_with_tiles(f, {0}, bad) > 0U);
      CHECK(bad == 0U);
      CHECK(verified());
    }
  }
  CHECK(port.restore());
}

TEST_CASE(
    "room outlines: a refused rebuild after a colour change hides the outline, not old colours") {
  // Two rooms share a wall, both pulsing. Room 0 turns from Danger's colour to Warn's: every cell
  // its outline passes through is rebuilt (the strokes are where they were, the colour is not),
  // and the port refuses every pixel buffer. Each refused cell is freed, so the outline shows no
  // cell in the old colour (an outline appears whole: it hides until every cell has frames); the
  // cells count as starved. At the retry, given memory, every cell is built in the new colour.
  RefuseSize mem;
  InstalledPort port(&mem);
  {
    Scene s;
    s.pins = {{150, 400}};
    s.rooms = {rect_outline(300, 220, 420, 380), rect_outline(420, 220, 560, 380)};
    s.rooms_on = {0, 1};
    Fixture f(s, kMuch);
    std::uint32_t t = 10000;
    f.display.set_time_ms(t);
    f.start(s);
    const std::size_t cells = outline_cells_shown(f);
    REQUIRE(cells > 0U);
    REQUIRE(f.stats().rooms_animated == 2U);
    const std::uint32_t built = f.stats().sets_built;
    mem.all = true;
    mem.armed = true;
    f.layer->set_room(0, true, 0xE0A030);  // Warn's colour now, same strokes
    f.settle();
    CHECK(mem.refused >= 1U);
    CHECK(f.stats().sets_built == built);
    CHECK(outline_cells_shown(f) == 0U);  // no cell keeps the old colour on screen
    CHECK(f.stats().starved_units > 0U);
    CHECK_FALSE(f.layer->pending());
    mem.armed = false;  // verify_shown() composes reference frames: it needs memory
    const char* why = "";
    bool ok = f.layer->verify_shown(&why);
    INFO(std::string(why));
    CHECK(ok);
    CHECK_FALSE(f.layer->pending());  // nothing asked for before the retry
    t += PulseLayer::kStarveRetryMs;
    f.display.set_time_ms(t);
    f.layer->tick(t);
    f.settle();
    CHECK(f.stats().sets_built > built);
    CHECK(f.stats().starved_units == 0U);
    CHECK(f.stats().rooms_animated == 2U);
    CHECK(outline_cells_shown(f) == cells);
    ok = f.layer->verify_shown(&why);
    CHECK(ok);
  }
  CHECK(port.restore());
}

TEST_CASE("ring pieces: a refused first build of a piece hides only the rings that need it") {
  // Ring 2 of three_rings() starts while 0 and 1 show; a piece only ring 2's tile holds is
  // refused its first set. Ring 2 cannot show (a ring appears whole); 0 and 1 stay shown.
  RefuseSize mem;
  InstalledPort port(&mem);
  {
    const Scene s = three_rings();
    Scene first = s;
    first.rings_on = {0, 1};
    Fixture f(s, kMuch);
    f.start(first);
    REQUIRE(f.stats().rings_shown == 2U);
    std::size_t own = f.layer->piece_count();
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      if (v.cover.size() == 1U && v.cover[0] == 2U) own = i;
    }
    REQUIRE(own < f.layer->piece_count());
    const PulsePieceView v = f.layer->piece_view(own);
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
    mem.bytes = (px * 48U + 32U + w) * 2U;
    mem.armed = true;
    f.layer->set_ring(2, true);
    f.settle();
    CHECK(mem.refused >= 1U);
    CHECK(lv_obj_is_hidden(f.layer->ring_objects()[2]));
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[0]));
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[1]));
    const char* why = "";
    const bool ok = f.layer->verify_shown(&why);
    INFO(why);
    CHECK(ok);
    mem.armed = false;
    f.layer->mark_dirty(v.area);
    f.settle();
    CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[2]));
  }
  CHECK(port.restore());
}

TEST_CASE("ring pieces: a starting ring's arc shows nowhere on screen before the ring does") {
  // Ring 1 starts 64 px right of ring 0, which shows. The piece both tiles hold is on screen (ring
  // 0 shows it) and ring 1's arc reaches it; the pieces only ring 1's tile holds are not. Stepped
  // one unit at a time with the clock still: until ring 1's marker shows, every pixel of the
  // screen is what it was before ring 1 started (no part of its arc in the shared piece ahead of
  // its own pieces); once it shows, every pixel of both tiles is the per-tile composition. Nothing
  // stopped in that change, so this is the wait itself (D-085). Then again with ring 1's own
  // piece refused its first set: nothing shows its arc up to the refusal; after it the shared
  // piece no longer waits on a piece that is not on its way (it would wait until a retry
  // succeeds, which may be never) and is rebuilt, so ring 1's arc shows there with ring 1 hidden
  // and ring 0 shown, until ring 1's retry, given memory, shows it whole.
  Scene s;
  s.pins = {{200, 200}, {264, 200}};
  s.rings_on = {0, 1};
  Scene first = s;
  first.rings_on = {0};
  for (const bool refuse : {false, true}) {
    CAPTURE(refuse);
    RefuseSize mem;
    InstalledPort port(&mem);
    {
      Fixture f(s, kMuch);
      constexpr std::uint32_t kAt = 433;
      f.display.set_time_ms(kAt);
      f.start(first);
      REQUIRE(f.stats().rings_shown == 1U);
      std::size_t own = f.layer->piece_count(), shared = f.layer->piece_count();
      for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
        const PulsePieceView v = f.layer->piece_view(i);
        if (v.cover.size() == 1U && v.cover[0] == 1U) own = i;
        if (v.cover.size() == 2U && v.shown) shared = i;
      }
      REQUIRE(own < f.layer->piece_count());
      REQUIRE(shared < f.layer->piece_count());
      REQUIRE_FALSE(f.layer->piece_view(own).shown);
      draw_at(f, kAt);
      const std::vector<std::uint16_t> before = f.display.framebuffer();
      if (refuse) {
        const PulsePieceView v = f.layer->piece_view(own);
        const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
        const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
        mem.bytes = (px * 48U + 32U + w) * 2U;
        mem.armed = true;
      }
      f.layer->set_ring(1, true);
      bool shown = false, more = true;
      std::size_t hidden_steps = 0, differing = 0, differing_refused = 0;
      const PulsePieceView shared_before = f.layer->piece_view(shared);
      while (more) {
        more = f.layer->prepare_step();
        // Only ring 1's own piece is refused: the shared piece may have the same size.
        if (mem.refused > 0U) mem.armed = false;
        if (!lv_obj_is_hidden(f.layer->ring_objects()[1])) {
          shown = true;
          continue;
        }
        ++hidden_steps;
        draw_at(f, kAt);
        const std::size_t d = f.display.framebuffer() == before ? 0U : 1U;
        (mem.refused > 0U ? differing_refused : differing) += d;
      }
      CHECK(hidden_steps >= (refuse ? 1U : 3U));  // it waited while its pieces were built
      CHECK(differing == 0U);
      CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[0]));
      const char* why = "";
      if (refuse) {
        CHECK(mem.refused == 1U);
        CHECK_FALSE(shown);
        CHECK(f.stats().starved_units == 1U);
        CHECK_FALSE(f.layer->pending());
        // Not held for the refused piece: rebuilt, with ring 1's arc in it (D-085).
        CHECK(f.layer->piece_view(shared).shown);
        CHECK(f.layer->piece_view(shared).frames != shared_before.frames);
        CHECK(differing_refused > 0U);
        bool ok = f.layer->verify_shown(&why);
        INFO(std::string(why));
        CHECK(ok);
        const std::uint32_t t = kAt + PulseLayer::kStarveRetryMs;
        f.display.set_time_ms(t);
        f.layer->tick(t);
        f.settle();
        CHECK(f.stats().starved_units == 0U);
        CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[1]));
      } else {
        CHECK(shown);
        CHECK(differing_refused == 0U);
      }
      std::size_t checked = 0, overlap = 0;
      CHECK(screen_against_tiles(f, s, kAt, 3, checked, overlap) == 0U);
      CHECK(overlap > 0U);
      const bool ok = f.layer->verify_shown(&why);
      INFO(std::string(why));
      CHECK(ok);
    }
    CHECK(port.restore());
  }
}

TEST_CASE("ring pieces: a stopped ring's arc leaves the screen with its pieces' own rebuild") {
  // Rings 0 and 1 show; in one change ring 1 stops and ring 2 starts on ring 0's other side. The
  // pieces ring 0 and ring 1 share play a set that draws ring 1's arc; ring 2 reaches some of
  // them. They are rebuilt at once (a stopped pulse never waits on a starting ring), so ring 1's
  // arc is gone before any piece only ring 2's tile holds has frames, and ring 2's arc may show
  // in ring 0's pieces before ring 2 does (D-085). At every unit step, with the clock still,
  // every pixel is what ring 0 alone or rings 0 and 2 draw there: a pixel that is neither is
  // ring 1's arc. Again with ring 2's own piece refused: ring 1's arc goes all the same, ring 2
  // stays hidden and ring 0 shown, the piece counted as starved; nothing waits on it, and given
  // memory at the retry, ring 2 shows and every shown piece plays the layer's own frame time.
  Scene s;
  s.pins = {{200, 200}, {240, 200}, {150, 200}};
  s.rings_on = {0, 1};
  constexpr std::uint32_t kAt = 433;
  auto screen_of = [&](const std::vector<std::size_t>& on) {
    Scene sc = s;
    sc.rings_on = on;
    Fixture f(s, kMuch);
    f.display.set_time_ms(kAt);
    f.start(sc);
    REQUIRE(f.stats().rings_shown == on.size());
    draw_at(f, kAt);
    return f.display.framebuffer();
  };
  const std::vector<std::uint16_t> alone = screen_of({0}), after = screen_of({0, 2});
  auto stray_px = [&](const std::vector<std::uint16_t>& fb) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < fb.size(); ++i)
      n += fb[i] != alone[i] && fb[i] != after[i] ? 1U : 0U;
    return n;
  };
  {
    // The control: ring 1 stopping alone leaves exactly ring 0's screen.
    Fixture f(s, kMuch);
    f.display.set_time_ms(kAt);
    f.start(s);
    f.layer->set_ring(1, false);
    f.settle();
    draw_at(f, kAt);
    CHECK(f.display.framebuffer() == alone);
  }
  for (const bool refuse : {false, true}) {
    CAPTURE(refuse);
    RefuseSize mem;
    InstalledPort port(&mem);
    {
      Fixture f(s, kMuch);
      f.display.set_time_ms(kAt);
      f.start(s);
      REQUIRE(f.stats().rings_shown == 2U);
      std::size_t own = f.layer->piece_count();
      for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
        const PulsePieceView v = f.layer->piece_view(i);
        if (v.cover.size() == 1U && v.cover[0] == 2U) own = i;
      }
      REQUIRE(own < f.layer->piece_count());
      if (refuse) {
        const PulsePieceView v = f.layer->piece_view(own);
        const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
        const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
        mem.bytes = (px * (48U * 3U / f.stats().frame_rate3) + 32U + w) * 2U;
        mem.armed = true;
      }
      f.layer->set_ring(1, false);
      f.layer->set_ring(2, true);
      std::size_t steps = 0, stray_steps = 0, stray_at_own = 0, ring0_hidden = 0;
      std::size_t worst = 0;
      bool own_built = false, more = true;
      while (more) {
        more = f.layer->prepare_step();
        ++steps;
        draw_at(f, kAt);
        const std::size_t n = stray_px(f.display.framebuffer());
        worst = std::max(worst, n);
        stray_steps += n > 0U ? 1U : 0U;
        if (!own_built && f.layer->piece_view(own).count > 0U) {
          own_built = true;
          stray_at_own = n;
        }
        ring0_hidden += lv_obj_is_hidden(f.layer->ring_objects()[0]) ? 1U : 0U;
      }
      MESSAGE("steps " << steps << ", with ring 1's arc " << stray_steps << ", worst " << worst
                       << " px");
      draw_at(f, kAt);
      CHECK(stray_px(f.display.framebuffer()) == 0U);
      CHECK(ring0_hidden == 0U);
      CHECK_FALSE(f.layer->pending());
      const char* why = "";
      if (refuse) {
        CHECK(mem.refused >= 1U);
        CHECK_FALSE(own_built);
        CHECK(lv_obj_is_hidden(f.layer->ring_objects()[2]));
        CHECK(f.stats().starved_units == 1U);
        mem.armed = false;  // verify_shown() composes reference frames: it needs memory
        bool ok = f.layer->verify_shown(&why);
        INFO(std::string(why));
        CHECK(ok);
        const std::uint32_t t = kAt + PulseLayer::kStarveRetryMs;
        f.display.set_time_ms(t);
        f.layer->tick(t);
        f.settle();
        CHECK(f.stats().starved_units == 0U);
        f.display.set_time_ms(kAt);
      } else {
        CHECK(own_built);
        CHECK(stray_at_own == 0U);  // gone before ring 2's own pieces had frames
      }
      CHECK_FALSE(lv_obj_is_hidden(f.layer->ring_objects()[2]));
      draw_at(f, kAt);
      CHECK(f.display.framebuffer() == after);
      // Settled, every shown piece plays the layer's own frame time, not a grid of two.
      const std::uint32_t fm = PulseLayer::kRingFrameMs * f.stats().frame_rate3 / 3U;
      for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
        hearthmap::ui::AnimPiece a;
        if (!f.layer->piece_view(i).shown) continue;
        REQUIRE(f.layer->anim_piece(i, a));
        CHECK(a.frame_ms == fm);
      }
      const bool ok = f.layer->verify_shown(&why);
      INFO(std::string(why));
      CHECK(ok);
    }
    CHECK(port.restore());
  }
}

namespace {
/// The frame a shown piece's image points at now, or -1 (not shown, no frames).
int shown_frame(const Fixture& f, std::size_t piece) {
  const PulsePieceView v = f.layer->piece_view(piece);
  if (!v.shown || v.frames == nullptr || v.image == nullptr) return -1;
  const auto* dsc = static_cast<const lv_image_dsc_t*>(lv_image_get_src(v.image));
  if (dsc == nullptr || dsc->data == nullptr) return -1;
  const std::size_t px = static_cast<std::size_t>(lv_area_get_size(&v.area));
  const auto* at = reinterpret_cast<const std::uint16_t*>(dsc->data);
  return static_cast<int>(static_cast<std::size_t>(at - v.frames) / px);
}
}  // namespace

TEST_CASE("ring pieces: across a step to a finer rate a ring's pieces show one moment") {
  // Ring 0 is cut into several pieces by pin 1's tile (pin 1 never pulses); ring 2 stands apart.
  // The budget is the need of ring 0 alone at some step: with ring 2 on too the layer runs a
  // coarser step, and when ring 2 stops it steps finer. Every piece of ring 0 is then rebuilt at
  // the finer rate one at a time while the others play their old, coarser sets. At every unit
  // step, at clock times across the cycle, every shown piece of ring 0 shows the same moment:
  // as LVGL is pointed (tick()) and as a presenter would push it (anim_piece()).
  Scene s;
  s.pins = {{128, 200}, {192, 200}, {480, 200}};
  s.rings_on = {0, 2};
  Scene alone = s;
  alone.rings_on = {0};
  const std::array<std::size_t, 5> one = needs(alone), both = needs(s);
  std::size_t step = 5;
  for (std::size_t i = 0; i + 1 < 5 && step == 5; ++i) {
    if (both[i] > one[i]) step = i;
  }
  REQUIRE(step < 5);
  Fixture f(s, one[step]);
  f.start(s);
  const std::uint32_t coarse = f.stats().frame_rate3;
  REQUIRE(coarse > PulseLayer::kRateLadder3[step]);
  REQUIRE(f.stats().rings_shown == 2U);
  const std::vector<std::size_t> mine = f.layer->pieces_of_ring(0);
  REQUIRE(mine.size() >= 2U);
  f.layer->set_ring(2, false);
  REQUIRE(f.stats().frame_rate3 == PulseLayer::kRateLadder3[step]);
  std::size_t mixed_steps = 0, split = 0, split_presented = 0, checks = 0;
  bool more = true;
  while (more) {
    more = f.layer->prepare_step();
    std::vector<std::uint32_t> times;
    for (std::size_t n : mine) {
      const PulsePieceView v = f.layer->piece_view(n);
      if (v.shown && std::find(times.begin(), times.end(), v.frame_ms) == times.end()) {
        times.push_back(v.frame_ms);
      }
    }
    mixed_steps += times.size() > 1U ? 1U : 0U;
    for (std::uint32_t t = 0; t < PulseLayer::kCycleMs; t += 37U) {
      draw_at(f, 5U * PulseLayer::kCycleMs + t);
      std::int64_t moment = -1, presented = -1;
      for (std::size_t n : mine) {
        const PulsePieceView v = f.layer->piece_view(n);
        const int k = shown_frame(f, n);
        if (k < 0) continue;
        ++checks;
        const std::int64_t m = static_cast<std::int64_t>(k) * v.frame_ms;
        if (moment < 0) moment = m;
        split += m != moment ? 1U : 0U;
        hearthmap::ui::AnimPiece a;
        REQUIRE(f.layer->anim_piece(n, a));
        const int pk = frame_at(a, 5U * PulseLayer::kCycleMs + t);
        REQUIRE(pk >= 0);
        const std::int64_t pm = static_cast<std::int64_t>(pk) * a.frame_ms;
        if (presented < 0) presented = pm;
        split_presented += pm != presented ? 1U : 0U;
      }
    }
  }
  MESSAGE("steps with mixed frame times " << mixed_steps << ", pieces checked " << checks);
  CHECK(mixed_steps > 0U);  // the case under test happened
  CHECK(split == 0U);
  CHECK(split_presented == 0U);
  // Once every piece is rebuilt, they play the finer rate itself again.
  for (std::size_t n : mine) {
    hearthmap::ui::AnimPiece a;
    REQUIRE(f.layer->anim_piece(n, a));
    CHECK(a.frame_ms == PulseLayer::kRingFrameMs * PulseLayer::kRateLadder3[step] / 3U);
  }
  const char* why = "";
  const bool ok = f.layer->verify_shown(&why);
  INFO(std::string(why));
  CHECK(ok);
}

TEST_CASE("ring pieces: frames dropped are counted on the grid the group plays") {
  // The scene of the rate-step case above: ring 2 stops, the layer steps finer, and ring 0's
  // pieces play their old, coarser sets, then (one rebuilt) both frame times on their least
  // common multiple. Ticked every 16 ms, a tick never passes a whole frame of the grid the group
  // plays, so no frame is dropped; counted against the clock's finer frame time, every move
  // looked like a skip.
  Scene s;
  s.pins = {{128, 200}, {192, 200}, {480, 200}};
  s.rings_on = {0, 2};
  Scene alone = s;
  alone.rings_on = {0};
  const std::array<std::size_t, 5> one = needs(alone), both = needs(s);
  std::size_t step = 5;
  for (std::size_t i = 0; i + 1 < 5 && step == 5; ++i) {
    if (both[i] > one[i]) step = i;
  }
  REQUIRE(step < 5);
  Fixture f(s, one[step]);
  f.start(s);
  f.layer->set_ring(2, false);
  REQUIRE(f.stats().frame_rate3 == PulseLayer::kRateLadder3[step]);
  const std::vector<std::size_t> mine = f.layer->pieces_of_ring(0);
  auto play_times = [&] {
    std::vector<std::uint32_t> times;
    for (std::size_t n : mine) {
      hearthmap::ui::AnimPiece a;
      if (f.layer->piece_view(n).shown && f.layer->anim_piece(n, a)) times.push_back(a.frame_ms);
    }
    return times;
  };
  std::uint32_t t = 4000;
  auto run_cycle = [&] {
    for (int i = 0; i < 8; ++i, t += PulseLayer::kTickMs) draw_at(f, t);  // settle the count
    const PulseStats before = f.stats();
    const std::uint32_t end = t + PulseLayer::kCycleMs;
    for (; t < end; t += PulseLayer::kTickMs) draw_at(f, t);
    const PulseStats after = f.stats();
    CHECK(after.frames > before.frames);  // it moved
    return after.dropped - before.dropped;
  };
  // Every piece still on the old, coarser set.
  const std::vector<std::uint32_t> old_sets = play_times();
  REQUIRE_FALSE(old_sets.empty());
  CHECK(old_sets.front() > PulseLayer::kRingFrameMs * PulseLayer::kRateLadder3[step] / 3U);
  const std::uint32_t dropped_coarse = run_cycle();
  // Step until one piece holds the finer set while others hold the coarser: the grid of both.
  bool mixed = false;
  while (!mixed && f.layer->prepare_step()) {
    std::vector<std::uint32_t> times;
    for (std::size_t n : mine) {
      const PulsePieceView v = f.layer->piece_view(n);
      if (v.shown && std::find(times.begin(), times.end(), v.frame_ms) == times.end()) {
        times.push_back(v.frame_ms);
      }
    }
    mixed = times.size() > 1U;
  }
  REQUIRE(mixed);
  const std::uint32_t grid = play_times().front();
  const std::uint32_t dropped_mixed = run_cycle();
  MESSAGE("coarse sets " << old_sets.front() << " ms: dropped " << dropped_coarse << "; grid "
                         << grid << " ms: dropped " << dropped_mixed);
  CHECK(dropped_coarse == 0U);
  CHECK(dropped_mixed == 0U);
  // A real skip is still counted, in frames of that grid: five frames on, four dropped.
  const std::uint32_t d0 = f.stats().dropped;
  t += 5U * grid;
  draw_at(f, t);
  CHECK(f.stats().dropped - d0 == 4U);
}

TEST_CASE("ring pieces: undeferred, a ring never shows two moments and no piece falls behind") {
  // Without a presenter the layer invalidates the pieces itself, at most
  // kMaxInvalidationsPerTick areas a tick (LVGL keeps 32). The dense row's six rings share
  // their pieces (one group, more pieces than a tick's areas), and ten rings stand apart below
  // it. Every piece changes frame at the same moment (all play at phase 0). At every tick every
  // shown ring's pieces show the same frame, and every piece shows the clock's frame within a
  // tick of its frame boundary; then again with the cap at 4 areas, below the 11 groups, so
  // groups take turns.
  Scene s = dense_row();
  for (int j = 2; j < 4; ++j) {
    for (int i = 0; i < 5; ++i) {
      s.rings_on.push_back(s.pins.size());
      s.pins.push_back(lv_point_t{64 + 128 * i, 60 + 120 * j});
    }
  }
  for (const std::uint32_t cap : {PulseLayer::kMaxInvalidationsPerTick, 4U}) {
    CAPTURE(cap);
    Fixture f(s, kMuch, 1, cap);
    f.start(s);
    REQUIRE(f.stats().rings_shown == s.rings_on.size());
    f.layer->set_defer(false);
    std::size_t shown_pieces = 0;
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      shown_pieces += f.layer->piece_view(i).shown ? 1U : 0U;
    }
    REQUIRE(shown_pieces > PulseLayer::kMaxInvalidationsPerTick + 10U);  // the cap binds
    std::size_t split = 0, lost = 0;
    std::uint32_t worst_lag = 0;
    std::vector<std::uint32_t> since(f.layer->piece_count(), 0);  // ticks since it matched
    const std::uint32_t t0 = 2000;
    for (std::uint32_t t = t0; t < t0 + 3U * PulseLayer::kCycleMs; t += PulseLayer::kTickMs) {
      f.display.set_time_ms(t);
      f.layer->tick(t);
      for (std::size_t r : s.rings_on) {
        int frame = -2;
        for (std::size_t n : f.layer->pieces_of_ring(r)) {
          const int k = shown_frame(f, n);
          // Every ring is on and settled: every piece of it shows a frame at every tick (a piece
          // hidden by the scheduler would otherwise pass the checks below by being skipped).
          lost += k < 0 ? 1U : 0U;
          if (k < 0) continue;
          if (frame == -2) frame = k;
          split += k != frame ? 1U : 0U;
        }
      }
      const std::uint32_t want = (t % PulseLayer::kCycleMs) / PulseLayer::kRingFrameMs;
      for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
        const int k = shown_frame(f, i);
        if (k < 0) continue;
        since[i] = static_cast<std::uint32_t>(k) == want ? 0U : since[i] + 1U;
        if (t > t0) worst_lag = std::max(worst_lag, since[i]);
      }
      f.display.render();  // LVGL's refresh empties its list of areas
    }
    MESSAGE("cap " << cap << ": worst lag " << worst_lag << " ticks");
    CHECK(split == 0U);
    CHECK(lost == 0U);
    // A frame lasts two or three ticks (33 ms against 16): with room for every group a piece
    // matches the clock at once; taking turns, within the ticks the groups need to go round.
    CHECK(worst_lag <= (cap >= 11U ? 0U : 2U));
  }
}

TEST_CASE("ring pieces: undeferred, a ring's frame is counted when its pieces move, not before") {
  // Two rings apart, two groups, and room for one area a tick: when both change frame at the
  // same boundary one waits a tick. PulseStats::frames counts a ring's frame when its pieces
  // move to it, so each tick adds exactly the rings whose pieces moved; a ring whose group waited
  // is counted when it moves, and no frame is counted as dropped (none was skipped: the clock
  // never passed a whole frame while a group waited).
  Scene s;
  s.pins = {{120, 120}, {420, 320}};
  s.rings_on = {0, 1};
  Fixture f(s, kMuch, 1, 1);
  f.start(s);
  REQUIRE(f.stats().rings_shown == 2U);
  f.layer->set_defer(false);
  std::vector<int> was(s.pins.size(), -2);
  std::size_t mismatched = 0, waited = 0;
  const std::uint32_t t0 = 2000;
  for (std::uint32_t t = t0 - 4U * PulseLayer::kTickMs; t < t0; t += PulseLayer::kTickMs) {
    f.display.set_time_ms(t);  // the first ticks catch every group up from its first frame
    f.layer->tick(t);
    f.display.render();
  }
  const std::uint32_t dropped0 = f.stats().dropped;
  for (std::uint32_t t = t0; t < t0 + 2U * PulseLayer::kCycleMs; t += PulseLayer::kTickMs) {
    const PulseStats before = f.stats();
    f.display.set_time_ms(t);
    f.layer->tick(t);
    std::uint32_t moved = 0;
    const std::uint32_t want = (t % PulseLayer::kCycleMs) / PulseLayer::kRingFrameMs;
    for (std::size_t r : s.rings_on) {
      const int k = shown_frame(f, f.layer->pieces_of_ring(r).front());
      if (t > t0 && k != was[r]) ++moved;
      if (t > t0 && static_cast<std::uint32_t>(k) != want) ++waited;
      was[r] = k;
    }
    const PulseStats after = f.stats();
    if (t > t0) mismatched += after.frames - before.frames == moved ? 0U : 1U;
    f.display.render();
  }
  CHECK(waited > 0U);  // the case under test: a group waited for its turn
  CHECK(mismatched == 0U);
  CHECK(f.stats().dropped == dropped0);
}

namespace {
/// A threaded worker whose "thread" is the test: a job runs only at run_all().
class ManualWorker final : public Worker {
 public:
  ManualWorker() : Worker(true, nullptr, 0) {}
  void run_all() { run_pending(); }
};

/// Runs whatever is still queued on `w` when the test leaves its scope: a fatal assertion with
/// a job out would otherwise leave PulseLayer's destructor polling, forever, for a job only the
/// test thread can run. Declare it after the fixture, so it runs before the layer is destroyed.
struct Drain {
  ManualWorker& w;
  Drain(const Drain&) = delete;
  Drain& operator=(const Drain&) = delete;
  ~Drain() { w.run_all(); }
};
}  // namespace

TEST_CASE("ring pieces: a threaded job out for a piece that is freed passes the need, bounded") {
  // need_at() counts live pieces. A rebuild out on a threaded worker for a piece that stops
  // being live (the only ring holding it stops) is cancelled, but the worker holds its captures,
  // tables and new set until it is polled back: for that window the layer holds more than the
  // need, by at most that one job (its piece's captures, set and tables). Measured by the layer
  // and by the memory port; afterwards the layer is back within the need.
  CountingMemory mem;
  InstalledPort port(&mem);
  {
    ManualWorker worker;
    // Two overlapping rings (pieces smaller than a tile) and a third alone (one whole tile, the
    // largest piece): the third's rebuild is the job, and once it stops the need's largest set
    // and tables are the other two's, smaller.
    Scene s = two_rings();
    s.pins.push_back(lv_point_t{520, 380});
    s.rings_on = {0, 1, 3};
    Fixture f(s, kMuch, 1, PulseLayer::kMaxInvalidationsPerTick, &worker);
    const Drain drain{worker};
    const std::size_t idle = f.stats().tile_bytes;
    const std::size_t held0 = mem.held;
    for (std::size_t r : s.rings_on) f.layer->set_ring(r, true);
    for (int i = 0; i < 100000 && f.layer->prepare_step(); ++i) worker.run_all();
    REQUIRE(f.stats().rings_shown == s.rings_on.size());
    std::size_t own = f.layer->piece_count();  // the largest piece only ring 3's tile holds
    for (std::size_t i = 0; i < f.layer->piece_count(); ++i) {
      const PulsePieceView v = f.layer->piece_view(i);
      if (v.cover.size() != 1U || v.cover[0] != 3U) continue;
      const lv_area_t best =
          own == f.layer->piece_count() ? lv_area_t{0, 0, -1, -1} : f.layer->piece_view(own).area;
      if (own == f.layer->piece_count() || lv_area_get_size(&v.area) > lv_area_get_size(&best)) {
        own = i;
      }
    }
    REQUIRE(own < f.layer->piece_count());
    const PulsePieceView v = f.layer->piece_view(own);
    std::size_t tables = 0;
    for (std::size_t j : v.near) tables += contains(s.rings_on, j) ? 1U : 0U;
    const auto px = static_cast<std::size_t>(lv_area_get_size(&v.area));
    const auto w = static_cast<std::size_t>(lv_area_get_width(&v.area));
    const std::size_t job_bytes = px * 4U + (px * 48U + 32U + w) * 2U + px * 2U * tables;
    // Its rebuild goes out (two captures, then the job) and stays out.
    f.recolour();
    f.layer->mark_dirty(v.area);
    REQUIRE(f.layer->prepare_step());
    REQUIRE(f.layer->prepare_step());
    REQUIRE(worker.busy(WorkLane::Sprites));
    // Ring 3 stops: the piece is no longer live and is released; the job is cancelled, still out.
    f.layer->set_ring(3, false);
    REQUIRE(worker.busy(WorkLane::Sprites));
    PulseStats st = f.stats();
    const std::size_t need = st.need_bytes[0];
    CHECK(mem.held - held0 == st.tile_bytes - idle);
    MESSAGE("held " << st.tile_bytes << ", need " << need << ", the job " << job_bytes);
    CHECK(st.tile_bytes > need);               // the window exists
    CHECK(st.tile_bytes - need <= job_bytes);  // and is one job at most
    // Polled back: it is freed, and the layer is within the need again.
    worker.run_all();
    for (int i = 0; i < 100000 && f.layer->prepare_step(); ++i) worker.run_all();
    st = f.stats();
    CHECK(st.tile_bytes <= st.need_bytes[0]);
    CHECK(mem.held - held0 == st.tile_bytes - idle);
  }
  CHECK(port.restore());
}

TEST_CASE(
    "ring pieces: a threaded job out across a layer change returns no captures of the old size") {
  // Pin 0 pulses on both layers; pin 1 only on layer 1, where its tile cuts pin 0's. On layer 0
  // piece 0 is pin 0's whole tile. Its rebuild is out on a threaded worker when the layer
  // changes: the pieces are laid out again (piece 0 is now a smaller part of the same tile, still
  // live) and the job is cancelled, still out. When it comes back its captures, taken for the old
  // whole tile, must not stay with the re-laid piece: the need counts that piece at its new size,
  // so the layer would hold more than the need until the piece was next built.
  CountingMemory mem;
  InstalledPort port(&mem);
  {
    ManualWorker worker;
    Scene s;
    s.pins = {{200, 200}, {244, 214}};
    s.layers = {3, 2};
    s.rings_on = {0};
    Fixture f(s, kMuch, 1, PulseLayer::kMaxInvalidationsPerTick, &worker);
    const Drain drain{worker};
    const std::size_t idle = f.stats().tile_bytes;
    const std::size_t held0 = mem.held;
    f.layer->set_ring(0, true);
    for (int i = 0; i < 100000 && f.layer->prepare_step(); ++i) worker.run_all();
    REQUIRE(f.stats().rings_shown == 1U);
    REQUIRE(f.layer->piece_count() == 1U);
    const lv_area_t whole = f.layer->piece_view(0).area;
    // Its rebuild goes out (two captures, then the job) and stays out.
    f.recolour();
    f.layer->mark_dirty(whole);
    REQUIRE(f.layer->prepare_step());
    REQUIRE(f.layer->prepare_step());
    REQUIRE(worker.busy(WorkLane::Sprites));
    f.layer->set_layer(1);
    REQUIRE(worker.busy(WorkLane::Sprites));
    const PulsePieceView v = f.layer->piece_view(0);
    REQUIRE(v.live);
    REQUIRE(lv_area_get_size(&v.area) < lv_area_get_size(&whole));
    // Back: collected by one prepare step, before anything is captured again.
    worker.run_all();
    (void)f.layer->prepare_step();
    const PulseStats st = f.stats();
    MESSAGE("held " << st.tile_bytes << ", idle " << idle << ", need " << st.need_bytes[0]);
    CHECK(mem.held - held0 == st.tile_bytes - idle);
    // Nothing is built on layer 1 yet, so nothing but the staging is held: no captures of the
    // old whole tile (the need counts the piece at its new size).
    CHECK(st.tile_bytes == idle);
    CHECK(st.tile_bytes <= st.need_bytes[0]);
    // And it builds and shows as usual afterwards.
    for (int i = 0; i < 100000 && f.layer->prepare_step(); ++i) worker.run_all();
    CHECK(f.stats().rings_shown == 1U);
    const char* why = "";
    CHECK(f.layer->verify_shown(&why));
    INFO(why);
  }
  CHECK(port.restore());
}

TEST_CASE("ring pieces: more rings than a piece composes are counted and hold no table") {
  // Eighteen pins within one ring's reach of each other: some pieces are reachable by more than
  // kMaxComposed rings. The layer says so (crowded_pieces), plans and holds tables for at most
  // kMaxComposed per piece, and the need is still the measured peak of a rebuild.
  CountingMemory mem;
  InstalledPort port(&mem);
  {
    Scene s;
    for (int i = 0; i < 18; ++i) {
      s.pins.push_back(lv_point_t{300 + 12 * (i % 6), 200 + 14 * (i / 6)});
      s.rings_on.push_back(static_cast<std::size_t>(i));
    }
    const std::array<std::size_t, 5> need = needs(s);
    Fixture f(s, need[0]);
    CHECK(f.stats().crowded_pieces > 0U);
    const std::size_t idle = f.stats().tile_bytes;
    const std::size_t held0 = mem.held;
    f.start(s);
    PulseStats st = f.stats();
    REQUIRE(st.rings_shown == 18U);
    REQUIRE(st.frame_rate3 == 3U);
    f.recolour();
    f.layer->mark_all_dirty(false);
    std::size_t peak = 0, peak_held = 0;
    bool more = true;
    while (more) {
      more = f.layer->prepare_step();
      peak = std::max(peak, f.stats().tile_bytes);
      peak_held = std::max(peak_held, mem.held - held0);
    }
    st = f.stats();
    CHECK(peak == st.need_bytes[0]);
    CHECK(peak_held == peak - idle);
    const char* why = "";
    const bool ok = f.layer->verify_shown(&why);
    INFO(why);
    CHECK(ok);
  }
  CHECK(port.restore());
  Fixture g(dense_row(), kMuch);  // the control: six rings reach no piece more than 16 times
  CHECK(g.stats().crowded_pieces == 0U);
}
