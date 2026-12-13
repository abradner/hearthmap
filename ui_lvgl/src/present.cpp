#include "hearthmap/ui/present.h"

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

// Whether `o`'s `part` puts pixels on the screen (a background, border, outline, shadow or
// background image): LV_PART_MAIN for the layer objects, which are transparent only by default,
// and LV_PART_SCROLLBAR for a scrollable container.
bool draws_itself(const lv_obj_t* o, lv_part_t part = LV_PART_MAIN) {
  return lv_obj_get_style_bg_opa(o, part) > LV_OPA_TRANSP ||
         lv_obj_get_style_bg_image_src(o, part) != nullptr ||
         (lv_obj_get_style_border_width(o, part) > 0 &&
          lv_obj_get_style_border_opa(o, part) > LV_OPA_TRANSP) ||
         (lv_obj_get_style_outline_width(o, part) > 0 &&
          lv_obj_get_style_outline_opa(o, part) > LV_OPA_TRANSP) ||
         (lv_obj_get_style_shadow_width(o, part) > 0 &&
          lv_obj_get_style_shadow_opa(o, part) > LV_OPA_TRANSP);
}

// Whether `o` can draw a scrollbar: LVGL draws it in the base class's post-draw, after the
// object's children, from the LV_PART_SCROLLBAR styles, whenever the object is scrollable and
// its scrollbar mode is not OFF (whether it overflows right now is not asked: that can change
// without anything over the tile moving).
bool may_draw_scrollbar(lv_obj_t* o) {
  return lv_obj_is_scrollable(o) && lv_obj_get_scrollbar_mode(o) != LV_SCROLLBAR_MODE_OFF &&
         draws_itself(o, LV_PART_SCROLLBAR);
}

// A plain container that puts no pixels of its own on the screen: the base class (which draws
// only its style), no style part that draws, no scrollbar it could draw, and no event callback
// that could draw. Its children
// are what count (the Screen's `base`, the container of the top bar, map and HUD, draws nothing).
bool draws_nothing(lv_obj_t* o) {
  if (lv_obj_get_class(o) != &lv_obj_class || draws_itself(o) || may_draw_scrollbar(o)) {
    return false;
  }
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

  void visit(lv_obj_t* o, bool check_self) {
    if (covered || lv_obj_is_hidden(o)) return;
    if (o == tile) {
      after = true;
      return;  // its own children are refused separately (HasChildren)
    }
    // A transformed object's untransformed area says nothing about where it draws: refuse.
    if (after && transformed_style(o)) {
      covered = true;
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
        return;
      }
    }
    const uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n && !covered; ++i) {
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

bool reaches_into(lv_obj_t* root, const lv_area_t& area) {
  if (root == nullptr) return false;
  lv_obj_update_layout(root);
  // The cover walk with every object counting as drawn after the tile: the root and everything
  // under it that is shown and draws (a plain container counts by its children only), at its
  // area grown by its extra draw size, or anything transformed.
  CoverWalk walk{nullptr, area};
  walk.after = true;
  walk.visit(root, true);
  return walk.covered;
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
