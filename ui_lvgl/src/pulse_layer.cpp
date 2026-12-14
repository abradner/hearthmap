#include "pulse_layer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <numeric>
#include <utility>

namespace hearthmap::ui::detail {

namespace {

constexpr std::int32_t kHaloWidth = PulseLayer::kRingWidth + theme::kPulseHaloExtra;
constexpr std::int32_t kRingReach = PulseLayer::kRingTo + kHaloWidth / 2 + 2;
constexpr std::size_t kRingLutSize =
    static_cast<std::size_t>(PulseLayer::kRingTo + kHaloWidth + 2) * 16U;
constexpr std::int32_t kRoomHaloWidth = PulseLayer::kRoomWidth + theme::kPulseHaloExtra;
constexpr std::uint32_t kRingFrames = PulseLayer::kCycleMs / PulseLayer::kRingFrameMs;
constexpr std::uint32_t kRoomSteps = PulseLayer::kCycleMs / PulseLayer::kRoomStepMs;
constexpr std::uint32_t kMaxDivisor = PulseLayer::kMaxDivisor;
static_assert(PulseLayer::kCycleMs % (PulseLayer::kRingFrameMs * kMaxDivisor) == 0,
              "every ring frame rate must divide the cycle");
static_assert(PulseLayer::kCycleMs % (PulseLayer::kRoomStepMs * kMaxDivisor) == 0,
              "every outline step rate must divide the cycle");
// Every step of the ladder: a whole frame time that divides the cycle, and the phases (below) a
// whole number of its frames, for rings and outlines alike.
constexpr bool ladder_divides(std::uint32_t base) {
  for (std::uint32_t r3 : PulseLayer::kRateLadder3) {
    if ((base * r3) % 3U != 0U) return false;
    const std::uint32_t frame = base * r3 / 3U;
    if (PulseLayer::kCycleMs % frame != 0U || (base * kMaxDivisor) % frame != 0U) return false;
  }
  return true;
}
static_assert(ladder_divides(PulseLayer::kRingFrameMs) && ladder_divides(PulseLayer::kRoomStepMs),
              "every rate step's frame time divides the cycle and the phase step");
// Phases are whole multiples of the coarsest frame time, so every unit at any divisor shows the
// pulses in it exactly as their other units show them.
constexpr std::uint32_t kRingPhaseMs = PulseLayer::kRingFrameMs * kMaxDivisor;
constexpr std::uint32_t kRoomPhaseMs = PulseLayer::kRoomStepMs * kMaxDivisor;

std::uint8_t halo_opa(std::uint8_t opa) {
  return static_cast<std::uint8_t>((static_cast<std::uint32_t>(opa) * theme::kPulseHaloOpa + 127U) /
                                   255U);
}

bool intersects(const lv_area_t& a, const lv_area_t& b) {
  return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

// Out to whole kTileAlign blocks (D-053): a driver's rounding of a repaint inside then stays in.
lv_area_t align_out(lv_area_t a) {
  constexpr std::int32_t k = theme::kTileAlign;
  auto down = [](std::int32_t v) { return v >= 0 ? v / k * k : -((-v + k - 1) / k * k); };
  a.x1 = down(a.x1);
  a.y1 = down(a.y1);
  a.x2 = down(a.x2 + k) - 1;
  a.y2 = down(a.y2 + k) - 1;
  return a;
}

// The largest aligned area inside `a`.
lv_area_t align_in(lv_area_t a) {
  constexpr std::int32_t k = theme::kTileAlign;
  auto up = [](std::int32_t v) { return v >= 0 ? (v + k - 1) / k * k : -((-v) / k * k); };
  a.x1 = up(a.x1);
  a.y1 = up(a.y1);
  a.x2 = up(a.x2 + 1 - (k - 1)) - 1;
  a.y2 = up(a.y2 + 1 - (k - 1)) - 1;
  return a;
}

bool clip(lv_area_t& a, const lv_area_t& to) {
  a.x1 = std::max(a.x1, to.x1);
  a.y1 = std::max(a.y1, to.y1);
  a.x2 = std::min(a.x2, to.x2);
  a.y2 = std::min(a.y2, to.y2);
  return a.x1 <= a.x2 && a.y1 <= a.y2;
}

// `r` less `b`: up to four rectangles (a band above, one below, and the parts left and right of
// `b` between them). Aligned inputs give aligned pieces.
std::size_t subtract(const lv_area_t& r, const lv_area_t& b, lv_area_t* out) {
  if (!intersects(r, b)) {
    out[0] = r;
    return 1;
  }
  const lv_area_t i{std::max(r.x1, b.x1), std::max(r.y1, b.y1), std::min(r.x2, b.x2),
                    std::min(r.y2, b.y2)};
  std::size_t n = 0;
  if (r.y1 < i.y1) out[n++] = lv_area_t{r.x1, r.y1, r.x2, i.y1 - 1};
  if (i.y2 < r.y2) out[n++] = lv_area_t{r.x1, i.y2 + 1, r.x2, r.y2};
  if (r.x1 < i.x1) out[n++] = lv_area_t{r.x1, i.y1, i.x1 - 1, i.y2};
  if (i.x2 < r.x2) out[n++] = lv_area_t{i.x2 + 1, i.y1, r.x2, i.y2};
  return n;
}

// The extent of a pin container and everything it draws (value pill, badge), screen px.
lv_area_t pin_extent(lv_obj_t* pin) {
  lv_area_t a;
  lv_obj_get_coords(pin, &a);
  const std::uint32_t n = lv_obj_get_child_count(pin);
  for (std::uint32_t i = 0; i < n; ++i) {
    lv_area_t c;
    lv_obj_get_coords(lv_obj_get_child(pin, static_cast<std::int32_t>(i)), &c);
    a.x1 = std::min(a.x1, c.x1);
    a.y1 = std::min(a.y1, c.y1);
    a.x2 = std::max(a.x2, c.x2);
    a.y2 = std::max(a.y2, c.y2);
  }
  a.x1 -= 2;
  a.y1 -= 2;
  a.x2 += 2;
  a.y2 += 2;
  return a;
}

// Whether the segment a-b passes through `r` (Liang-Barsky clipping); `t0`..`t1` is the part
// inside, as fractions of a-b.
bool segment_meets(const lv_area_t& r, float ax, float ay, float bx, float by, float& t0,
                   float& t1) {
  t0 = 0.0f;
  t1 = 1.0f;
  const float dx = bx - ax, dy = by - ay;
  const float p[4] = {-dx, dx, -dy, dy};
  const float q[4] = {ax - static_cast<float>(r.x1), static_cast<float>(r.x2) - ax,
                      ay - static_cast<float>(r.y1), static_cast<float>(r.y2) - ay};
  for (int i = 0; i < 4; ++i) {
    if (p[i] == 0.0f) {
      if (q[i] < 0.0f) return false;
      continue;
    }
    const float t = q[i] / p[i];
    if (p[i] < 0.0f) {
      t0 = std::max(t0, t);
    } else {
      t1 = std::min(t1, t);
    }
    if (t0 > t1) return false;
  }
  return true;
}

// The box, inside `cell`, of a stroke along a-b reaching `pad` px either side (empty: false).
bool stroke_box(const lv_area_t& cell, float ax, float ay, float bx, float by, std::int32_t pad,
                lv_area_t& out) {
  const lv_area_t reach{cell.x1 - pad, cell.y1 - pad, cell.x2 + pad, cell.y2 + pad};
  float t0 = 0.0f, t1 = 1.0f;
  if (!segment_meets(reach, ax, ay, bx, by, t0, t1)) return false;
  const float x0 = ax + (bx - ax) * t0, y0 = ay + (by - ay) * t0;
  const float x1 = ax + (bx - ax) * t1, y1 = ay + (by - ay) * t1;
  out = {static_cast<std::int32_t>(std::floor(std::min(x0, x1))) - pad,
         static_cast<std::int32_t>(std::floor(std::min(y0, y1))) - pad,
         static_cast<std::int32_t>(std::ceil(std::max(x0, x1))) + pad,
         static_cast<std::int32_t>(std::ceil(std::max(y0, y1))) + pad};
  return clip(out, cell);
}

// `area` (screen px) as a box of the unit at `tile` (empty when they do not meet).
TileBox local_box(lv_area_t area, const lv_area_t& tile) {
  if (!clip(area, tile)) return TileBox{};
  return TileBox{area.x1 - tile.x1, area.y1 - tile.y1, area.x2 - tile.x1 + 1,
                 area.y2 - tile.y1 + 1};
}

// Where a ring centred at (cx, cy) can draw, as plan_area() asks (one pixel wider on the right
// and bottom than the tile it was aligned from: a table it never draws into, as before D-085).
lv_area_t ring_reach(float cx, float cy) {
  return lv_area_t{
      static_cast<std::int32_t>(cx) - kRingReach, static_cast<std::int32_t>(cy) - kRingReach,
      static_cast<std::int32_t>(cx) + kRingReach, static_cast<std::int32_t>(cy) + kRingReach};
}

// The box of a room segment's stroke with its keyline.
lv_area_t segment_box(float ax, float ay, float bx, float by) {
  return lv_area_t{static_cast<std::int32_t>(std::min(ax, bx)) - kRoomHaloWidth,
                   static_cast<std::int32_t>(std::min(ay, by)) - kRoomHaloWidth,
                   static_cast<std::int32_t>(std::max(ax, bx)) + kRoomHaloWidth,
                   static_cast<std::int32_t>(std::max(ay, by)) + kRoomHaloWidth};
}

bool same_area(const lv_area_t& a, const lv_area_t& b) {
  return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
}

}  // namespace

PulseLayer::PulseLayer(lv_obj_t* map, lv_point_t map_origin, lv_point_t map_size,
                       const std::vector<std::vector<lv_point_precise_t>>& room_outlines,
                       const std::vector<lv_point_t>& pin_centres, std::vector<lv_obj_t*> pins,
                       PulseBudget budget, const SpriteComposer& ops,
                       const std::vector<std::uint8_t>& pin_layers)
    : map_(map), budget_(budget), ops_(&ops), origin_(map_origin), pins_(std::move(pins)) {
  pin_layers_.assign(pin_layers.begin(), pin_layers.end());
  map_area_ = {map_origin.x, map_origin.y, map_origin.x + map_size.x - 1,
               map_origin.y + map_size.y - 1};
  // Sprites live inside the aligned part of the map (a pulse within kTileAlign px of an
  // unaligned map edge is cut there).
  tile_area_ = align_in(map_area_);
  worker_ = budget.worker != nullptr ? budget.worker : &inline_worker_;
  job_.layer = this;
  // Every opacity table now: the worker reads them, so none is filled lazily (D-069).
  for (std::uint32_t opa = 0; opa < 256; ++opa) {
    for (std::uint32_t c = 0; c < 256; ++c) {
      opa_luts_[opa][c] = static_cast<std::uint8_t>((c * opa + 127U) / 255U);
    }
  }
  // Ring frames: radius 26 -> 52 px, opacity 1 -> 0, linearly over the cycle (the UI spec's
  // ripple); room steps: opacity 0.35 -> 1 -> 0.35 on a cosine ease.
  ring_alpha_.resize(kRingFrames);
  ring_halo_.resize(kRingFrames);
  for (std::uint32_t f = 0; f < kRingFrames; ++f) {
    const float t = static_cast<float>(f) / static_cast<float>(kRingFrames);
    const float radius =
        static_cast<float>(kRingFrom) + static_cast<float>(kRingTo - kRingFrom) * t;
    const auto opa = static_cast<std::uint8_t>(255.0f * (1.0f - t) + 0.5f);
    // A table the port refuses stays empty, and compose() skips a layer without one.
    if (!ring_lut(radius, static_cast<float>(kRingWidth), opa, kRingLutSize, ring_alpha_[f]))
      ++stats_.alloc_failures;
    if (!ring_lut(radius, static_cast<float>(kHaloWidth), halo_opa(opa), kRingLutSize,
                  ring_halo_[f]))
      ++stats_.alloc_failures;
  }
  // Room steps: kRoomOpa, committed (not computed with std::cos: pulse_layer.h says why).
  static_assert(kRoomOpa.size() == kRoomSteps, "a step per entry");
  static_assert(kRoomOpa[0] == theme::kRoomPulseMinOpa, "the ease starts at the theme's minimum");

  // Room outlines. Each room has an empty marker (its state, for the embedder); the outline
  // tiles are the cells of a kCellPx grid over the tile area that some room's stroke (with its
  // keyline) passes through, each cut down to the aligned box of the strokes inside it. A cell
  // shared by two rooms is one tile composing both, so no outline tile overlaps another and LVGL
  // draws nothing after one but the rings (D-058: a tile something later reaches into cannot be
  // presented).
  constexpr std::int32_t pad = kRoomHaloWidth;
  constexpr std::int32_t cell = kCellPx;
  static_assert(cell % theme::kTileAlign == 0 && cell <= 128, "cells must stay presentable");
  using CellKey = std::pair<std::int32_t, std::int32_t>;
  std::map<CellKey, std::size_t, std::less<CellKey>,
           BulkAllocator<std::pair<const CellKey, std::size_t>>>
      cell_at;
  auto cell_rect = [this](std::int32_t cx, std::int32_t cy) {
    const std::int32_t x = tile_area_.x1 + cx * cell, y = tile_area_.y1 + cy * cell;
    return lv_area_t{x, y, x + cell - 1, y + cell - 1};
  };
  rooms_.resize(room_outlines.size());
  for (std::size_t r = 0; r < room_outlines.size(); ++r) {
    const auto& pts = room_outlines[r];
    Room& room = rooms_[r];
    room.phase_ms =
        static_cast<std::uint32_t>(((r * 5U) % (kCycleMs / kRoomPhaseMs)) * kRoomPhaseMs);
    std::int32_t x1 = LV_COORD_MAX, y1 = LV_COORD_MAX, x2 = -LV_COORD_MAX, y2 = -LV_COORD_MAX;
    for (const auto& p : pts) {
      x1 = std::min(x1, static_cast<std::int32_t>(p.x));
      y1 = std::min(y1, static_cast<std::int32_t>(p.y));
      x2 = std::max(x2, static_cast<std::int32_t>(p.x));
      y2 = std::max(y2, static_cast<std::int32_t>(p.y));
    }
    if (pts.empty()) x1 = y1 = x2 = y2 = 0;
    room.extent = {origin_.x + x1 - pad, origin_.y + y1 - pad, origin_.x + x2 + pad,
                   origin_.y + y2 + pad};
    // Created before the outline container, so drawn before every tile (and it draws nothing).
    lv_obj_t* marker = lv_obj_create(map_);
    lv_obj_remove_style_all(marker);
    lv_obj_set_clickable(marker, false);
    lv_obj_set_scrollable(marker, false);
    lv_obj_set_size(marker, 0, 0);
    lv_obj_set_hidden(marker, true);
    room_marker_.push_back(marker);
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
      Segment seg;
      seg.ax = static_cast<float>(origin_.x + static_cast<std::int32_t>(pts[k].x));
      seg.ay = static_cast<float>(origin_.y + static_cast<std::int32_t>(pts[k].y));
      seg.bx = static_cast<float>(origin_.x + static_cast<std::int32_t>(pts[k + 1].x));
      seg.by = static_cast<float>(origin_.y + static_cast<std::int32_t>(pts[k + 1].y));
      room.segments.push_back(seg);
      lv_area_t box{static_cast<std::int32_t>(std::min(seg.ax, seg.bx)) - pad,
                    static_cast<std::int32_t>(std::min(seg.ay, seg.by)) - pad,
                    static_cast<std::int32_t>(std::max(seg.ax, seg.bx)) + pad,
                    static_cast<std::int32_t>(std::max(seg.ay, seg.by)) + pad};
      if (!clip(box, tile_area_)) continue;
      for (std::int32_t cy = (box.y1 - tile_area_.y1) / cell; cy <= (box.y2 - tile_area_.y1) / cell;
           ++cy) {
        for (std::int32_t cx = (box.x1 - tile_area_.x1) / cell;
             cx <= (box.x2 - tile_area_.x1) / cell; ++cx) {
          const lv_area_t c = cell_rect(cx, cy);
          lv_area_t part;
          if (!stroke_box(c, seg.ax, seg.ay, seg.bx, seg.by, pad, part)) continue;
          const auto [it, fresh] = cell_at.emplace(std::make_pair(cx, cy), cells_.size());
          if (fresh) {
            cells_.emplace_back();
            cells_.back().t.area = part;
            cells_.back().rect = c;
            clip(cells_.back().rect, tile_area_);
          }
          Cell& cl = cells_[it->second];
          lv_area_t& a = cl.t.area;
          a = {std::min(a.x1, part.x1), std::min(a.y1, part.y1), std::max(a.x2, part.x2),
               std::max(a.y2, part.y2)};
          if (cl.rooms.empty() || cl.rooms.back() != r) cl.rooms.push_back(r);
          if (std::find(room.cells.begin(), room.cells.end(), it->second) == room.cells.end()) {
            room.cells.push_back(it->second);
          }
        }
      }
    }
  }
  // One container for every outline tile, the tile area's size: LVGL looks for a covering object
  // only inside parents that contain the whole repaint.
  outline_box_ = lv_obj_create(map_);
  lv_obj_remove_style_all(outline_box_);
  lv_obj_set_clickable(outline_box_, false);
  lv_obj_set_scrollable(outline_box_, false);
  lv_obj_set_pos(outline_box_, tile_area_.x1 - origin_.x, tile_area_.y1 - origin_.y);
  lv_obj_set_size(outline_box_, lv_area_get_width(&tile_area_), lv_area_get_height(&tile_area_));
  lv_obj_add_event_cb(outline_box_, opaque_tiles_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
  for (const auto& [key, index] : cell_at) {
    Cell& cl = cells_[index];
    // Aligned out (stays inside its cell, which is aligned), and inside the tile area.
    cl.t.area = align_out(cl.t.area);
    clip(cl.t.area, cell_rect(key.first, key.second));
    clip(cl.t.area, tile_area_);
    make_tile(cl.t, outline_box_, lv_point_t{tile_area_.x1, tile_area_.y1});
  }

  // Rings: one tile per pin, the ring's whole reach, clipped to the map, and an empty marker for
  // it (its state and place, for the embedder: it draws nothing).
  rings_.resize(pin_centres.size());
  for (std::size_t i = 0; i < pin_centres.size(); ++i) {
    Ring& ring = rings_[i];
    ring.cx = static_cast<float>(origin_.x + pin_centres[i].x);
    ring.cy = static_cast<float>(origin_.y + pin_centres[i].y);
    ring.phase_ms =
        static_cast<std::uint32_t>(((i * 7U) % (kCycleMs / kRingPhaseMs)) * kRingPhaseMs);
    const std::int32_t cx = origin_.x + pin_centres[i].x;
    const std::int32_t cy = origin_.y + pin_centres[i].y;
    ring.area = {cx - kRingReach, cy - kRingReach, cx + kRingReach - 1, cy + kRingReach - 1};
    ring.area = align_out(ring.area);
    if (!clip(ring.area, tile_area_)) ring.area = align_out(lv_area_t{cx, cy, cx, cy});
    lv_obj_t* marker = lv_obj_create(map_);
    lv_obj_remove_style_all(marker);
    lv_obj_set_clickable(marker, false);
    lv_obj_set_scrollable(marker, false);
    lv_obj_set_pos(marker, ring.area.x1 - origin_.x, ring.area.y1 - origin_.y);
    lv_obj_set_size(marker, lv_area_get_width(&ring.area), lv_area_get_height(&ring.area));
    lv_obj_set_hidden(marker, true);
    ring_marker_.push_back(marker);
  }
  // One container for every ring piece, the map's size (it holds every ring tile), drawn after
  // everything else in the map but what the embedder adds later.
  ring_box_ = lv_obj_create(map_);
  lv_obj_remove_style_all(ring_box_);
  lv_obj_set_clickable(ring_box_, false);
  lv_obj_set_scrollable(ring_box_, false);
  lv_obj_set_pos(ring_box_, 0, 0);
  lv_obj_set_size(ring_box_, map_size.x, map_size.y);
  lv_obj_add_event_cb(ring_box_, opaque_tiles_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
  // A cut per layer, of the tiles of the pins that can pulse there (D-085): a pin that never
  // pulses on a layer does not cut its rings into more, smaller pieces. The pieces, their images
  // and their present slots are made once for the largest cut; every list a piece or ring keeps
  // is reserved now for the most any layer puts in it, so a layer change grows nothing (D-064).
  // Every layer the config has gets a cut, empty for one no pin feeds (an enabled layer with no
  // pins, say Air): switching to it lays out no pieces rather than keep the last layer's cut.
  std::size_t layers = pin_layers_.empty() ? 1U : kLayerCount;
  for (std::uint8_t m : pin_layers_) {
    for (std::size_t b = 0; b < 8; ++b)
      layers = ((m >> b) & 1U) != 0U ? std::max(layers, b + 1) : layers;
  }
  cuts_.resize(layers);
  std::size_t most = 0;
  for (std::size_t l = 0; l < layers; ++l) {
    cut_ring_pieces(l, cuts_[l]);
    most = std::max(most, cuts_[l].size());
  }
  pieces_.resize(most);
  {
    BulkVector<std::size_t> ring_pieces(rings_.size(), 0), ring_touch(rings_.size(), 0),
        room_pieces(rooms_.size(), 0);
    for (std::size_t l = 0; l < layers; ++l) {
      std::fill(ring_pieces.begin(), ring_pieces.end(), 0);
      std::fill(ring_touch.begin(), ring_touch.end(), 0);
      std::fill(room_pieces.begin(), room_pieces.end(), 0);
      for (std::size_t n = 0; n < cuts_[l].size(); ++n) {
        const CutPiece& cp = cuts_[l][n];
        RingPiece& p = pieces_[n];
        std::size_t near = 0, rooms = 0;
        for (std::size_t j = 0; j < rings_.size(); ++j) {
          if (!pin_on_layer(j, l)) continue;
          const bool meets = intersects(ring_reach(rings_[j].cx, rings_[j].cy), cp.a);
          near += meets ? 1U : 0U;
          const bool in = meets || std::find(cp.cover.begin(), cp.cover.end(), j) != cp.cover.end();
          ring_touch[j] += in ? 1U : 0U;
        }
        for (std::size_t j : cp.cover) ++ring_pieces[j];
        for (std::size_t k = 0; k < rooms_.size(); ++k) {
          if (intersects(rooms_[k].extent, cp.a) && reaches(rooms_[k], cp.a)) {
            ++rooms;
            ++room_pieces[k];
          }
        }
        if (near > kMaxComposed || rooms > kMaxComposed) ++crowded_;
        p.cover.reserve(std::max(p.cover.capacity(), cp.cover.size()));
        p.current.reserve(std::max(p.current.capacity(), cp.cover.size()));
        p.near.reserve(std::max(p.near.capacity(), near));
        p.rooms_near.reserve(std::max(p.rooms_near.capacity(), rooms));
        // Sized now to everything that ever could reach it: a vector's growth cannot fail softly
        // (memory.h), so preparing a piece must never grow one (D-064).
        p.rings.reserve(std::max(p.rings.capacity(), near));
        p.rooms.reserve(std::max(p.rooms.capacity(), rooms));
      }
      for (std::size_t j = 0; j < rings_.size(); ++j) {
        rings_[j].pieces.reserve(std::max(rings_[j].pieces.capacity(), ring_pieces[j]));
        rings_[j].touch.reserve(std::max(rings_[j].touch.capacity(), ring_touch[j]));
      }
      for (std::size_t k = 0; k < rooms_.size(); ++k) {
        rooms_[k].pieces.reserve(std::max(rooms_[k].pieces.capacity(), room_pieces[k]));
      }
    }
  }
  for (RingPiece& p : pieces_) make_tile(p.t, ring_box_, origin_);
  apply_cut(0);

  // Extra views (D-070) for the cells a ring's tile can overlap. Made now, so every object keeps
  // its place in the tree. (Ring pieces never overlap: they are the cut.)
  for (Cell& c : cells_) {
    for (const Ring& r : rings_) {
      if (intersects(c.rect, r.area)) {
        make_piece_slots(c.t, outline_box_);
        break;
      }
    }
  }
  // The job plans into its own lists (submit_job()): reserved now for the most any unit lists.
  std::size_t most_rooms = kMaxComposed;
  for (Cell& c : cells_) {
    c.refs.reserve(c.rooms.size());
    most_rooms = std::max(most_rooms, c.rooms.size());
  }
  job_.rings.reserve(kMaxComposed);
  job_.rooms.reserve(most_rooms);
  // Present table slots: one per ring piece, then kMaxPieces per cell.
  for (std::size_t i = 0; i < pieces_.size(); ++i) {
    pieces_[i].t.slot = i;
    pieces_[i].t.slots = 1;
  }
  for (std::size_t i = 0; i < cells_.size(); ++i) {
    cells_[i].t.slot = pieces_.size() + i * kMaxPieces;
    cells_[i].t.slots = kMaxPieces;
  }
  // Sized once, so the frame clock and captures never grow them: a due frame per view at most
  // (requeue() can add one more), and everything capture() may hide.
  due_.reserve(2 * present_slots());
  due_out_.reserve(due_.capacity());
  still_.reserve(pieces_.size() + 1U);
  groups_.reserve(pieces_.size());
  group_pieces_.reserve(pieces_.size());
  marked_.assign(pieces_.size(), 0);
  capture_hidden_.reserve(pins_.size() + 16);
  // Staging for captures, the largest unit's size, in any layer's cut (a cell only shrinks from
  // its first area).
  std::size_t largest = 0;
  for (const BulkVector<CutPiece>& cut : cuts_) {
    for (const CutPiece& cp : cut)
      largest = std::max(largest, static_cast<std::size_t>(lv_area_get_size(&cp.a)));
  }
  for (const Cell& c : cells_) {
    largest = std::max(largest, static_cast<std::size_t>(c.t.w) * static_cast<std::size_t>(c.t.h));
  }
  staging_px_ = largest;
  if (!ensure_staging()) ++stats_.alloc_failures;  // asked again at the first capture
}

// The fixed cut (D-085): every ring tile, in config order, splits the rectangles already cut
// into the part inside it and the parts outside, and adds what no rectangle covered yet. Each
// rectangle is then inside or outside every tile; those inside the same tiles that together make
// a rectangle are merged. Pins never move, so the cut never changes: a ring starting or stopping
// changes which pieces need frames and what they show, never where they are.
bool PulseLayer::pin_on_layer(std::size_t pin, std::size_t layer) const {
  if (pin_layers_.empty()) return layer == 0;
  return pin < pin_layers_.size() && layer < 8 && ((pin_layers_[pin] >> layer) & 1U) != 0U;
}

void PulseLayer::cut_ring_pieces(std::size_t layer, BulkVector<CutPiece>& out) const {
  using Cut = CutPiece;
  BulkVector<Cut> cut, next;
  BulkVector<lv_area_t> rest, rest_next;
  lv_area_t part[4];
  for (std::size_t i = 0; i < rings_.size(); ++i) {
    if (!pin_on_layer(i, layer)) continue;  // never pulses here: cuts nothing
    const lv_area_t& tile = rings_[i].area;
    next.clear();
    rest.clear();
    rest.push_back(tile);
    for (Cut& c : cut) {
      if (!intersects(c.a, tile)) {
        next.push_back(std::move(c));
        continue;
      }
      Cut in{lv_area_t{std::max(c.a.x1, tile.x1), std::max(c.a.y1, tile.y1),
                       std::min(c.a.x2, tile.x2), std::min(c.a.y2, tile.y2)},
             c.cover};
      in.cover.push_back(i);
      const std::size_t n = subtract(c.a, tile, part);
      for (std::size_t k = 0; k < n; ++k) next.push_back(Cut{part[k], c.cover});
      next.push_back(std::move(in));
      // What of the tile this rectangle covers is no longer to be added.
      rest_next.clear();
      for (const lv_area_t& r : rest) {
        const std::size_t m = subtract(r, c.a, part);
        for (std::size_t k = 0; k < m; ++k) rest_next.push_back(part[k]);
      }
      rest.swap(rest_next);
    }
    for (const lv_area_t& r : rest) {
      Cut fresh{r, {}};
      fresh.cover.push_back(i);
      next.push_back(std::move(fresh));
    }
    cut.swap(next);
  }
  // Merge neighbours inside the same tiles: in columns (same x span, touching rows), then in
  // rows, until nothing merges. Sorting keeps it near n log n for the schema's 256 pins.
  auto merge_pass = [&cut](bool vertical) {
    std::sort(cut.begin(), cut.end(), [vertical](const Cut& a, const Cut& b) {
      if (a.cover != b.cover) return a.cover < b.cover;
      if (vertical) {
        if (a.a.x1 != b.a.x1) return a.a.x1 < b.a.x1;
        if (a.a.x2 != b.a.x2) return a.a.x2 < b.a.x2;
        return a.a.y1 < b.a.y1;
      }
      if (a.a.y1 != b.a.y1) return a.a.y1 < b.a.y1;
      if (a.a.y2 != b.a.y2) return a.a.y2 < b.a.y2;
      return a.a.x1 < b.a.x1;
    });
    bool merged = false;
    std::size_t kept = 0;
    for (std::size_t k = 0; k < cut.size(); ++k) {
      if (kept > 0) {
        Cut& last = cut[kept - 1];
        const Cut& c = cut[k];
        const bool joins =
            last.cover == c.cover &&
            (vertical ? (last.a.x1 == c.a.x1 && last.a.x2 == c.a.x2 && last.a.y2 + 1 == c.a.y1)
                      : (last.a.y1 == c.a.y1 && last.a.y2 == c.a.y2 && last.a.x2 + 1 == c.a.x1));
        if (joins) {
          (vertical ? last.a.y2 : last.a.x2) = vertical ? c.a.y2 : c.a.x2;
          merged = true;
          continue;
        }
      }
      if (kept != k) cut[kept] = std::move(cut[k]);
      ++kept;
    }
    cut.resize(kept);
    return merged;
  };
  bool merged = true;
  while (merged) {
    merged = merge_pass(true);
    merged = merge_pass(false) || merged;
  }
  // Top to bottom, left to right: the order pieces are prepared in within a ring, and their slots.
  std::sort(cut.begin(), cut.end(), [](const Cut& a, const Cut& b) {
    return a.a.y1 != b.a.y1 ? a.a.y1 < b.a.y1 : a.a.x1 < b.a.x1;
  });
  out.swap(cut);
}

void PulseLayer::apply_cut(std::size_t layer) {
  layer_ = layer < cuts_.size() ? layer : 0;
  const BulkVector<CutPiece>& cut = cuts_[layer_];
  // Every piece gives up its frames and views first: it is about to move (release() revokes it
  // from the present table and drops a set being built for it).
  for (RingPiece& p : pieces_) release(p.t);
  for (std::size_t j = 0; j < rings_.size(); ++j) {
    rings_[j].in_cut = pin_on_layer(j, layer_);
    rings_[j].pieces.clear();
    rings_[j].touch.clear();
  }
  for (Room& r : rooms_) r.pieces.clear();
  piece_n_ = cut.size();
  for (std::size_t n = 0; n < pieces_.size(); ++n) {
    RingPiece& p = pieces_[n];
    p.cover.clear();
    p.near.clear();
    p.rooms_near.clear();
    // Its set went with release(), and its plan goes with it. A job still out on the worker plans
    // into its own lists, which release() made sure are never adopted (collect_job()).
    p.rings.clear();
    p.rooms.clear();
    // A slot past this cut: nothing, nowhere (no ring holds it, so it never needs frames).
    p.t.area = n < cut.size() ? cut[n].a : lv_area_t{0, 0, -1, -1};
    size_tile(p.t, origin_);
    if (n >= cut.size()) {
      p.current.clear();
      continue;
    }
    p.cover.assign(cut[n].cover.begin(), cut[n].cover.end());
    p.current.assign(p.cover.size(), 0);
    for (std::size_t j = 0; j < rings_.size(); ++j) {
      if (rings_[j].in_cut && intersects(ring_reach(rings_[j].cx, rings_[j].cy), p.t.area)) {
        p.near.push_back(j);
      }
    }
    for (std::size_t k = 0; k < rooms_.size(); ++k) {
      if (intersects(rooms_[k].extent, p.t.area) && reaches(rooms_[k], p.t.area)) {
        p.rooms_near.push_back(k);
        rooms_[k].pieces.push_back(n);
      }
    }
    for (std::size_t j : p.cover) rings_[j].pieces.push_back(n);
    for (std::size_t j = 0; j < rings_.size(); ++j) {
      const bool in = std::find(p.cover.begin(), p.cover.end(), j) != p.cover.end() ||
                      std::find(p.near.begin(), p.near.end(), j) != p.near.end();
      if (in) rings_[j].touch.push_back(n);
    }
  }
}

void PulseLayer::set_layer(std::size_t layer) {
  if (layer >= cuts_.size()) layer = 0;
  if (layer == layer_) return;
  apply_cut(layer);
  // The new cut's pieces hold frames for the rings on in it (every piece is dirty after
  // release()). Its pieces are not the old ones, so what fits may differ: rings left on are
  // admitted again as set_ring() admits them (rooms give way first), and the outline cells are
  // refitted to the tiles of the rings now in the cut.
  for (Cell& c : cells_) fit_cell(c);
  if (!fits_at_coarsest(true)) {
    for (std::size_t k = rooms_.size(); k-- > 0 && !fits_at_coarsest(true);) {
      if (rooms_[k].allocated) drop_room(k);
    }
    for (std::size_t i = rings_.size(); i-- > 0 && !fits_at_coarsest(true);) {
      if (rings_[i].allocated) rings_[i].allocated = false;
    }
    for (Cell& c : cells_) fit_cell(c);
  }
  admit_waiting();
  choose_divisor();
  update_visibility();
  ensure_timer();
}

bool PulseLayer::ensure_staging() {
  if (staged_full_.size() == staging_px_ && staged_below_.size() == staging_px_) return true;
  if (staged_full_.resize(staging_px_) && staged_below_.resize(staging_px_)) return true;
  staged_full_.release();  // all or nothing: a capture needs both
  staged_below_.release();
  return false;
}

PulseLayer::~PulseLayer() {
  // Nothing the player may read outlives this: every piece is revoked before any set is freed.
  // When the Screen deletes a visible tree, LVGL's invalidation has already revoked them (the
  // Screen's invalidation hook); this and forget_objects()'s revocation are what empty the table
  // when the deletion invalidates nothing (a hidden tree, one not on a shown screen, invalidation
  // off). Either alone suffices there: host/tests/theme_switch_test.cpp, its second subcase.
  if (table_ != nullptr) table_->revoke_all();
  if (timer_ != nullptr && alive_) lv_timer_delete(timer_);
  // A job still out holds this layer's buffers and reads its tables: it comes back (at most one
  // step later) before anything is freed. Only at destruction, never in the running loop.
  if (job_.out) {
    worker_->cancel(WorkLane::Sprites);
    while (worker_->poll(WorkLane::Sprites) == Worker::Poll::Busy) {
    }
  }
}

void PulseLayer::forget_objects() {
  if (table_ != nullptr) table_->revoke_all();
  alive_ = false;
  if (timer_ != nullptr) lv_timer_delete(timer_);
  timer_ = nullptr;
  for (RingPiece& p : pieces_) {
    for (Piece& v : p.t.pc) v.img = nullptr;
  }
  for (Cell& c : cells_) {
    for (Piece& v : c.t.pc) v.img = nullptr;
  }
  outline_box_ = nullptr;
  ring_box_ = nullptr;
  ring_marker_.clear();
  room_marker_.clear();
  due_.clear();
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
// lv_image_header_t is a set of bit-fields; a unit is at most the screen's size.
#pragma GCC diagnostic ignored "-Wconversion"
#endif
namespace {
lv_obj_t* make_tile_image(lv_obj_t* parent) {
  lv_obj_t* img = lv_image_create(parent);
  lv_obj_remove_style_all(img);
  lv_obj_set_clickable(img, false);
  lv_obj_add_event_cb(img, opaque_image_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
  lv_obj_set_hidden(img, true);
  return img;
}
}  // namespace

void PulseLayer::make_tile(Tile& t, lv_obj_t* parent, lv_point_t parent_origin) {
  t.pc[0].img = make_tile_image(parent);
  t.piece_slots = 1;
  size_tile(t, parent_origin);
}

void PulseLayer::make_piece_slots(Tile& t, lv_obj_t* parent) {
  for (std::size_t k = t.piece_slots; k < kMaxPieces; ++k) t.pc[k].img = make_tile_image(parent);
  t.piece_slots = kMaxPieces;
}

void PulseLayer::size_tile(Tile& t, lv_point_t parent_origin) {
  t.w = lv_area_get_width(&t.area);
  t.h = lv_area_get_height(&t.area);
  t.origin = parent_origin;
  t.frame = nullptr;
  for (Piece& p : t.pc) {
    p.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  }
  layout_pieces(t, &t.area, 1);  // one view, the whole unit, until cut
}

void PulseLayer::layout_pieces(Tile& t, const lv_area_t* rects, std::size_t n) {
  unpublish(t);  // the views move: admitted again once checked where they now are
  if (n > t.piece_slots) {
    n = 1;  // cannot cut that finely: the whole unit (it may then be covered)
    rects = &t.area;
  }
  t.pieces = n;
  const std::uint32_t stride = static_cast<std::uint32_t>(t.w) * 2U;
  for (std::size_t k = 0; k < kMaxPieces; ++k) {
    Piece& p = t.pc[k];
    p.on = k < n;
    if (!p.on) {
      if (alive_ && p.img != nullptr && !lv_obj_is_hidden(p.img)) lv_obj_set_hidden(p.img, true);
      continue;
    }
    const lv_area_t& r = rects[k];
    const std::int32_t w = lv_area_get_width(&r), h = lv_area_get_height(&r);
    p.ox = r.x1 - t.area.x1;
    p.oy = r.y1 - t.area.y1;
    p.dsc.header.w = static_cast<std::uint32_t>(w);
    p.dsc.header.h = static_cast<std::uint32_t>(h);
    p.dsc.header.stride = stride;
    // LVGL wants data_size >= stride * h (lv_draw_buf_init): the last row's stride runs past the
    // view's right edge, a length LVGL only checks and never reads (a draw reads w pixels a row).
    p.dsc.data_size = stride * static_cast<std::uint32_t>(h);
    p.dsc.data =
        t.frame == nullptr
            ? nullptr
            : reinterpret_cast<const std::uint8_t*>(
                  t.frame + static_cast<std::size_t>(p.oy) * static_cast<std::size_t>(t.w) +
                  static_cast<std::size_t>(p.ox));
    if (!alive_ || p.img == nullptr) continue;
    lv_obj_set_pos(p.img, r.x1 - t.origin.x, r.y1 - t.origin.y);
    lv_obj_set_size(p.img, w, h);
    // An lv_image reads its source's size when the source is set, not when it draws: given the
    // same descriptor with a new size it would draw the old size, centred. Set it again.
    if (lv_image_get_src(p.img) == &p.dsc) {
      lv_image_set_src(p.img, nullptr);
      lv_image_set_src(p.img, &p.dsc);
    }
  }
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

void PulseLayer::point(Tile& t, const std::uint16_t* frame) {
  t.frame = frame;
  for (std::size_t k = 0; k < t.pieces; ++k) {
    Piece& p = t.pc[k];
    p.dsc.data = frame == nullptr
                     ? nullptr
                     : reinterpret_cast<const std::uint8_t*>(
                           frame + static_cast<std::size_t>(p.oy) * static_cast<std::size_t>(t.w) +
                           static_cast<std::size_t>(p.ox));
  }
}

void PulseLayer::set_src(Tile& t) {
  if (!alive_) return;
  for (std::size_t k = 0; k < t.pieces; ++k) {
    Piece& p = t.pc[k];
    if (p.img != nullptr && lv_image_get_src(p.img) != &p.dsc) lv_image_set_src(p.img, &p.dsc);
  }
}

void PulseLayer::invalidate_tile(Tile& t) {
  if (!alive_) return;
  for (std::size_t k = 0; k < t.pieces; ++k) {
    if (t.pc[k].img != nullptr && !lv_obj_is_hidden(t.pc[k].img)) lv_obj_invalidate(t.pc[k].img);
  }
}

bool PulseLayer::drop_due(Tile& t) {
  bool any = false;
  for (std::size_t i = 0; i < due_.size();) {
    bool mine = false;
    for (const Piece& p : t.pc) mine = mine || due_[i].dsc == &p.dsc;
    if (mine) {
      due_.erase(due_.begin() + static_cast<std::ptrdiff_t>(i));
      any = true;
    } else {
      ++i;
    }
  }
  return any;
}

void PulseLayer::release(Tile& t) {
  unpublish(t);  // before its set is freed below
  drop_job(&t);
  if (alive_) {
    for (Piece& p : t.pc) {
      if (p.img == nullptr) continue;
      lv_obj_set_hidden(p.img, true);
      lv_image_set_src(p.img, nullptr);
    }
  }
  t.below.release();
  t.full.release();
  t.shown.px.release();
  t.shown.count = 0;
  t.shown.complete = false;
  point(t, nullptr);
  t.captures_match = false;
  t.vis = false;
  t.shown_index = -1;
  t.dirty = true;
  t.hidden = false;
  t.starved = false;
  (void)drop_due(t);
}

std::size_t PulseLayer::bytes_in_use(bool with_rooms) const {
  // What the sprites hold now: captures, tables, frame sets, and the set being composed.
  auto held = [](const Tile& t) { return t.below.bytes() + t.full.bytes() + t.shown.px.bytes(); };
  std::size_t n = job_.next.px.bytes() + job_.below.bytes() + job_.full.bytes() +
                  staged_full_.bytes() + staged_below_.bytes();
  for (const RingRef& ref : job_.rings) n += ref.distance.bytes();
  for (const RoomRef& ref : job_.rooms) n += ref.coverage.bytes() + ref.halo.bytes();
  for (const RingPiece& p : pieces_) {
    n += held(p.t);
    for (const RingRef& ref : p.rings) n += ref.distance.bytes();
    for (const RoomRef& ref : p.rooms) n += ref.coverage.bytes() + ref.halo.bytes();
  }
  for (const Cell& c : cells_) {
    if (!with_rooms || (!cell_live(c) && c.t.shown.px.empty())) continue;
    n += held(c.t);
    for (const RoomRef& ref : c.refs) n += ref.coverage.bytes() + ref.halo.bytes();
  }
  return n;
}

bool PulseLayer::reaches(const Room& room, const lv_area_t& area) {
  for (const Segment& e : room.segments) {
    if (intersects(segment_box(e.ax, e.ay, e.bx, e.by), area)) return true;
  }
  return false;
}

// What every allocated pulse needs once all its frames exist at `rate3`, at the peak: every live
// unit's captures and frames, and room for one unit in composition: its replacement set (a set is
// recomposed while the old one plays) and its tables (2 bytes a pixel each: a ring's distance
// table, or a room's coverage and keyline). Tables exist only while their unit is composed, one
// unit at a time (collect_job() frees them), so only the largest such pair counts; they are
// counted as plan_piece() / plan_cell() allocate them. bytes_in_use() never passes this whenever
// every set is at `rate3` or coarser.
std::size_t PulseLayer::need_at(std::uint32_t rate3, bool with_rooms) const {
  // The two capture staging buffers, held whatever pulses (D-071).
  std::size_t n = staging_px_ * 2U * sizeof(std::uint16_t), largest = 0;
  auto add = [&](const Tile& t, bool ring, std::size_t tables) {
    const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
    // The frames, their guard words and the row of padding after them (FrameSet::pad).
    const std::size_t frames = px * 2U * ((ring ? kRingFrames : kRoomSteps) * 3U / rate3) +
                               (2U * kGuardWords + static_cast<std::size_t>(t.w)) * 2U;
    n += px * 4U + frames;
    largest = std::max(largest, frames + px * 2U * tables);
  };
  for (const RingPiece& p : pieces_) {
    if (!piece_live(p)) continue;
    // The tables plan_piece() allocates: every pulsing ring whose reach meets the piece, and
    // every pulsing room some stroke of which reaches it.
    std::size_t ring_tables = 0, room_tables = 0;
    for (std::size_t j : p.near) ring_tables += (rings_[j].on && rings_[j].allocated) ? 1U : 0U;
    for (std::size_t k : p.rooms_near) {
      room_tables += (rooms_[k].on && rooms_[k].allocated) ? 1U : 0U;
    }
    // planned() lists at most kMaxComposed of each.
    add(p.t, true, std::min(ring_tables, kMaxComposed) + std::min(room_tables, kMaxComposed));
  }
  if (with_rooms) {
    for (const Cell& c : cells_) {
      if (!cell_live(c)) continue;
      std::size_t tables = 0;
      for (std::size_t k : c.rooms) {
        const Room& room = rooms_[k];
        tables += (room.on && room.allocated && reaches(room, c.t.area)) ? 1U : 0U;
      }
      add(c.t, false, tables);
    }
  }
  return n + largest;
}

bool PulseLayer::fits_at_coarsest(bool with_rooms) const {
  return need_at(kMaxDivisor * 3U, with_rooms) <= budget_.memory_bytes;
}

// The smallest divisor of frames per cycle at which every allocated pulse fits the budget at its
// peak (need_at). Finer than before: the old sets (smaller) play while each unit is recomposed.
// Coarser: the old sets are larger than the new, so they are given up first and the units step
// aside until recomposed; keeping them would pass the budget.
void PulseLayer::choose_divisor() {
  std::uint32_t min = budget_.min_divisor;
  if (min < 1U || min > kMaxDivisor || (min & (min - 1U)) != 0U) min = 1;
  std::size_t i = 0;
  while (i + 1 < kRateLadder3.size() && kRateLadder3[i] < min * 3U) ++i;
  while (i + 1 < kRateLadder3.size() && need_at(kRateLadder3[i], true) > budget_.memory_bytes) ++i;
  const std::uint32_t div = kRateLadder3[i];
  if (div == rate3_) return;
  const bool coarser = div > rate3_;
  // Paused, nothing can be rebuilt: coarsening now would only take every playing set away. The
  // pulse that asked for it gets nothing meanwhile (nothing is built), so memory does not grow;
  // set_paused(false) chooses again.
  if (coarser && paused_) return;
  rate3_ = div;
  if (coarser) {
    for (RingPiece& p : pieces_) {
      if (!p.t.shown.px.empty() || piece_live(p)) release(p.t);
    }
    for (Cell& c : cells_) {
      if (cell_live(c)) release(c.t);
    }
  }
  mark_all_dirty(false);
}

void PulseLayer::set_ring(std::size_t pin, bool on) {
  if (pin >= rings_.size() || rings_[pin].on == on) return;
  Ring& r = rings_[pin];
  r.on = on;
  bool freed = false;
  if (on) {
    // Admitted if everything still fits at the coarsest rate with it. Rings come first (D-053):
    // outlines give their memory up, the last room first, and wait; only when giving them all
    // up would make room, never for nothing.
    r.allocated = true;
    if (!fits_at_coarsest(true) && fits_at_coarsest(false)) {
      for (std::size_t k = rooms_.size(); k-- > 0 && !fits_at_coarsest(true);) {
        if (rooms_[k].allocated) drop_room(k);
      }
    }
    if (fits_at_coarsest(true)) {
      fit_cells_under(r.area);  // its tile draws the strokes under it now
    } else {
      r.allocated = false;
    }
  } else if (r.allocated) {
    r.allocated = false;
    fit_cells_under(r.area);  // the cells it covered draw their strokes again
    freed = true;
  }
  // The pieces it holds or reaches: rebuilt where what they show changes, freed where no ring
  // holds them any more (D-085).
  mark_ring_neighbours(pin);
  if (freed) admit_waiting();
  choose_divisor();
  update_visibility();
  ensure_timer();
}

bool PulseLayer::try_admit_room(std::size_t room) {
  Room& r = rooms_[room];
  r.allocated = true;
  fit_cells(r);
  if (fits_at_coarsest(true)) return true;
  drop_room(room);  // frees its cells and refits the shared ones
  return false;
}

void PulseLayer::set_room(std::size_t room, bool on, std::uint32_t colour) {
  if (room >= rooms_.size() || !alive_) return;
  Room& r = rooms_[room];
  const std::uint16_t c565 = rgb565(colour);
  if (on) lv_obj_set_style_line_color(room_marker_[room], lv_color_hex(colour), 0);
  if (r.on == on && (!on || r.colour == c565)) return;
  r.on = on;
  r.colour = c565;
  if (on && !r.allocated) {
    (void)try_admit_room(room);
  } else if (!on && r.allocated) {
    drop_room(room);
    admit_waiting();
  }
  // Every cell this outline passes through is recomposed, and the ring pieces its strokes reach
  // where what they show changes.
  mark_dirty_cells(r.extent);
  mark_room_pieces(room);
  choose_divisor();
  update_visibility();
  ensure_timer();
}

void PulseLayer::recheck_piece(RingPiece& p) {
  if (!piece_live(p)) {
    // No pulsing ring's tile holds it any more: its frames go (another ring's tile that held it
    // has stopped too, or never pulsed).
    if (!p.t.shown.px.empty() || !p.t.below.empty() || job_.tile == &p.t) release(p.t);
    return;
  }
  if (job_.tile == &p.t || p.t.dirty || !p.t.shown.complete || p.t.shown.count == 0 ||
      !plan_matches(p)) {
    p.t.dirty = true;
    return;
  }
  // The playing set is the set that would be built now: kept, and current for every ring.
  mark_current(p);
}

void PulseLayer::mark_ring_neighbours(std::size_t ring) {
  for (std::size_t i : rings_[ring].touch) recheck_piece(pieces_[i]);
  cancel_stale_job();
}

void PulseLayer::mark_room_pieces(std::size_t room) {
  for (std::size_t i : rooms_[room].pieces) recheck_piece(pieces_[i]);
  cancel_stale_job();
}

void PulseLayer::admit_waiting() {
  // Memory came free: pulses waiting for it get it, rings first, then rooms, in config order.
  for (std::size_t i = 0; i < rings_.size(); ++i) {
    Ring& x = rings_[i];
    if (!x.on || x.allocated) continue;
    x.allocated = true;
    if (fits_at_coarsest(true)) {
      fit_cells_under(x.area);
      mark_ring_neighbours(i);  // as set_ring() does: its pieces must show it
    } else {
      x.allocated = false;
    }
  }
  for (std::size_t k = 0; k < rooms_.size(); ++k) {
    Room& x = rooms_[k];
    if (!x.on || x.allocated || !try_admit_room(k)) continue;
    mark_dirty_cells(x.extent);
    mark_room_pieces(k);
  }
}

void PulseLayer::mark_dirty(const lv_area_t& area) {
  for (RingPiece& p : pieces_) {
    if (intersects(p.t.area, area)) p.t.dirty = true;
  }
  mark_dirty_cells(area);
}

void PulseLayer::mark_dirty_cells(const lv_area_t& area) {
  for (Cell& c : cells_) {
    if (intersects(c.t.area, area)) c.t.dirty = true;
  }
  cancel_stale_job();
}

void PulseLayer::cancel_stale_job() {
  // A set being composed from captures that are now out of date is dropped and started again.
  if (job_.tile != nullptr && job_.tile->dirty) drop_job(job_.tile);
}

void PulseLayer::reset_job() {
  job_.tile = nullptr;
  job_.stage = Job::Stage::CaptureFull;
  job_.out = false;
  job_.next.px.release();
  job_.next.pad = 0;
  job_.next.count = 0;
  job_.next.complete = false;
  job_.table = 0;
  job_.filled = false;
  job_.frame = 0;
}

void PulseLayer::drop_job(Tile* t) {
  if (job_.tile == nullptr || (t != nullptr && job_.tile != t)) return;
  if (job_.out) {
    // The worker holds it: it is stopped between two steps and freed when polled back, and the
    // bumped generation stops it being adopted if it finished first (D-069).
    ++job_.tile->gen;
    worker_->cancel(WorkLane::Sprites);
    // Inline, the cancellation runs in this poll, so the set goes now, as it always did; a
    // threaded worker gives it back within a step, to a later prepare_step().
    bool completed = false;
    if (worker_->poll(WorkLane::Sprites, &completed) == Worker::Poll::Finished) {
      collect_job(completed);
    }
    return;
  }
  reset_job();  // still at the main loop's captures: nothing is lent
}

void PulseLayer::mark_all_dirty(bool hide) {
  for (RingPiece& p : pieces_) {
    p.t.dirty = true;
    p.t.hidden = p.t.hidden || hide;
  }
  for (Cell& c : cells_) {
    c.t.dirty = true;
    c.t.hidden = c.t.hidden || hide;
  }
  cancel_stale_job();
  update_visibility();
}

void PulseLayer::set_veiled(bool veiled) {
  if (veiled_ == veiled) return;
  veiled_ = veiled;
  update_visibility();
}

void PulseLayer::cut_tiles() {
  // Ring pieces are disjoint by construction and drawn after every cell; a cell is cut against
  // the tiles of the rings shown, which their pieces fill exactly (D-070, D-085).
  constexpr std::size_t kMaxRects = 16;
  for (Cell& c : cells_) {
    Tile& t = c.t;
    if (!t.vis) continue;
    lv_area_t cur[kMaxRects], next[kMaxRects], part[4];
    std::size_t n = 1;
    cur[0] = t.area;
    bool overflow = false;
    for (const Ring& r : rings_) {
      if (overflow) break;
      if (!r.vis || !intersects(t.area, r.area)) continue;
      std::size_t m = 0;
      for (std::size_t k = 0; k < n && !overflow; ++k) {
        const std::size_t parts = subtract(cur[k], r.area, part);
        if (m + parts > kMaxRects) {
          overflow = true;
          break;
        }
        for (std::size_t q = 0; q < parts; ++q) next[m++] = part[q];
      }
      if (overflow) break;
      std::copy(next, next + m, cur);
      n = m;
    }
    if (overflow) n = kMaxPieces + 1;  // layout_pieces() keeps it whole
    // Unchanged: nothing to move.
    bool same = n == t.pieces;
    for (std::size_t k = 0; same && k < n; ++k) {
      const Piece& p = t.pc[k];
      same = p.ox == cur[k].x1 - t.area.x1 && p.oy == cur[k].y1 - t.area.y1 &&
             static_cast<std::int32_t>(p.dsc.header.w) == lv_area_get_width(&cur[k]) &&
             static_cast<std::int32_t>(p.dsc.header.h) == lv_area_get_height(&cur[k]);
    }
    if (same) continue;
    layout_pieces(t, cur, n);
    if (t.frame != nullptr) set_src(t);
    // Listed frames pointed at the old views; moving the views repaints them anyway.
    (void)drop_due(t);
  }
}

bool PulseLayer::waits_for_ring(std::size_t piece) const {
  // A shown piece (another ring shows it) that a ring not shown yet reaches: rebuilt now, its new
  // set would draw that ring's arc on screen before the ring's own pieces have frames (D-085, "A
  // ring appears whole"). It keeps its old set until every piece of that ring that nothing shows
  // plays a set built while it pulsed, so the ring's arc appears in it as the ring appears, but
  // only while that is safe to wait for:
  // In this order (review of PR 55): (i) a set that draws a pulse that has stopped (a ring off or
  // left without memory, a room off or in another colour) is rebuilt at once, so a stopped pulse
  // leaves the screen without waiting on anything; the starting ring's arc may then show in it
  // early. (ii) It never waits on a piece that is not on its way (refused and waiting for its
  // retry, or not asked for: a capture that failed waits for a change), which could be forever.
  // (iii) Otherwise it waits.
  const RingPiece& p = pieces_[piece];
  if (!p.t.vis) return false;
  for (const RingRef& ref : p.rings) {
    if (!rings_[ref.ring].on || !rings_[ref.ring].allocated) return false;
  }
  for (const RoomRef& ref : p.rooms) {
    const Room& m = rooms_[ref.room];
    if (!m.on || !m.allocated || m.colour != ref.colour) return false;
  }
  for (std::size_t j : p.near) {
    const Ring& r = rings_[j];
    if (!r.on || !r.allocated || !r.in_cut || r.vis) continue;
    bool unready = false, coming = true;
    for (std::size_t n : r.pieces) {
      const RingPiece& q = pieces_[n];
      if (n == piece || q.t.vis) continue;  // a shown piece is not built ahead of the ring
      bool current = false;
      for (std::size_t k = 0; k < q.cover.size(); ++k) {
        if (q.cover[k] == j) current = q.current[k] != 0;
      }
      if (q.t.shown.complete && q.t.shown.count > 0 && !q.t.hidden && current) continue;
      unready = true;
      coming = coming && !q.t.starved && (q.t.dirty || job_.tile == &q.t);
    }
    if (unready && coming) return true;
  }
  return false;
}

bool PulseLayer::ring_ready(std::size_t ring) const {
  for (std::size_t i : rings_[ring].pieces) {
    const RingPiece& p = pieces_[i];
    if (!p.t.shown.complete || p.t.shown.count == 0 || p.t.hidden) return false;
    bool current = false;
    for (std::size_t k = 0; k < p.cover.size(); ++k) {
      if (p.cover[k] == ring) current = p.current[k] != 0;
    }
    if (!current) return false;
  }
  return true;
}

void PulseLayer::update_visibility() {
  if (!alive_) return;
  // A ring appears whole: once every piece of its tile plays a set that shows it.
  for (std::size_t i = 0; i < rings_.size(); ++i) {
    Ring& r = rings_[i];
    r.vis = r.on && r.allocated && r.in_cut && !veiled_ && ring_ready(i);
  }
  // A piece shows while a shown ring's tile holds it (that ring's readiness says its set is
  // complete).
  for (RingPiece& p : pieces_) {
    bool any = false;
    for (std::size_t j : p.cover) any = any || rings_[j].vis;
    p.t.vis = any && p.t.shown.count > 0;
  }
  // An outline appears whole: a cell shows once some pulsing room through it has frames in
  // every one of its cells (a cell being recomposed keeps playing its old set meanwhile).
  for (Cell& c : cells_) {
    bool show = !veiled_ && !c.gone && !c.t.hidden && c.t.shown.count > 0;
    bool any_ready = false;
    for (std::size_t k : c.rooms) {
      const Room& room = rooms_[k];
      any_ready = any_ready || (room.on && room.allocated && room_ready(room));
    }
    c.t.vis = show && any_ready;
  }
  // Each shown cell through the views of it no shown ring's tile overlaps (D-070), then every
  // view shown or hidden with its unit.
  cut_tiles();
  auto apply = [this](Tile& t) {
    if (!t.vis) unpublish(t);
    for (std::size_t k = 0; k < t.pieces; ++k) {
      lv_obj_t* img = t.pc[k].img;
      if (img != nullptr && lv_obj_is_hidden(img) == t.vis) lv_obj_set_hidden(img, !t.vis);
    }
  };
  for (RingPiece& p : pieces_) apply(p.t);
  for (Cell& c : cells_) apply(c.t);
  find_groups();
  for (std::size_t i = 0; i < rings_.size() && i < ring_marker_.size(); ++i) {
    const bool vis = rings_[i].vis;
    if (lv_obj_is_hidden(ring_marker_[i]) == vis) lv_obj_set_hidden(ring_marker_[i], !vis);
  }
  for (std::size_t i = 0; i < rooms_.size(); ++i) {
    const bool on = rooms_[i].on;
    if (lv_obj_is_hidden(room_marker_[i]) == on) lv_obj_set_hidden(room_marker_[i], !on);
  }
}

// What lies under `area` (a software render each, so one per prepare step): with the pins, or
// without the pins that reach into it. Whatever differs between the two is drawn over the pulses.
bool PulseLayer::render_under(const lv_area_t& area, bool with_pins, std::uint16_t* out) {
  lv_display_t* disp = lv_obj_get_display(map_);
  lv_display_enable_invalidation(disp, false);  // a counter in LVGL 9.6: paired below
  // Pulses are never part of what lies under a pulse.
  BulkVector<lv_obj_t*>& hidden = capture_hidden_;
  hidden.clear();
  if (ring_box_ != nullptr && !lv_obj_is_hidden(ring_box_)) hidden.push_back(ring_box_);
  if (outline_box_ != nullptr && !lv_obj_is_hidden(outline_box_)) hidden.push_back(outline_box_);
  for (lv_obj_t* o : never_captured_) {
    if (!lv_obj_is_hidden(o)) hidden.push_back(o);
  }
  if (!with_pins) {
    for (lv_obj_t* p : pins_) {
      if (!lv_obj_is_hidden(p) && intersects(pin_extent(p), area)) hidden.push_back(p);
    }
  }
  for (lv_obj_t* o : hidden) lv_obj_set_hidden(o, true);
  // Where nothing in the map draws, the screen's background shows: capture that, not black.
  const bool ok = render_area(map_, area, out, rgb565(theme::current().background));
  for (lv_obj_t* o : hidden) lv_obj_set_hidden(o, false);
  lv_display_enable_invalidation(disp, true);
  return ok;
}

bool PulseLayer::capture(Tile& t, bool with_pins) {
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  // Refused at construction (or since): asked again here, on the main loop; refused again, the
  // unit starves (starve(): asked again later, D-064, D-085).
  if (!ensure_staging() || staging_px_ < px) {
    starve(t);
    return false;
  }
  BulkBuffer<std::uint16_t>& out = with_pins ? staged_full_ : staged_below_;
  const bool ok = render_under(t.area, with_pins, out.data());
  stats_.captured_px += px;
  if (!with_pins) ++stats_.captures;
  return ok;
}

std::size_t PulseLayer::top_ring(const RingPiece& p) const {
  for (std::size_t k = p.cover.size(); k-- > 0;) {
    const Ring& r = rings_[p.cover[k]];
    if (r.on && r.allocated) return p.cover[k];
  }
  return rings_.size();
}

void PulseLayer::mark_current(RingPiece& p) {
  for (std::size_t k = 0; k < p.cover.size(); ++k) {
    const Ring& r = rings_[p.cover[k]];
    p.current[k] = (r.on && r.allocated) ? 1U : 0U;
  }
}

// Calls `ring(j, reach)` for every ring a unit at `area` owned by `top` composes, in order (its
// own ring first, then the others in config order: what the per-tile layer drew where that
// ring's tile was on top, D-085), and `room(k)` for every pulsing room reaching it, in config
// order; each returns false to stop. `near` and `rooms_near` list the candidates.
template <class RingFn, class RoomFn>
bool PulseLayer::planned(const lv_area_t& area, std::size_t top,
                         const BulkVector<std::size_t>& near,
                         const BulkVector<std::size_t>& rooms_near, RingFn&& ring,
                         RoomFn&& room) const {
  auto pulsing = [this](std::size_t j) { return rings_[j].on && rings_[j].allocated; };
  // At most kMaxComposed of each (compose_frame()'s layers): the rest are not planned, so no
  // table is held for a pulse no frame draws (D-085; PulseStats::crowded_pieces counts the units
  // where that can happen).
  std::size_t rings = 0, rooms = 0;
  bool top_first = false;
  if (top < rings_.size() && pulsing(top)) {
    const lv_area_t reach = ring_reach(rings_[top].cx, rings_[top].cy);
    if (intersects(reach, area)) {
      top_first = true;
      ++rings;
      if (!ring(top, reach)) return false;
    }
  }
  for (std::size_t j : near) {
    if (rings >= kMaxComposed) break;
    if ((top_first && j == top) || !pulsing(j)) continue;
    const lv_area_t reach = ring_reach(rings_[j].cx, rings_[j].cy);
    if (!intersects(reach, area)) continue;
    ++rings;
    if (!ring(j, reach)) return false;
  }
  for (std::size_t k : rooms_near) {
    if (rooms >= kMaxComposed) break;
    const Room& r = rooms_[k];
    if (!r.on || !r.allocated || !intersects(r.extent, area) || !reaches(r, area)) continue;
    ++rooms;
    if (!room(k)) return false;
  }
  return true;
}

bool PulseLayer::plan_area(const lv_area_t& area, std::size_t top,
                           const BulkVector<std::size_t>& near,
                           const BulkVector<std::size_t>& rooms_near, BulkVector<RingRef>& rings,
                           BulkVector<RoomRef>& rooms) const {
  const std::size_t px = static_cast<std::size_t>(lv_area_get_width(&area)) *
                         static_cast<std::size_t>(lv_area_get_height(&area));
  rings.clear();
  rooms.clear();
  return planned(
      area, top, near, rooms_near,
      [&](std::size_t j, const lv_area_t& reach) {
        RingRef ref;
        ref.ring = j;
        ref.box = local_box(reach, area);
        if (!ref.distance.resize(px)) return false;
        rings.push_back(std::move(ref));
        return true;
      },
      [&](std::size_t k) {
        const Room& room = rooms_[k];
        RoomRef ref;
        ref.room = k;
        ref.colour = room.colour;
        for (const Segment& e : room.segments) {
          lv_area_t b = segment_box(e.ax, e.ay, e.bx, e.by);
          if (!clip(b, area)) continue;
          const TileBox lb = local_box(b, area);
          if (ref.box.x1 == ref.box.x0) {
            ref.box = lb;
          } else {
            ref.box.x0 = std::min(ref.box.x0, lb.x0);
            ref.box.y0 = std::min(ref.box.y0, lb.y0);
            ref.box.x1 = std::max(ref.box.x1, lb.x1);
            ref.box.y1 = std::max(ref.box.y1, lb.y1);
          }
        }
        if (!ref.coverage.resize(px) || !ref.halo.resize(px)) return false;
        rooms.push_back(std::move(ref));
        return true;
      });
}

bool PulseLayer::plan_piece(const RingPiece& p) {
  return plan_area(p.t.area, top_ring(p), p.near, p.rooms_near, job_.rings, job_.rooms);
}

bool PulseLayer::plan_matches(const RingPiece& p) const {
  std::size_t ring_at = 0, room_at = 0;
  const bool same = planned(
      p.t.area, top_ring(p), p.near, p.rooms_near,
      [&](std::size_t j, const lv_area_t&) {
        if (ring_at >= p.rings.size() || p.rings[ring_at].ring != j) return false;
        ++ring_at;
        return true;
      },
      [&](std::size_t k) {
        if (room_at >= p.rooms.size() || p.rooms[room_at].room != k ||
            p.rooms[room_at].colour != rooms_[k].colour) {
          return false;
        }
        ++room_at;
        return true;
      });
  return same && ring_at == p.rings.size() && room_at == p.rooms.size();
}

bool PulseLayer::plan_cell(const Cell& c) {
  const std::size_t px = static_cast<std::size_t>(c.t.w) * static_cast<std::size_t>(c.t.h);
  job_.rings.clear();
  job_.rooms.clear();
  // Only rooms listed for the cell can reach it: their strokes are what made it a cell.
  for (std::size_t k : c.rooms) {
    const Room& room = rooms_[k];
    if (!room.on || !room.allocated || !reaches(room, c.t.area)) continue;
    RoomRef ref;
    ref.room = k;
    ref.colour = room.colour;
    ref.box = TileBox{0, 0, c.t.w, c.t.h};
    if (!ref.coverage.resize(px) || !ref.halo.resize(px)) return false;
    job_.rooms.push_back(std::move(ref));
  }
  return true;
}

void PulseLayer::fill_table(RingRef& ref, std::int32_t x0, std::int32_t y0, std::int32_t w,
                            std::int32_t h) const {
  const Ring& o = rings_[ref.ring];
  fill_distance(x0, y0, w, h, o.cx, o.cy, ref.distance.data());
}

void PulseLayer::fill_table(RoomRef& ref, std::int32_t x0, std::int32_t y0, std::int32_t w,
                            std::int32_t h) const {
  const std::size_t px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  std::fill_n(ref.coverage.data(), px, std::uint8_t{0});
  std::fill_n(ref.halo.data(), px, std::uint8_t{0});
  const lv_area_t area{x0, y0, x0 + w - 1, y0 + h - 1};
  for (const Segment& e : rooms_[ref.room].segments) {
    if (!intersects(segment_box(e.ax, e.ay, e.bx, e.by), area)) continue;
    accumulate_segment(x0, y0, w, h, e.ax, e.ay, e.bx, e.by, static_cast<float>(kRoomWidth),
                       ref.coverage.data());
    accumulate_segment(x0, y0, w, h, e.ax, e.ay, e.bx, e.by, static_cast<float>(kRoomHaloWidth),
                       ref.halo.data());
  }
}

void PulseLayer::free_tables(Tile& t) {
  // The lists stay (unchanged() reads which pulses they name, and in what colour); only the
  // tables' pixels go. The next build allocates and fills them again (plan_piece(), plan_cell()).
  if (RingPiece* p = piece_of(&t)) {
    for (RingRef& ref : p->rings) ref.distance.release();
    for (RoomRef& ref : p->rooms) {
      ref.coverage.release();
      ref.halo.release();
    }
  } else if (Cell* cell = cell_of(&t)) {
    for (RoomRef& ref : cell->refs) {
      ref.coverage.release();
      ref.halo.release();
    }
  }
}

bool PulseLayer::refill_tables(Tile& t) {
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  const std::int32_t x0 = t.area.x1, y0 = t.area.y1;
  auto rooms = [&](BulkVector<RoomRef>& refs) {
    for (RoomRef& ref : refs) {
      if (!ref.coverage.resize(px) || !ref.halo.resize(px)) return false;
      fill_table(ref, x0, y0, t.w, t.h);
    }
    return true;
  };
  if (RingPiece* p = piece_of(&t)) {
    for (RingRef& ref : p->rings) {
      if (!ref.distance.resize(px)) return false;
      fill_table(ref, x0, y0, t.w, t.h);
    }
    return rooms(p->rooms);
  }
  if (Cell* cell = cell_of(&t)) return rooms(cell->refs);
  return true;
}

// One unit of the unit's tables and frames. Runs on the worker (or inline): it touches only what
// the job owns, plus tables fixed at construction (see Job in pulse_layer.h).
bool PulseLayer::Job::step() {
  const std::size_t px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  if (!filled) {
    // A pattern no frame holds, so a frame shown before it is composed shows (tests look).
    std::fill_n(next.frames(), next.frame_words(), kUncomposed);
    filled = true;
    return true;
  }
  if (table < rings.size()) {
    layer->fill_table(rings[table++], x0, y0, w, h);
    return true;
  }
  if (table < rings.size() + rooms.size()) {
    layer->fill_table(rooms[table++ - rings.size()], x0, y0, w, h);
    return true;
  }
  if (frame >= next.count) return false;
  const ComposeIn in{below.data(), full.data(), w, h, phase_ms, &rings, &rooms};
  layer->compose_frame(in, frame, next.frame_ms,
                       next.frames() + static_cast<std::size_t>(frame) * px);
  return ++frame < next.count;
}

bool PulseLayer::submit_job() {
  Tile& t = *job_.tile;
  RingPiece* piece = piece_of(&t);
  Cell* cell = piece == nullptr ? cell_of(&t) : nullptr;
  // Lend the captures. The lists are planned into the job's own (reserved at construction): the
  // unit's stay the playing set's plan until a new set is adopted with the job's (collect_job()),
  // so a refused or discarded build never leaves the playing set described by another plan.
  job_.below.swap(t.below);
  job_.full.swap(t.full);
  bool ok = true;
  if (piece != nullptr) {
    ok = plan_piece(*piece);
  } else if (cell != nullptr) {
    ok = plan_cell(*cell);
  }
  const std::uint32_t base = piece != nullptr ? kRingFrameMs : kRoomStepMs;
  job_.next.frame_ms = base * rate3_ / 3U;
  job_.next.count = kCycleMs / job_.next.frame_ms;
  job_.next.complete = false;
  const std::size_t words =
      static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h) * job_.next.count;
  job_.next.pad = static_cast<std::size_t>(t.w);  // see FrameSet::pad
  ok = ok && job_.next.px.resize(words + 2 * kGuardWords + job_.next.pad);
  if (!ok) {
    collect_job(false);  // gives everything back; the caller starves the unit
    return false;
  }
  std::fill_n(job_.next.px.begin(), kGuardWords, kCanary);
  std::fill_n(job_.next.frames() + words, kGuardWords, kCanary);
  std::fill_n(job_.next.frames() + words + kGuardWords, job_.next.pad, std::uint16_t{0});
  job_.x0 = t.area.x1;
  job_.y0 = t.area.y1;
  job_.w = t.w;
  job_.h = t.h;
  job_.phase_ms = t.phase_ms;
  job_.gen = t.gen;
  job_.table = 0;
  job_.filled = false;
  job_.frame = 0;
  job_.stage = Job::Stage::Work;
  job_.out = true;
  (void)worker_->submit(WorkLane::Sprites, job_);  // the lane is ours, and idle here
  return true;
}

void PulseLayer::collect_job(bool completed) {
  Tile& t = *job_.tile;
  job_.out = false;
  stats_.composed_px += static_cast<std::uint64_t>(job_.frame) *
                        static_cast<std::uint64_t>(job_.w) * static_cast<std::uint64_t>(job_.h);
  RingPiece* piece = piece_of(&t);
  Cell* cell = piece == nullptr ? cell_of(&t) : nullptr;
  t.below.swap(job_.below);
  t.full.swap(job_.full);
  const bool adopted = completed && job_.gen == t.gen;
  // Moved entry by entry, within the unit's capacity reserved at construction (D-064): the
  // job's lists keep theirs for the next build.
  auto take = [](auto& to, auto& from) {
    to.clear();
    for (auto& ref : from) to.push_back(std::move(ref));
  };
  if (adopted && piece != nullptr) {
    // The new set's plan goes with it; until now the unit's lists named the playing set's.
    take(piece->rings, job_.rings);
    take(piece->rooms, job_.rooms);
  } else if (adopted && cell != nullptr) {
    take(cell->refs, job_.rooms);
  }
  // Composing is over, built or not: nothing reads the tables until the next build, which
  // allocates and fills them again (need_at() counts them for one unit in composition). A plan
  // not adopted goes with its tables.
  job_.rings.clear();
  job_.rooms.clear();
  free_tables(t);
  if (adopted) {
    ++stats_.sets_built;
    finish_job();
    return;
  }
  if (job_.stage == Job::Stage::Work) ++stats_.sets_discarded;
  t.captures_match = false;  // the captures it took back are newer than the playing set
  // Not wanted any more (released while out): its captures and lists go back too. Captures of
  // another size (the unit was re-laid while the job was out: a layer change, a cell refitted)
  // go as well: need_at() counts the unit at its size now, so keeping them would hold more than
  // the need until the unit was next captured (D-085, Memory).
  const bool needed = piece != nullptr ? piece_live(*piece) : (cell != nullptr && cell_live(*cell));
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  if (needed && (t.below.size() != px || t.full.size() != px)) {
    t.below.release();
    t.full.release();
  }
  if (!needed) {
    t.below.release();
    t.full.release();
    if (piece != nullptr) {
      piece->rings.clear();
      piece->rooms.clear();
    } else if (cell != nullptr) {
      cell->refs.clear();
    }
  }
  reset_job();
}

bool PulseLayer::cell_active(const Cell& c) const {
  for (std::size_t k : c.rooms) {
    if (rooms_[k].on && rooms_[k].allocated) return true;
  }
  return false;
}

bool PulseLayer::room_ready(const Room& r) const {
  for (std::size_t c : r.cells) {
    if (!cells_[c].gone && cells_[c].t.shown.count == 0) return false;
  }
  return true;
}

lv_area_t PulseLayer::cell_area(const Cell& c, std::size_t with) const {
  bool any = false;
  lv_area_t u{};
  for (std::size_t k : c.rooms) {
    const Room& room = rooms_[k];
    if (k != with && !(room.on && room.allocated)) continue;
    for (const Segment& seg : room.segments) {
      lv_area_t b;
      if (!stroke_box(c.rect, seg.ax, seg.ay, seg.bx, seg.by, kRoomHaloWidth, b)) continue;
      u = any ? lv_area_t{std::min(u.x1, b.x1), std::min(u.y1, b.y1), std::max(u.x2, b.x2),
                          std::max(u.y2, b.y2)}
              : b;
      any = true;
    }
  }
  if (!any) return c.t.area;
  u = align_out(u);
  clip(u, c.rect);
  return u;
}

bool PulseLayer::trim_by_rings(lv_area_t& a) const {
  // Twice over: trimming by one ring can make another's cover whole.
  for (int pass = 0; pass < 2; ++pass) {
    for (const Ring& r : rings_) {
      if (!r.on || !r.allocated || !r.in_cut) continue;  // a ring outside the cut draws nothing
      const lv_area_t& b = r.area;
      if (!intersects(a, b)) continue;
      const bool spans_x = b.x1 <= a.x1 && b.x2 >= a.x2;
      const bool spans_y = b.y1 <= a.y1 && b.y2 >= a.y2;
      if (spans_x && spans_y) return false;
      if (spans_x && b.y1 <= a.y1) {
        a.y1 = b.y2 + 1;
      } else if (spans_x && b.y2 >= a.y2) {
        a.y2 = b.y1 - 1;
      } else if (spans_y && b.x1 <= a.x1) {
        a.x1 = b.x2 + 1;
      } else if (spans_y && b.x2 >= a.x2) {
        a.x2 = b.x1 - 1;
      }
      // Otherwise the ring's tile sits inside the cell's or across one corner: the cell keeps
      // that part, and is covered there (falls back to invalidating).
    }
  }
  return true;
}

void PulseLayer::fit_cell(Cell& c) {
  if (!cell_active(c)) return;
  lv_area_t want = cell_area(c, rooms_.size());
  const bool gone = !trim_by_rings(want);
  const bool same = same_area(want, c.t.area);
  if (gone == c.gone && (gone || same)) return;
  release(c.t);    // frames of the old size are no use
  c.refs.clear();  // tables back, capacity kept
  c.gone = gone;
  if (gone) return;
  c.t.area = want;
  size_tile(c.t, lv_point_t{tile_area_.x1, tile_area_.y1});
}

void PulseLayer::fit_cells(const Room& r) {
  for (std::size_t i : r.cells) fit_cell(cells_[i]);
}

void PulseLayer::fit_cells_under(const lv_area_t& area) {
  for (Cell& c : cells_) {
    if (intersects(c.rect, area)) fit_cell(c);
  }
}

void PulseLayer::drop_room(std::size_t room) {
  Room& r = rooms_[room];
  r.allocated = false;
  r.shown_step = -1;
  for (std::size_t i : r.cells) {
    Cell& c = cells_[i];
    if (cell_active(c)) continue;  // another room still pulses through it
    release(c.t);
    c.refs.clear();  // tables back, capacity kept
  }
  fit_cells(r);  // the cells it shared shrink to the rooms left
  mark_dirty_cells(r.extent);
  mark_room_pieces(room);
}

int PulseLayer::ring_frame_at(std::size_t ring, std::uint32_t t_ms) const {
  return static_cast<int>(((t_ms + rings_[ring].phase_ms) % kCycleMs) / kRingFrameMs);
}

std::uint8_t PulseLayer::room_opa_at(std::size_t room, std::uint32_t t_ms) const {
  const Room& r = rooms_[room];
  return kRoomOpa[((t_ms + r.phase_ms) % kCycleMs) / kRoomStepMs];
}

PulseLayer::RingPiece* PulseLayer::piece_of(const Tile* t) {
  return const_cast<RingPiece*>(static_cast<const PulseLayer*>(this)->piece_of(t));
}

const PulseLayer::RingPiece* PulseLayer::piece_of(const Tile* t) const {
  // From the unit's address, in O(1): a ring piece's Tile is its first member.
  if (pieces_.empty()) return nullptr;
  const auto at = reinterpret_cast<std::uintptr_t>(t);
  const auto first = reinterpret_cast<std::uintptr_t>(&pieces_.front().t);
  const auto last = reinterpret_cast<std::uintptr_t>(&pieces_.back().t);
  if (at < first || at > last || (at - first) % sizeof(RingPiece) != 0) return nullptr;
  return &pieces_[(at - first) / sizeof(RingPiece)];
}

PulseLayer::Cell* PulseLayer::cell_of(const Tile* t) {
  for (Cell& c : cells_) {
    if (&c.t == t) return &c;
  }
  return nullptr;
}

// Frame k of the unit's next set: the moment it stands for is k frames after the unit's phase,
// and every pulse in the unit is drawn as it is at that moment.
void PulseLayer::compose_frame(const ComposeIn& in, std::uint32_t k, std::uint32_t frame_ms,
                               std::uint16_t* out) const {
  const std::uint32_t t_ms = (k * frame_ms + kCycleMs - in.phase_ms % kCycleMs) % kCycleMs;
  const std::uint16_t dark = rgb565(theme::current().keyline);
  Overlay overlays[2 * kMaxComposed];
  RingLayer layers[2 * kMaxComposed];
  std::size_t no = 0, nr = 0;
  for (const RoomRef& ref : *in.rooms) {
    if (no + 2 > 2 * kMaxComposed) break;
    const std::uint8_t opa = room_opa_at(ref.room, t_ms);
    overlays[no++] = Overlay{ref.halo.data(), opa_lut(halo_opa(opa)), dark, ref.box};
    overlays[no++] = Overlay{ref.coverage.data(), opa_lut(opa), ref.colour, ref.box};
  }
  const std::uint16_t danger = rgb565(theme::current().danger);
  for (const RingRef& ref : *in.rings) {
    if (nr + 2 > 2 * kMaxComposed) break;
    const auto f = static_cast<std::size_t>(ring_frame_at(ref.ring, t_ms));
    // A dark keyline, then the ring: it reads on a red room as well as on neutral heat.
    layers[nr++] =
        RingLayer{ref.distance.data(), ring_halo_[f].data(), ring_halo_[f].size(), dark, ref.box};
    layers[nr++] = RingLayer{ref.distance.data(), ring_alpha_[f].data(), ring_alpha_[f].size(),
                             danger, ref.box};
  }
  ComposeJob job;
  job.below = in.below;
  job.full = in.full;
  job.out = out;
  job.stride = in.w;
  job.w = in.w;
  job.h = in.h;
  job.overlays = overlays;
  job.overlay_count = no;
  job.rings = layers;
  job.ring_count = nr;
  ops_->compose(job);
}

PulseLayer::ComposeIn PulseLayer::tile_inputs(Tile& t) {
  if (RingPiece* p = piece_of(&t)) {
    return ComposeIn{t.below.data(), t.full.data(), t.w, t.h, t.phase_ms, &p->rings, &p->rooms};
  }
  Cell* c = cell_of(&t);
  static const BulkVector<RoomRef>* none = nullptr;
  return ComposeIn{t.below.data(),
                   t.full.data(),
                   t.w,
                   t.h,
                   t.phase_ms,
                   &no_rings_,
                   c != nullptr ? &c->refs : none};
}

void PulseLayer::show_frame(Tile& t, int index, bool invalidate) {
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  const std::uint16_t* frame = t.shown.frames() + static_cast<std::size_t>(index) * px;
  t.shown_index = index;
  if (!alive_ || t.pc[0].img == nullptr) return;
  if (t.frame == nullptr || lv_image_get_src(t.pc[0].img) != &t.pc[0].dsc) {
    point(t, frame);
    set_src(t);
  }
  if (defer_ && tile_shown(t)) {
    // The embedder shows it (presents it, or invalidates): until then the old frame stays.
    // One entry per view, each at its own place in the frame.
    for (std::size_t k = 0; k < t.pieces; ++k) {
      Piece& pc = t.pc[k];
      const std::uint16_t* at = frame +
                                static_cast<std::size_t>(pc.oy) * static_cast<std::size_t>(t.w) +
                                static_cast<std::size_t>(pc.ox);
      bool listed = false;
      for (Due& d : due_) {
        if (d.dsc == &pc.dsc) {
          d.frame = at;
          listed = true;
        }
      }
      if (!listed) due_.push_back(Due{pc.img, &pc.dsc, at, slot_of(t, k)});
    }
    t.frame = frame;  // what a re-cut points the views at
    return;
  }
  point(t, frame);
  if (invalidate) invalidate_tile(t);
}

void PulseLayer::find_groups() {
  // Every shown piece, joined to the pieces of every shown ring whose tile holds it, and so on:
  // a group is what must change frame in one tick for no ring to show two moments.
  groups_.clear();
  group_pieces_.clear();
  std::fill(marked_.begin(), marked_.end(), std::uint8_t{0});
  // The grid each piece plays on, before: a piece whose grid changes is revoked from the present
  // table (the player holds its old frame time) and admitted again at its next frame.
  auto regrid = [this](Tile& t, std::uint32_t play) {
    if (t.play_ms == play) return;
    unpublish(t);
    t.play_ms = play;
  };
  for (RingPiece& p : pieces_) {
    if (!tile_shown(p.t)) regrid(p.t, 0);
  }
  for (std::size_t s = 0; s < pieces_.size(); ++s) {
    if (marked_[s] != 0U || !tile_shown(pieces_[s].t)) continue;
    Group g;
    g.first = group_pieces_.size();
    g.box = pieces_[s].t.area;
    marked_[s] = 1;
    group_pieces_.push_back(s);
    for (std::size_t at = g.first; at < group_pieces_.size(); ++at) {
      for (std::size_t j : pieces_[group_pieces_[at]].cover) {
        if (!rings_[j].vis) continue;
        for (std::size_t n : rings_[j].pieces) {
          if (marked_[n] != 0U || !tile_shown(pieces_[n].t)) continue;
          marked_[n] = 1;
          group_pieces_.push_back(n);
          const lv_area_t& a = pieces_[n].t.area;
          g.box = {std::min(g.box.x1, a.x1), std::min(g.box.y1, a.y1), std::max(g.box.x2, a.x2),
                   std::max(g.box.y2, a.y2)};
        }
      }
    }
    g.count = group_pieces_.size() - g.first;
    groups_.push_back(g);
    // One moment for the whole group while its sets differ in frame time (after a step to a
    // finer rate every piece is rebuilt one at a time while the old sets play): the moments
    // both frame times hold, their least common multiple, on the ladder again (D-085).
    std::uint32_t play = 0;
    bool mixed = false;
    for (std::size_t m = g.first; m < g.first + g.count; ++m) {
      const std::uint32_t fm = pieces_[group_pieces_[m]].t.shown.frame_ms;
      if (fm == 0) continue;
      mixed = mixed || (play != 0 && fm != play);
      play = play == 0 ? fm : std::lcm(play, fm);
    }
    for (std::size_t m = g.first; m < g.first + g.count; ++m) {
      regrid(pieces_[group_pieces_[m]].t, mixed ? play : 0U);
    }
  }
  if (next_group_ >= groups_.size()) next_group_ = 0;
}

void PulseLayer::finish_job() {
  Tile& t = *job_.tile;
  unpublish(t);  // the player reads the old set until here; it is freed by reset_job() below
  // The new set replaces the old whole; the descriptor moves to it before the old is freed.
  job_.next.complete = true;
  std::swap(t.shown, job_.next);
  t.captures_match = true;
  reset_job();
  t.hidden = false;
  t.starved = false;
  // Planned from the rings' state now: nothing that changed it since let the set be adopted
  // (a ring it holds or reaches starting or stopping drops the job, mark_ring_neighbours()).
  if (RingPiece* p = piece_of(&t)) mark_current(*p);
  int index = frame_index(t, frozen_ ? 0U : lv_tick_get());
  if (index < 0) {
    ++stats_.not_ready;
    index = 0;  // the set is complete, so frame 0 exists
  }
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  point(t, t.shown.frames() + static_cast<std::size_t>(index) * px);
  (void)drop_due(t);  // listed frames of the old set: the invalidation below draws the new one
  if (alive_ && t.pc[0].img != nullptr) {
    set_src(t);
    t.shown_index = index;
    t.shown_ms = lv_tick_get();
    update_visibility();
    invalidate_tile(t);
  }
}

void PulseLayer::starve(Tile& t) {
  // The port refused a buffer for this unit (D-064, D-085). Its set goes: whatever it showed is
  // no longer what would be built (a ring started or stopped, a room's colour or the map under
  // it changed), and nothing old is kept on screen to say otherwise. Every ring whose tile holds
  // a ring piece waits for it, hidden (a ring appears whole); a cell's room outline hides with
  // it (an outline appears whole). It is asked again kStarveRetryMs later while a pulse needs it
  // (retry_starved()), or sooner if something changes under it, not at once (under steady
  // pressure that would refuse again every step). need_at() fits the budget, so a refusal says
  // the port holds less than the budget promised: rare, and the embedder's to see
  // (PulseStats::alloc_failures, starved_units).
  ++stats_.alloc_failures;
  release(t);
  update_visibility();
  t.dirty = false;
  t.starved = true;
  t.starved_at = lv_tick_get();
  any_starved_ = true;
}

void PulseLayer::retry_starved(std::uint32_t now_ms) {
  if (!any_starved_) return;
  bool left = false;
  auto retry = [&left, now_ms](Tile& t, bool needed) {
    if (!t.starved) return;
    if (!needed) {
      // No pulse needs it any more: nothing to ask for (its set, if any, goes with the pulse).
      t.starved = false;
      return;
    }
    left = true;
    if (now_ms - t.starved_at < kStarveRetryMs) return;
    t.dirty = true;  // asked again: built, or starved again
    t.starved_at = now_ms;
  };
  for (RingPiece& p : pieces_) retry(p.t, piece_live(p));
  for (Cell& c : cells_) retry(c.t, cell_live(c));
  any_starved_ = left;
}

void PulseLayer::set_suspended(bool suspended) {
  // Resumed, the frame boundaries of the suspension are not frames dropped: the next tick
  // restarts the accounting from its own time.
  if (suspended_ && !suspended) restart_dropped_accounting_ = true;
  if (suspended && !suspended_ && job_.tile != nullptr) {
    // Nothing is composed while suspended: the set being built is given back (a job out on the
    // worker is asked to stop and is collected after the resume) and built again afterwards.
    job_.tile->dirty = true;
    drop_job(job_.tile);
  }
  suspended_ = suspended;
  if (suspended) due_.clear();
}

void PulseLayer::set_paused(bool paused) {
  if (paused == paused_) return;
  paused_ = paused;
  if (paused && job_.tile != nullptr) {
    // The set being composed is given back; its unit is built again once resumed.
    job_.tile->dirty = true;
    drop_job(job_.tile);
  }
  if (!paused) {
    choose_divisor();  // a coarser rate held back while paused
    update_visibility();
  }
}

bool PulseLayer::prepare_step() {
  if (!alive_ || suspended_) return false;
  struct Timed {
    PulseLayer& self;
    std::uint32_t t0;
    ~Timed() {
      if (self.budget_.micros != nullptr) self.stats_.prepare_us += self.budget_.micros() - t0;
    }
  } timed{*this, budget_.micros != nullptr ? budget_.micros() : 0U};

  if (job_.out) {
    // The worker has the tables and frames (or, inline, one more step runs here now).
    bool completed = false;
    if (worker_->poll(WorkLane::Sprites, &completed) == Worker::Poll::Busy) return true;
    collect_job(completed);
    return pending();
  }
  if (paused_) return false;
  if (job_.tile == nullptr) {
    // The next unit that needs new frames: rings first (the plants), each ring's pieces in turn,
    // then outlines.
    for (const Ring& r : rings_) {
      if (!r.on || !r.allocated) continue;
      for (std::size_t i : r.pieces) {
        if (pieces_[i].t.dirty && !waits_for_ring(i)) {
          job_.tile = &pieces_[i].t;
          break;
        }
      }
      if (job_.tile != nullptr) break;
    }
    for (std::size_t k = 0; k < rooms_.size() && job_.tile == nullptr; ++k) {
      if (!rooms_[k].on || !rooms_[k].allocated) continue;
      for (std::size_t c : rooms_[k].cells) {
        if (cells_[c].t.dirty && !cells_[c].gone) {
          job_.tile = &cells_[c].t;
          break;
        }
      }
    }
    if (job_.tile == nullptr) return false;
    job_.stage = Job::Stage::CaptureFull;
    job_.tile->dirty = false;
  }
  Tile& t = *job_.tile;
  if (job_.stage == Job::Stage::CaptureFull) {
    if (!capture(t, true)) {
      reset_job();  // waits for the next change under the unit
      return pending();
    }
    job_.stage = Job::Stage::CaptureBelow;
    return true;
  }
  if (!capture(t, false)) {
    reset_job();
    return pending();
  }
  if (unchanged(t)) {
    // Nothing under the unit moved (a heat image that is the same here, a pin elsewhere): the
    // playing set is exactly what would be built, so it stays and nothing is composed (D-071).
    ++stats_.sets_kept;
    if (RingPiece* p = piece_of(&t)) mark_current(*p);
    reset_job();
    t.hidden = false;
    update_visibility();
    return pending();
  }
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  if (!t.full.resize(px) || !t.below.resize(px)) {
    reset_job();
    starve(t);
    return pending();
  }
  t.captures_match = false;
  std::copy_n(staged_full_.data(), px, t.full.data());
  std::copy_n(staged_below_.data(), px, t.below.data());
  if (!submit_job()) starve(t);
  return pending();
}

bool PulseLayer::unchanged(Tile& t) const {
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  const RingPiece* piece = piece_of(&t);
  const Cell* cell = nullptr;
  if (piece == nullptr) {
    for (const Cell& c : cells_) cell = &c.t == &t ? &c : cell;
  }
  const std::uint32_t frame_ms = (piece != nullptr ? kRingFrameMs : kRoomStepMs) * rate3_ / 3U;
  if (!t.captures_match || !t.shown.complete || t.shown.count == 0 ||
      t.shown.frame_ms != frame_ms || t.full.size() != px || t.below.size() != px) {
    return false;
  }
  if (!std::equal(t.full.begin(), t.full.end(), staged_full_.data()) ||
      !std::equal(t.below.begin(), t.below.end(), staged_below_.data())) {
    return false;
  }
  // The same pulses, in the same order and colours, as plan_piece() / plan_cell() would list.
  if (piece != nullptr) return plan_matches(*piece);
  if (cell == nullptr) return false;
  std::size_t at = 0;
  for (std::size_t k : cell->rooms) {
    const Room& room = rooms_[k];
    if (!room.on || !room.allocated || !reaches(room, t.area)) continue;
    if (at >= cell->refs.size() || cell->refs[at].room != k ||
        cell->refs[at].colour != room.colour) {
      return false;
    }
    ++at;
  }
  return at == cell->refs.size();
}

void PulseLayer::tick(std::uint32_t now_ms) {
  if (!alive_ || veiled_ || suspended_) return;
  retry_starved(lv_tick_get());  // the real clock, also when frozen
  if (frozen_) now_ms = 0;
  if (restart_dropped_accounting_) {
    restart_dropped_accounting_ = false;
    for (RingPiece& p : pieces_) p.t.shown_ms = now_ms;
    for (Cell& c : cells_) c.t.shown_ms = now_ms;
    for (Ring& r : rings_) {
      r.shown_ms = now_ms;
      r.shown_moment = -1;  // its pieces move to the clock's frame now: counted, nothing dropped
    }
  }
  struct Timed {
    PulseLayer& self;
    std::uint32_t t0;
    ~Timed() {
      if (self.budget_.micros != nullptr) self.stats_.frame_us += self.budget_.micros() - t0;
    }
  } timed{*this, budget_.micros != nullptr ? budget_.micros() : 0U};
  // LVGL keeps 32 invalidated areas per refresh and repaints the whole screen past that: at most
  // kMaxInvalidationsPerTick views are invalidated per tick, the rest show their frame one tick
  // (16 ms) later. Deferred (presented) frames have no such limit.
  std::uint32_t invalidations = 0;
  const std::uint32_t cap = budget_.max_invalidations;
  auto step = [this, now_ms, &invalidations, cap](Tile& t, bool count_dropped) {
    if (t.shown.count == 0 || t.hidden || !tile_shown(t)) return;
    // An area per shown view (D-070): a unit whose views do not all fit this tick waits, with
    // its frame unchanged, for the next.
    if (!defer_ && invalidations + t.pieces > cap) return;
    const std::uint32_t fm = play_ms(t);
    const int index = frame_index(t, now_ms);
    if (index < 0) {
      ++stats_.not_ready;
      return;
    }
    if (index == t.shown_index && now_ms - t.shown_ms < fm) return;
    if (count_dropped && t.shown_index >= 0) {
      // Frame boundaries passed since the last frame shown (wrap-safe), less the one shown now.
      const std::uint32_t passed = (now_ms - t.shown_ms + fm / 2U) / fm;
      if (passed > 1U) stats_.dropped += passed - 1U;
    }
    t.shown_ms = now_ms;
    if (index == t.shown_index) return;  // whole cycles later: the same picture
    show_frame(t, index);
    invalidations += defer_ ? 1U : static_cast<std::uint32_t>(t.pieces);
  };
  if (defer_) {
    for (RingPiece& p : pieces_) step(p.t, false);
  } else {
    // Undeferred, ring pieces move a group at a time (D-085): every piece of a group whose frame
    // changed is pointed at it and the group's box is invalidated once, so no ring shows pieces
    // of two moments (every piece plays at phase 0: a group's pieces change together). Groups
    // that do not fit this tick wait whole, and the next tick starts with the first of them, so
    // every group takes its turn.
    const std::size_t ng = groups_.size(), start = next_group_;
    for (std::size_t i = 0; i < ng; ++i) {
      const std::size_t gi = (start + i) % ng;
      const Group& g = groups_[gi];
      bool changed = false;
      for (std::size_t m = g.first; m < g.first + g.count; ++m) {
        const Tile& t = pieces_[group_pieces_[m]].t;
        if (t.shown.count == 0 || t.hidden) continue;
        const int index = frame_index(t, now_ms);
        changed = changed || (index >= 0 && index != t.shown_index);
      }
      if (!changed) continue;
      if (invalidations + 1U > cap) {
        next_group_ = gi;
        break;
      }
      for (std::size_t m = g.first; m < g.first + g.count; ++m) {
        Tile& t = pieces_[group_pieces_[m]].t;
        if (t.shown.count == 0 || t.hidden) continue;
        const int index = frame_index(t, now_ms);
        if (index < 0) {
          ++stats_.not_ready;
          continue;
        }
        t.shown_ms = now_ms;
        if (index != t.shown_index) show_frame(t, index, false);
      }
      if (alive_ && ring_box_ != nullptr) lv_obj_invalidate_area(ring_box_, &g.box);
      ++invalidations;
    }
  }
  for (Cell& c : cells_) {
    if (cell_live(c)) step(c.t, true);
  }
  // Frames are counted per pulse (a ring, or a room's outline), not per unit: a ring's frame
  // when its pieces move to it (a group that waited this tick has not, D-085), and frame
  // boundaries it skipped as dropped. Its pieces play at phase 0, all on one moment, so the
  // first shown one says which.
  for (Ring& r : rings_) {
    const Tile* lead = nullptr;
    for (std::size_t i = 0; r.vis && i < r.pieces.size() && lead == nullptr; ++i) {
      const Tile& t = pieces_[r.pieces[i]].t;
      if (tile_shown(t) && t.shown_index >= 0 && t.shown.frame_ms != 0) lead = &t;
    }
    if (lead == nullptr) {
      r.shown_moment = -1;
      continue;
    }
    const std::uint32_t moment =
        static_cast<std::uint32_t>(lead->shown_index) * lead->shown.frame_ms;
    if (r.shown_moment >= 0 && moment == static_cast<std::uint32_t>(r.shown_moment)) continue;
    if (r.shown_moment >= 0) {
      // Frames of the grid the group plays (play_ms(): the clock's rate, an older set's coarser
      // one, or both on their least common multiple across a rate step) from the last one
      // counted to this one, and whole cycles passed besides (a stall of a cycle or more ends on
      // a moment it had already shown). Counted against the clock's rate, a coarser grid's every
      // move looked like a skip (review of PR 55).
      const std::uint32_t fm = play_ms(*lead);
      const std::uint32_t ahead =
          (moment + kCycleMs - static_cast<std::uint32_t>(r.shown_moment)) % kCycleMs / fm +
          (now_ms - r.shown_ms) / kCycleMs * (kCycleMs / fm);
      if (ahead > 1U) stats_.dropped += ahead - 1U;
    }
    r.shown_ms = now_ms;
    ++stats_.frames;
    r.shown_moment = static_cast<int>(moment);
  }
  for (Room& room : rooms_) {
    if (!room.on || !room.allocated || room.cells.empty()) continue;
    const Tile& first = cells_[room.cells.front()].t;
    if (first.shown.count == 0 || !first.vis) continue;
    const auto s = static_cast<int>(((now_ms + room.phase_ms) % kCycleMs) / first.shown.frame_ms);
    if (s != room.shown_step) ++stats_.frames;
    room.shown_step = s;
  }
}

std::uint32_t PulseLayer::play_ms(const Tile& t) const {
  // A multiple of the set's frame time (find_groups() takes the group's least common multiple).
  return t.play_ms > t.shown.frame_ms ? t.play_ms : t.shown.frame_ms;
}

int PulseLayer::frame_index(const Tile& t, std::uint32_t now_ms) const {
  if (!t.shown.complete || t.shown.count == 0 || t.shown.frame_ms == 0) return -1;
  // The moment on the group's grid, as a frame of this set (play_ms(): every frame time on the
  // ladder divides the cycle, and so does their least common multiple).
  const std::uint32_t play = play_ms(t);
  const std::uint32_t index = ((now_ms + t.phase_ms) % kCycleMs) / play * (play / t.shown.frame_ms);
  return index < t.shown.count ? static_cast<int>(index) : -1;
}

bool PulseLayer::verify_tile(Tile& t, const char** why) {
  auto fail = [why](const char* w) {
    if (why != nullptr) *why = w;
    return false;
  };
  if (!alive_) return true;
  const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
  const std::uint16_t* b = t.shown.frames();
  // A pointer into a whole frame of the set, given where in the frame it should be.
  auto whole = [&](const std::uint16_t* q, std::size_t offset) {
    if (!t.shown.complete || t.shown.count == 0) return false;
    if (q < b + offset) return false;
    const std::uint16_t* f = q - offset;
    return f < b + t.shown.frame_words() && static_cast<std::size_t>(f - b) % px == 0;
  };
  // Every distinct frame a shown view points at: views of one unit may point at different
  // frames for a moment (a deferred view waiting on LVGL's area limit while another was shown).
  std::array<const std::uint16_t*, kMaxPieces> shown_frames{};
  std::size_t distinct = 0;
  for (std::size_t k = 0; k < kMaxPieces; ++k) {
    Piece& pc = t.pc[k];
    if (pc.img == nullptr) continue;
    const bool hidden = lv_obj_is_hidden(pc.img);
    if (lv_image_get_src(pc.img) != &pc.dsc) {
      if (!hidden && lv_image_get_src(pc.img) != nullptr) {
        return fail("a tile shows a source that is not its descriptor");
      }
      continue;
    }
    if (k >= t.pieces) {
      if (!hidden) return fail("a piece outside the tile's cut is shown");
      continue;
    }
    if (hidden && pc.dsc.data == nullptr) continue;
    const auto w = static_cast<std::int32_t>(pc.dsc.header.w);
    const auto h = static_cast<std::int32_t>(pc.dsc.header.h);
    lv_obj_update_layout(pc.img);  // a re-cut view's new size is applied by the layout
    if (w <= 0 || h <= 0 || pc.ox < 0 || pc.oy < 0 || pc.ox + w > t.w || pc.oy + h > t.h ||
        pc.dsc.header.stride != static_cast<std::uint32_t>(t.w) * 2U ||
        lv_obj_get_width(pc.img) != w || lv_obj_get_height(pc.img) != h ||
        lv_image_get_src_width(pc.img) != w || lv_image_get_src_height(pc.img) != h) {
      return fail("a tile's descriptor or object is not the tile's size");
    }
    if (pc.dsc.data == nullptr) {
      if (hidden) continue;
      return fail("a visible tile has no frame");
    }
    if (!t.shown.complete || t.shown.count == 0)
      return fail("a tile points into an incomplete set");
    if (t.shown.frame_words() != px * t.shown.count)
      return fail("a set is not count frames of w x h");
    const std::size_t offset = static_cast<std::size_t>(pc.oy) * static_cast<std::size_t>(t.w) +
                               static_cast<std::size_t>(pc.ox);
    const auto* q = reinterpret_cast<const std::uint16_t*>(pc.dsc.data);
    if (!whole(q, offset)) return fail("a tile points outside its set, or between frames");
    // What the descriptor claims (data_size bytes from its start) lies inside the set's
    // allocation for the set's last frame too, the worst case for a view low in the unit.
    const std::uint16_t* last_start =
        b + static_cast<std::size_t>(t.shown.count - 1U) * px + offset;
    if (last_start + pc.dsc.data_size / 2U > t.shown.px.data() + t.shown.px.size()) {
      return fail("a piece's descriptor claims memory past its set's allocation");
    }
    const std::uint16_t* f = q - offset;
    if (std::find(shown_frames.begin(),
                  shown_frames.begin() + static_cast<std::ptrdiff_t>(distinct),
                  f) == shown_frames.begin() + static_cast<std::ptrdiff_t>(distinct)) {
      shown_frames[distinct++] = f;
    }
    for (const Due& d : due_) {
      if (d.dsc == &pc.dsc && !whole(d.frame, offset)) {
        return fail("a listed frame lies outside its set");
      }
    }
  }
  // The frame shown equals that frame composed afresh from the unit's captures, unless the unit
  // is being recaptured (its old set plays meanwhile, from captures that are being replaced).
  if (distinct > 0 && !t.dirty && t.captures_match && job_.tile != &t && !t.below.empty() &&
      !t.full.empty()) {
    if (!reference_.resize(px)) return fail("no memory to compose a reference frame");
    // The tables went when the set was built (collect_job()): filled again here, from the same
    // lists, for the comparison only, and given back before returning.
    if (!refill_tables(t)) {
      free_tables(t);
      return fail("no memory for the tables of a reference frame");
    }
    bool same = true;
    for (std::size_t n = 0; n < distinct && same; ++n) {
      const std::uint16_t* f = shown_frames[n];
      const auto k = static_cast<std::uint32_t>(static_cast<std::size_t>(f - b) / px);
      compose_frame(tile_inputs(t), k, t.shown.frame_ms, reference_.data());
      same = std::equal(reference_.begin(), reference_.end(), f);
    }
    free_tables(t);
    if (!same) return fail("a shown frame differs from the same frame composed again");
  }
  return true;
}

std::uint32_t PulseLayer::check_canaries() const {
  std::uint32_t bad = 0;
  auto check = [&bad](const FrameSet& f) {
    if (f.px.size() < 2 * kGuardWords + f.pad) return;
    const std::size_t tail = f.px.size() - f.pad;  // the trailing guard ends here
    for (std::size_t i = 0; i < kGuardWords; ++i) {
      if (f.px[i] != kCanary || f.px[tail - 1 - i] != kCanary) {
        ++bad;
        return;
      }
    }
  };
  for (const RingPiece& p : pieces_) check(p.t.shown);
  for (const Cell& c : cells_) check(c.t.shown);
  check(job_.next);
  return bad;
}

bool PulseLayer::verify_shown(const char** why) {
  auto fail = [why](const char* w) {
    if (why != nullptr) *why = w;
    return false;
  };
  for (RingPiece& p : pieces_) {
    if (!verify_tile(p.t, why)) return false;
    // A ring piece shown belongs to a shown ring's tile (D-085: a ring appears whole).
    if (alive_ && p.t.vis) {
      bool any = false;
      for (std::size_t j : p.cover) any = any || rings_[j].vis;
      if (!any) return fail("a ring piece is shown with no shown ring's tile holding it");
      // Settled (nothing to rebuild, nothing being built), it plays the set that would be planned
      // now: its plan, which names the playing set's pulses, matches. A refused unit has no set
      // (starve()), so it is never shown.
      if (!p.t.dirty && job_.tile != &p.t && !plan_matches(p)) {
        return fail("a settled ring piece plays a set planned for other pulses");
      }
    }
  }
  for (std::size_t i = 0; i < rings_.size(); ++i) {
    if (!alive_ || !rings_[i].vis) continue;
    for (std::size_t n : rings_[i].pieces) {
      if (!pieces_[n].t.vis) return fail("a shown ring's tile has a piece not shown");
    }
  }
  for (Cell& c : cells_) {
    if (!verify_tile(c.t, why)) return false;
  }
  return true;
}

void PulseLayer::unpublish(const Tile& t) {
  if (table_ == nullptr) return;
  for (std::size_t k = 0; k < t.slots; ++k) table_->revoke(t.slot + k);
}

bool PulseLayer::anim_piece(std::size_t slot, AnimPiece& out) const {
  const Tile* t = nullptr;
  std::size_t k = 0;
  if (slot < pieces_.size()) {
    t = &pieces_[slot].t;
  } else if (slot - pieces_.size() < cells_.size() * kMaxPieces) {
    const std::size_t i = slot - pieces_.size();
    t = &cells_[i / kMaxPieces].t;
    k = i % kMaxPieces;
  }
  if (t == nullptr || !alive_ || veiled_ || !tile_shown(*t) || k >= t->pieces ||
      !t->shown.complete || t->shown.count == 0 || t->shown.frame_ms == 0) {
    return false;
  }
  const Piece& pc = t->pc[k];
  const std::size_t px = static_cast<std::size_t>(t->w) * static_cast<std::size_t>(t->h);
  const std::size_t offset = static_cast<std::size_t>(pc.oy) * static_cast<std::size_t>(t->w) +
                             static_cast<std::size_t>(pc.ox);
  out = AnimPiece{};
  out.x = t->area.x1 + pc.ox;
  out.y = t->area.y1 + pc.oy;
  out.w = static_cast<std::int32_t>(pc.dsc.header.w);
  out.h = static_cast<std::int32_t>(pc.dsc.header.h);
  out.stride = t->w;
  out.frame_px = px;
  out.phase_ms = t->phase_ms;
  out.cycle_ms = kCycleMs;
  if (frozen_) {
    // Still mode: one fixed frame, the one tick() shows for time 0.
    const int index = frame_index(*t, 0);
    if (index < 0) return false;
    out.px = t->shown.frames() + static_cast<std::size_t>(index) * px + offset;
    out.count = 1;
    out.frame_ms = kCycleMs;
    out.phase_ms = 0;
    return true;
  }
  out.px = t->shown.frames() + offset;
  // On the group's grid (find_groups()): every step-th frame, each held for the grid's time.
  const std::uint32_t step = play_ms(*t) / t->shown.frame_ms;
  out.count = t->shown.count / step;
  out.frame_ms = t->shown.frame_ms * step;
  out.frame_px = px * step;
  return true;
}

const BulkVector<PulseLayer::Still>& PulseLayer::freeze_group(std::size_t slot,
                                                              const std::uint16_t* frame,
                                                              bool point_frames) {
  still_.clear();
  auto view_area = [](const Tile& t, std::size_t k) {
    const Piece& pc = t.pc[k];
    return lv_area_t{t.area.x1 + pc.ox, t.area.y1 + pc.oy,
                     t.area.x1 + pc.ox + static_cast<std::int32_t>(pc.dsc.header.w) - 1,
                     t.area.y1 + pc.oy + static_cast<std::int32_t>(pc.dsc.header.h) - 1};
  };
  if (slot >= pieces_.size()) {
    if (slot - pieces_.size() < cells_.size() * kMaxPieces) {
      const std::size_t i = slot - pieces_.size();
      const Tile& t = cells_[i / kMaxPieces].t;
      still_.push_back(Still{slot, t.pc[i % kMaxPieces].img, view_area(t, i % kMaxPieces)});
    }
    return still_;
  }
  const Tile& first = pieces_[slot].t;
  if (!tile_shown(first) || !first.shown.complete || first.shown.frame_ms == 0 ||
      frame == nullptr) {
    still_.push_back(Still{slot, first.pc[0].img, view_area(first, 0)});
    return still_;
  }
  // The moment a frame of `t`'s set shows (every piece plays at phase 0): k frames of its set's
  // frame time.
  auto moment_of = [](const Tile& t, const std::uint16_t* f) {
    const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
    const auto k = static_cast<std::uint32_t>(static_cast<std::size_t>(f - t.shown.frames()) /
                                              std::max<std::size_t>(px, 1));
    return k * t.shown.frame_ms;
  };
  std::uint32_t moment = moment_of(first, frame);
  // Every piece reachable from it through shown rings' tiles, a piece at a time (each piece is
  // listed once, so this is bounded by the pieces, with no container grown: D-064).
  std::fill(marked_.begin(), marked_.end(), std::uint8_t{0});
  marked_[slot] = 1;
  still_.push_back(Still{slot, first.pc[0].img, view_area(first, 0)});
  for (std::size_t at = 0; at < still_.size(); ++at) {
    for (std::size_t j : pieces_[still_[at].slot].cover) {
      if (!rings_[j].vis) continue;
      for (std::size_t n : rings_[j].pieces) {
        if (marked_[n] != 0U) continue;
        marked_[n] = 1;
        Tile& t = pieces_[n].t;
        if (!tile_shown(t) || !t.shown.complete || t.shown.frame_ms == 0) continue;
        still_.push_back(Still{n, t.pc[0].img, view_area(t, 0)});
      }
    }
  }
  if (!point_frames) return still_;
  // A group with a piece already frozen is still at that piece's moment: the rest join it there
  // (a piece thawed by a change over it alone, its next frame due). A frozen piece's descriptor
  // is what the panel shows and nothing redraws it, so the group's moment is never moved
  // (D-082's freeze invariant; D-085: one moment per ring). The first frozen member's: two groups
  // frozen apart that a starting ring joins keep their two moments (D-085, "Not covered").
  auto frozen = [this](std::size_t n) { return table_ != nullptr && table_->frozen(n); };
  for (const Still& s : still_) {
    const Tile& t = pieces_[s.slot].t;
    const auto* held =
        static_cast<const std::uint16_t*>(static_cast<const void*>(t.pc[0].dsc.data));
    if (!frozen(s.slot) || held == nullptr || held < t.shown.frames() ||
        held >= t.shown.frames() + t.shown.frame_words()) {
      continue;
    }
    moment = moment_of(t, held);
    break;
  }
  // Each on its frame for that moment (the clock's own arithmetic, frame_index()); a frozen
  // piece already is.
  for (const Still& s : still_) {
    if (frozen(s.slot)) continue;
    Tile& t = pieces_[s.slot].t;
    const int index = frame_index(t, moment);
    if (index < 0) continue;
    const std::size_t px = static_cast<std::size_t>(t.w) * static_cast<std::size_t>(t.h);
    point(t, t.shown.frames() + static_cast<std::size_t>(index) * px);
    t.shown_index = index;
  }
  return still_;
}

const BulkVector<PulseLayer::Due>& PulseLayer::take_due() {
  due_out_.clear();
  std::swap(due_out_, due_);
  return due_out_;
}

void PulseLayer::on_timer(lv_timer_t* t) {
  auto* self = static_cast<PulseLayer*>(lv_timer_get_user_data(t));
  self->tick(lv_tick_get());
  bool any = false;
  for (const Ring& r : self->rings_) any = any || r.on;
  for (const Room& r : self->rooms_) any = any || r.on;
  if (!any) {
    lv_timer_delete(self->timer_);
    self->timer_ = nullptr;
  }
}

void PulseLayer::ensure_timer() {
  if (!alive_ || timer_ != nullptr) return;
  bool any = false;
  for (const Ring& r : rings_) any = any || r.on;
  for (const Room& r : rooms_) any = any || r.on;
  if (any) timer_ = lv_timer_create(on_timer, kTickMs, this);
}

bool PulseLayer::pending() const {
  if (job_.tile != nullptr) return true;
  for (const Ring& r : rings_) {
    if (!r.on || !r.allocated) continue;
    for (std::size_t i : r.pieces) {
      if (pieces_[i].t.dirty && !waits_for_ring(i)) return true;
    }
  }
  for (const Cell& c : cells_) {
    if (cell_live(c) && c.t.dirty) return true;
  }
  return false;
}

PulseStats PulseLayer::stats() const {
  PulseStats s = stats_;
  s.tile_bytes = bytes_in_use();
  s.rings_shown = 0;
  s.rooms_animated = 0;
  s.frame_divisor = rate3_ / 3U;
  s.frame_rate3 = rate3_;
  for (std::size_t k = 0; k < kRateLadder3.size(); ++k)
    s.need_bytes[k] = need_at(kRateLadder3[k], true);
  s.budget_bytes = budget_.memory_bytes;
  s.crowded_pieces = crowded_;
  s.pending = pending();
  s.paused = paused_;
  for (std::size_t i = 0; i < rings_.size(); ++i) {
    const Ring& r = rings_[i];
    if (!r.on || !r.allocated || !r.in_cut) continue;
    // Built: every piece of its tile holds a complete set that shows it (hidden or not).
    bool built = true;
    for (std::size_t n : r.pieces) {
      const RingPiece& p = pieces_[n];
      bool current = false;
      for (std::size_t k = 0; k < p.cover.size(); ++k) {
        if (p.cover[k] == i) current = p.current[k] != 0;
      }
      built = built && p.t.shown.complete && p.t.shown.count > 0 && current;
    }
    s.rings_shown += built ? 1U : 0U;
  }
  for (const RingPiece& p : pieces_) {
    if (p.cover.empty()) continue;  // not in the shown layer's cut
    ++s.ring_pieces;
    s.ring_slivers += (p.t.w <= theme::kTileAlign || p.t.h <= theme::kTileAlign) ? 1U : 0U;
  }
  for (const RingPiece& p : pieces_) {
    if (!piece_live(p)) continue;
    ++s.ring_units;
    s.ring_unit_px += static_cast<std::size_t>(p.t.w) * static_cast<std::size_t>(p.t.h);
  }
  for (const Room& room : rooms_) {
    s.rooms_animated += (room.on && room.allocated && room_ready(room)) ? 1U : 0U;
  }
  for (const RingPiece& p : pieces_) s.starved_units += p.t.starved ? 1U : 0U;
  for (const Cell& c : cells_) s.starved_units += c.t.starved ? 1U : 0U;
  return s;
}

PulsePieceView PulseLayer::piece_view(std::size_t piece) const {
  PulsePieceView v;
  if (piece >= pieces_.size()) return v;
  const RingPiece& p = pieces_[piece];
  v.area = p.t.area;
  v.live = piece_live(p);
  v.shown = p.t.vis && p.t.pc[0].img != nullptr && !lv_obj_is_hidden(p.t.pc[0].img);
  v.cover.assign(p.cover.begin(), p.cover.end());
  v.near.assign(p.near.begin(), p.near.end());
  v.top = top_ring(p);
  v.image = p.t.pc[0].img;
  if (p.t.shown.complete) {
    v.frames = p.t.shown.frames();
    v.count = p.t.shown.count;
    v.frame_ms = p.t.shown.frame_ms;
  }
  return v;
}

std::vector<std::size_t> PulseLayer::pieces_of_ring(std::size_t ring) const {
  if (ring >= rings_.size()) return {};
  return std::vector<std::size_t>(rings_[ring].pieces.begin(), rings_[ring].pieces.end());
}

bool PulseLayer::tile_reference(std::size_t ring, std::uint32_t t_ms,
                                BulkBuffer<std::uint16_t>& out) {
  if (ring >= rings_.size()) return false;
  const lv_area_t area = rings_[ring].area;
  const std::int32_t w = lv_area_get_width(&area), h = lv_area_get_height(&area);
  const std::size_t px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  BulkBuffer<std::uint16_t> full, below;
  if (!out.resize(px) || !full.resize(px) || !below.resize(px)) return false;
  if (!render_under(area, true, full.data()) || !render_under(area, false, below.data())) {
    return false;
  }
  // The per-tile layer's own list (its plan_ring(), kept here word for word so the comparison
  // does not lean on plan_area()): its own ring first, then every other pulsing ring whose reach
  // meets the tile in config order; every pulsing room some stroke of which meets the tile.
  BulkVector<RingRef> refs;
  BulkVector<RoomRef> room_refs;
  refs.reserve(rings_.size());
  room_refs.reserve(rooms_.size());
  for (std::size_t n = 0; n < rings_.size(); ++n) {
    const std::size_t j = n == 0 ? ring : (n <= ring ? n - 1 : n);
    const Ring& o = rings_[j];
    if (!o.on || !o.allocated || !o.in_cut) continue;
    const lv_area_t reach{
        static_cast<std::int32_t>(o.cx) - kRingReach, static_cast<std::int32_t>(o.cy) - kRingReach,
        static_cast<std::int32_t>(o.cx) + kRingReach, static_cast<std::int32_t>(o.cy) + kRingReach};
    if (!intersects(reach, area)) continue;
    RingRef ref;
    ref.ring = j;
    ref.box = local_box(reach, area);
    if (!ref.distance.resize(px)) return false;
    refs.push_back(std::move(ref));
  }
  for (std::size_t k = 0; k < rooms_.size(); ++k) {
    const Room& room = rooms_[k];
    if (!room.on || !room.allocated || !intersects(room.extent, area)) continue;
    RoomRef ref;
    ref.room = k;
    ref.colour = room.colour;
    bool any = false;
    for (const Segment& e : room.segments) {
      lv_area_t b{static_cast<std::int32_t>(std::min(e.ax, e.bx)) - kRoomHaloWidth,
                  static_cast<std::int32_t>(std::min(e.ay, e.by)) - kRoomHaloWidth,
                  static_cast<std::int32_t>(std::max(e.ax, e.bx)) + kRoomHaloWidth,
                  static_cast<std::int32_t>(std::max(e.ay, e.by)) + kRoomHaloWidth};
      if (!intersects(b, area)) continue;
      any = true;
      if (clip(b, area)) {
        const TileBox lb = local_box(b, area);
        if (ref.box.x1 == ref.box.x0) {
          ref.box = lb;
        } else {
          ref.box.x0 = std::min(ref.box.x0, lb.x0);
          ref.box.y0 = std::min(ref.box.y0, lb.y0);
          ref.box.x1 = std::max(ref.box.x1, lb.x1);
          ref.box.y1 = std::max(ref.box.y1, lb.y1);
        }
      }
    }
    if (!any) continue;
    if (!ref.coverage.resize(px) || !ref.halo.resize(px)) return false;
    room_refs.push_back(std::move(ref));
  }
  for (RingRef& r : refs) fill_table(r, area.x1, area.y1, w, h);
  for (RoomRef& r : room_refs) fill_table(r, area.x1, area.y1, w, h);
  const ComposeIn in{below.data(), full.data(), w, h, 0, &refs, &room_refs};
  // Phase 0: frame k stands for the moment k frames of 1 ms (any phase shows the same moment).
  compose_frame(in, t_ms % kCycleMs, 1, out.data());
  return true;
}

}  // namespace hearthmap::ui::detail
