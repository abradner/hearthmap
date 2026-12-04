#include "hearthmap/ui/present.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include "lvgl_private.h"

namespace hearthmap::ui {

namespace {

bool inside(const lv_area_t& inner, const lv_area_t& outer) {
  return inner.x1 >= outer.x1 && inner.y1 >= outer.y1 && inner.x2 <= outer.x2 &&
         inner.y2 <= outer.y2;
}

bool overlaps(const lv_area_t& a, const lv_area_t& b) {
  return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

bool transformed_style(const lv_obj_t* o) {
  return lv_obj_get_style_transform_scale_x(o, LV_PART_MAIN) != LV_SCALE_NONE ||
         lv_obj_get_style_transform_scale_y(o, LV_PART_MAIN) != LV_SCALE_NONE ||
         lv_obj_get_style_transform_rotation(o, LV_PART_MAIN) != 0 ||
         lv_obj_get_style_transform_skew_x(o, LV_PART_MAIN) != 0 ||
         lv_obj_get_style_transform_skew_y(o, LV_PART_MAIN) != 0;
}

// Whether `o` itself puts pixels on the screen (a background, border, outline, shadow or
// background image), for the layer objects, which are transparent only by default.
bool draws_itself(const lv_obj_t* o) {
  return lv_obj_get_style_bg_opa(o, LV_PART_MAIN) > LV_OPA_TRANSP ||
         lv_obj_get_style_bg_image_src(o, LV_PART_MAIN) != nullptr ||
         (lv_obj_get_style_border_width(o, LV_PART_MAIN) > 0 &&
          lv_obj_get_style_border_opa(o, LV_PART_MAIN) > LV_OPA_TRANSP) ||
         (lv_obj_get_style_outline_width(o, LV_PART_MAIN) > 0 &&
          lv_obj_get_style_outline_opa(o, LV_PART_MAIN) > LV_OPA_TRANSP) ||
         (lv_obj_get_style_shadow_width(o, LV_PART_MAIN) > 0 &&
          lv_obj_get_style_shadow_opa(o, LV_PART_MAIN) > LV_OPA_TRANSP);
}

// A plain container that puts no pixels of its own on the screen: the base class (which draws
// only its style), no style part that draws, and no event callback that could draw. Its children
// are what count (the overlay's scrim, a box the size of the card and its hint, draws nothing).
bool draws_nothing(lv_obj_t* o) {
  if (lv_obj_get_class(o) != &lv_obj_class || draws_itself(o)) return false;
  const std::uint32_t n = lv_obj_get_event_count(o);
  for (std::uint32_t i = 0; i < n; ++i) {
    const lv_event_dsc_t* d = lv_obj_get_event_dsc(o, i);
    if (d == nullptr) continue;
    const std::uint32_t code =
        d->filter & ~static_cast<std::uint32_t>(LV_EVENT_PREPROCESS | LV_EVENT_MARKED_DELETING);
    if (code == LV_EVENT_ALL ||
        (code >= LV_EVENT_DRAW_MAIN_BEGIN && code <= LV_EVENT_DRAW_TASK_ADDED)) {
      return false;
    }
  }
  return true;
}

// Styles that make LVGL draw a subtree into a layer and composite it (translucent, masked or
// blended), so the tile's pixels on the panel are not the tile's own.
bool layered(const lv_obj_t* o) {
  return lv_obj_get_style_opa_layered(o, LV_PART_MAIN) < LV_OPA_COVER ||
         lv_obj_get_style_blend_mode(o, LV_PART_MAIN) != LV_BLEND_MODE_NORMAL ||
         lv_obj_get_style_bitmap_mask_src(o, LV_PART_MAIN) != nullptr;
}

// Draw order walk: an object draws, then its children in order. `after` turns true once the
// tile has been passed; any visible object after that reaching into `area` covers it.
struct CoverWalk {
  const lv_obj_t* tile;
  lv_area_t area;
  bool after = false;
  bool covered = false;
  /// With `found`: every object drawn after the tile that reaches into the area is listed (up
  /// to `cap`) and the walk goes on; a transformed one, or more than `cap`, sets `refused`.
  lv_obj_t** found = nullptr;
  std::size_t cap = 0, n_found = 0;
  bool refused = false;

  void visit(lv_obj_t* o, bool check_self) {
    if ((covered && found == nullptr) || refused || lv_obj_is_hidden(o)) return;
    if (o == tile) {
      after = true;
      return;  // its own children are refused separately (HasChildren)
    }
    // A transformed object's untransformed area says nothing about where it draws: refuse.
    if (after && transformed_style(o)) {
      covered = true;
      refused = true;
      return;
    }
    if (after && check_self && !draws_nothing(o)) {
      lv_area_t a;
      lv_obj_get_coords(o, &a);
      const int32_t ext = lv_obj_get_ext_draw_size(o);
      a.x1 -= ext;
      a.y1 -= ext;
      a.x2 += ext;
      a.y2 += ext;
      if (overlaps(a, area)) {
        covered = true;
        if (found == nullptr) return;
        if (n_found == cap) {
          refused = true;
          return;
        }
        found[n_found++] = o;
      }
    }
    const uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n && (!covered || found != nullptr) && !refused; ++i) {
      visit(lv_obj_get_child(o, static_cast<int32_t>(i)), true);
    }
  }
};

// Runs `walk` over the screen, then over the top and system layers, which draw over every
// screen. The layer objects are screen-sized and transparent by default, so a layer counts by
// its children, and by itself only if it has been styled to draw.
void walk_over(CoverWalk& walk, lv_obj_t* screen, lv_display_t* disp) {
  walk.visit(screen, false);
  for (lv_obj_t* layer : {lv_display_get_layer_top(disp), lv_display_get_layer_sys(disp)}) {
    if (layer == nullptr) continue;
    lv_obj_update_layout(layer);
    walk.after = true;
    walk.visit(layer, draws_itself(layer));
  }
}

}  // namespace

PresentBlock present_check(lv_obj_t* image, const lv_image_dsc_t& dsc) {
  if (image == nullptr || !lv_obj_check_type(image, &lv_image_class) ||
      lv_image_get_src(image) != &dsc) {
    return PresentBlock::NotImage;
  }
  if (dsc.header.cf != LV_COLOR_FORMAT_RGB565 || dsc.header.w == 0 || dsc.header.h == 0 ||
      dsc.header.stride < dsc.header.w * 2U || dsc.header.stride % 2U != 0U ||
      dsc.data == nullptr) {
    return PresentBlock::NotRgb565;
  }
  lv_display_t* disp = lv_obj_get_display(image);
  if (disp != nullptr && disp->rendering_in_progress) return PresentBlock::Refreshing;
  lv_obj_t* screen = lv_obj_get_screen(image);
  // During a screen-load animation the outgoing screen may be drawn over the new one.
  if (disp == nullptr || screen != lv_display_get_screen_active(disp) ||
      disp->prev_scr != nullptr || disp->scr_to_load != nullptr) {
    return PresentBlock::NotOnActiveScreen;
  }
  lv_obj_update_layout(image);

  for (const lv_obj_t* o = image; o != nullptr; o = lv_obj_get_parent(o)) {
    if (lv_obj_is_hidden(o)) return PresentBlock::Hidden;
  }
  if (lv_obj_get_style_opa_recursive(image, LV_PART_MAIN) < LV_OPA_COVER ||
      lv_obj_get_style_image_opa(image, LV_PART_MAIN) < LV_OPA_COVER ||
      lv_obj_get_style_image_recolor_opa(image, LV_PART_MAIN) > LV_OPA_TRANSP ||
      lv_obj_get_style_blend_mode(image, LV_PART_MAIN) != LV_BLEND_MODE_NORMAL) {
    return PresentBlock::NotOpaque;
  }
  for (const lv_obj_t* o = image; o != nullptr; o = lv_obj_get_parent(o)) {
    if (layered(o)) return PresentBlock::NotOpaque;
  }
  if (lv_image_get_scale_x(image) != LV_SCALE_NONE ||
      lv_image_get_scale_y(image) != LV_SCALE_NONE || lv_image_get_rotation(image) != 0 ||
      lv_image_get_offset_x(image) != 0 || lv_image_get_offset_y(image) != 0) {
    return PresentBlock::Transformed;
  }
  for (const lv_obj_t* o = image; o != nullptr; o = lv_obj_get_parent(o)) {
    if (transformed_style(o)) return PresentBlock::Transformed;
  }

  if (lv_obj_get_child_count(image) != 0) return PresentBlock::HasChildren;

  lv_area_t area;
  lv_obj_get_coords(image, &area);
  lv_area_t content;
  lv_obj_get_content_coords(image, &content);
  if (lv_area_get_width(&area) != static_cast<int32_t>(dsc.header.w) ||
      lv_area_get_height(&area) != static_cast<int32_t>(dsc.header.h) || content.x1 != area.x1 ||
      content.y1 != area.y1 || content.x2 != area.x2 || content.y2 != area.y2 ||
      lv_obj_get_style_border_width(image, LV_PART_MAIN) != 0) {
    return PresentBlock::SizeMismatch;
  }

  const lv_area_t screen_area{0, 0, lv_display_get_horizontal_resolution(disp) - 1,
                              lv_display_get_vertical_resolution(disp) - 1};
  if (!inside(area, screen_area)) return PresentBlock::Clipped;
  for (const lv_obj_t* p = lv_obj_get_parent(image); p != nullptr; p = lv_obj_get_parent(p)) {
    // A rounded parent that clips its corners masks children inside its bounding box too.
    if (lv_obj_get_style_clip_corner(p, LV_PART_MAIN) &&
        lv_obj_get_style_radius(p, LV_PART_MAIN) > 0) {
      return PresentBlock::Clipped;
    }
    if (lv_obj_is_overflow_visible(p)) continue;
    lv_area_t pa;
    lv_obj_get_coords(p, &pa);
    if (!inside(area, pa)) return PresentBlock::Clipped;
  }
  CoverWalk walk{image, area};
  walk_over(walk, screen, disp);
  if (walk.covered) return PresentBlock::Covered;
  return PresentBlock::Ok;
}

namespace {

// Whether `a` is drawn after `b` (an object draws, then its children in order). False when
// either is an ancestor of the other, or they are on different trees.
bool drawn_after(const lv_obj_t* a, const lv_obj_t* b) {
  // The child of the common ancestor on each one's branch.
  for (const lv_obj_t* pa = a; pa != nullptr; pa = lv_obj_get_parent(pa)) {
    for (const lv_obj_t* pb = b; pb != nullptr; pb = lv_obj_get_parent(pb)) {
      const lv_obj_t* parent = lv_obj_get_parent(pa);
      if (pa == pb) return false;  // one is the other's ancestor (or itself)
      if (parent == nullptr || parent != lv_obj_get_parent(pb)) continue;
      return lv_obj_get_index(pa) > lv_obj_get_index(pb);
    }
  }
  return false;
}

}  // namespace

namespace {

// `r` less `b`: up to four rectangles.
std::size_t subtract_area(const lv_area_t& r, const lv_area_t& b, lv_area_t* out) {
  if (!overlaps(r, b)) {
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

}  // namespace

bool visible_rects(lv_obj_t* image, VisibleRects* out) {
  if (image == nullptr || out == nullptr) return false;
  *out = VisibleRects{};
  lv_obj_t* screen = lv_obj_get_screen(image);
  lv_display_t* disp = lv_obj_get_display(image);
  if (screen == nullptr || disp == nullptr) return false;
  lv_obj_update_layout(image);
  lv_area_t area;
  lv_obj_get_coords(image, &area);
  constexpr std::size_t kCap = 8;
  lv_obj_t* found[kCap];
  CoverWalk all{image, area};
  all.found = found;
  all.cap = kCap;
  walk_over(all, screen, disp);
  if (all.refused) return false;
  // What is left of the image once every opaque part of what lies over it is taken away. An
  // object's opaque part is its area, or for a rounded one the two bands its corners leave (the
  // corners themselves blend with what is under them); each is taken only if LVGL's own test
  // says it covers there and it is drawn after the image.
  constexpr std::size_t kMaxRects = 16;
  lv_area_t rects[kMaxRects], next[kMaxRects], piece[4];
  std::size_t n = 1;
  rects[0] = area;
  for (std::size_t f = 0; f < all.n_found; ++f) {
    lv_area_t c;
    lv_obj_get_coords(found[f], &c);
    const std::int32_t half = std::min(lv_area_get_width(&c), lv_area_get_height(&c)) / 2;
    const std::int32_t r = std::min(lv_obj_get_style_radius(found[f], LV_PART_MAIN), half);
    lv_area_t cores[2];
    std::size_t ncores = 0;
    if (r <= 0) {
      cores[ncores++] = c;
    } else {
      cores[ncores++] = lv_area_t{c.x1, c.y1 + r, c.x2, c.y2 - r};
      cores[ncores++] = lv_area_t{c.x1 + r, c.y1, c.x2 - r, c.y2};
    }
    for (std::size_t k = 0; k < ncores; ++k) {
      const lv_area_t hid{std::max(area.x1, cores[k].x1), std::max(area.y1, cores[k].y1),
                          std::min(area.x2, cores[k].x2), std::min(area.y2, cores[k].y2)};
      if (hid.x1 > hid.x2 || hid.y1 > hid.y2) continue;
      const lv_obj_t* top = lv_refr_get_top_obj(&hid, screen);
      if (top == nullptr || !drawn_after(top, image)) continue;
      std::size_t m = 0;
      for (std::size_t i = 0; i < n; ++i) {
        const std::size_t parts = subtract_area(rects[i], hid, piece);
        if (m + parts > kMaxRects) return false;
        for (std::size_t q = 0; q < parts; ++q) next[m++] = piece[q];
      }
      std::copy(next, next + m, rects);
      n = m;
    }
  }
  // Each rectangle left either shows the image alone (pushed) or has something drawn over it
  // that is not opaque there (a rounded corner, a label's text, an object's extra draw margin):
  // LVGL must draw that part. A rectangle is split along each such object's drawn area (its
  // area grown by its extra draw size), so only what it can reach is LVGL's.
  lv_area_t push[kMaxRects], rep[kMaxRects];
  std::size_t npush = 0, nrep = 0;
  for (std::size_t i = 0; i < n; ++i) {
    lv_obj_t* over[kCap];
    CoverWalk w{image, rects[i]};
    w.found = over;
    w.cap = kCap;
    walk_over(w, screen, disp);
    if (w.refused) return false;
    lv_area_t pend[kMaxRects];
    std::size_t np = 1;
    pend[0] = rects[i];
    for (std::size_t f = 0; f < w.n_found; ++f) {
      lv_area_t g;
      lv_obj_get_coords(over[f], &g);
      const std::int32_t ext = lv_obj_get_ext_draw_size(over[f]);
      g.x1 -= ext;
      g.y1 -= ext;
      g.x2 += ext;
      g.y2 += ext;
      std::size_t m = 0;
      for (std::size_t q = 0; q < np; ++q) {
        if (!overlaps(pend[q], g)) {
          next[m++] = pend[q];
          continue;
        }
        if (nrep == kMaxRects) return false;
        rep[nrep++] = lv_area_t{std::max(pend[q].x1, g.x1), std::max(pend[q].y1, g.y1),
                                std::min(pend[q].x2, g.x2), std::min(pend[q].y2, g.y2)};
        const std::size_t parts = subtract_area(pend[q], g, piece);
        if (m + parts > kMaxRects) return false;
        for (std::size_t k = 0; k < parts; ++k) next[m++] = piece[k];
      }
      std::copy(next, next + m, pend);
      np = m;
    }
    for (std::size_t q = 0; q < np; ++q) {
      if (npush == kMaxRects) return false;
      push[npush++] = pend[q];
    }
  }
  // Neighbours that share a whole edge become one rectangle.
  auto merge = [](lv_area_t* r, std::size_t& count) {
    for (bool again = true; again;) {
      again = false;
      for (std::size_t a = 0; a < count && !again; ++a) {
        for (std::size_t b = a + 1; b < count && !again; ++b) {
          lv_area_t& x = r[a];
          const lv_area_t& y = r[b];
          const bool stack = x.x1 == y.x1 && x.x2 == y.x2 && (x.y2 + 1 == y.y1 || y.y2 + 1 == x.y1);
          const bool side = x.y1 == y.y1 && x.y2 == y.y2 && (x.x2 + 1 == y.x1 || y.x2 + 1 == x.x1);
          if (!stack && !side) continue;
          x = lv_area_t{std::min(x.x1, y.x1), std::min(x.y1, y.y1), std::max(x.x2, y.x2),
                        std::max(x.y2, y.y2)};
          r[b] = r[--count];
          again = true;
        }
      }
    }
  };
  merge(push, npush);
  merge(rep, nrep);
  if (npush > VisibleRects::kMax || nrep > VisibleRects::kMax) return false;
  std::copy(push, push + npush, out->push);
  std::copy(rep, rep + nrep, out->repaint);
  out->npush = npush;
  out->nrepaint = nrep;
  return true;
}

bool covered_whole(lv_obj_t* image) {
  VisibleRects v;
  return visible_rects(image, &v) && v.npush == 0 && v.nrepaint == 0;
}

TileShown show_tile_frame(lv_obj_t* image, lv_image_dsc_t& dsc, const std::uint16_t* frame,
                          Presenter& presenter, PresentBlock* why, ShowTiming* timing) {
  auto now = [timing]() -> std::uint32_t {
    return timing != nullptr && timing->micros != nullptr ? timing->micros() : 0U;
  };
  // The image cache is off in these builds (components/hearthmap/README.md), so pointing the
  // descriptor at new pixels is all LVGL needs to draw them on its next repaint.
  dsc.data = reinterpret_cast<const std::uint8_t*>(frame);
  const std::uint32_t t0 = now();
  const PresentBlock verdict = present_check(image, dsc);
  if (timing != nullptr) {
    ++timing->checks;
    timing->check_us += now() - t0;
  }
  if (why != nullptr) *why = verdict;
  if (verdict == PresentBlock::Ok) {
    lv_area_t a;
    lv_obj_get_coords(image, &a);
    // A tile's piece reads its rows out of the whole tile's frame: the stride is the tile's.
    const View565 tile{frame, static_cast<int>(dsc.header.w), static_cast<int>(dsc.header.h),
                       static_cast<int>(dsc.header.stride / 2U)};
    const std::uint32_t t1 = now();
    const bool shown = presenter.present(a.x1, a.y1, tile);
    if (timing != nullptr) {
      timing->present_us += now() - t1;
      if (shown)
        timing->presented_px +=
            static_cast<std::uint64_t>(tile.w) * static_cast<std::uint64_t>(tile.h);
    }
    if (shown) return TileShown::Presented;
  }
  if (image != nullptr) lv_obj_invalidate(image);
  return TileShown::Invalidated;
}

}  // namespace hearthmap::ui
