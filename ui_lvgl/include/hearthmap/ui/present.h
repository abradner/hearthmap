// present.h — showing the next frame of a small animated tile without an LVGL refresh.
//
// On the panel an LVGL refresh of one small area costs about 0.66 ms before a pixel is drawn
// (0.49 ms of LVGL's per-area work, 0.17 ms of flush set-up); rotating a 64 x 64 tile on the CPU
// and handing it to the display costs 0.17 ms in all (tools/bench/README.md, "Tiles"). A
// Presenter does the latter. It is only correct when the panel's pixels for the tile can come
// from the tile alone, so show_tile_frame() checks that first and otherwise falls back to an
// ordinary invalidation (docs/decisions.md D-058). The host and any target without a presenter
// use NoPresenter: always the fallback, so nothing changes but speed.
#pragma once

#include <cstdint>

#include "hearthmap/ui/blitter.h"
#include "hearthmap/ui/presenter.h"
#include "lvgl.h"

namespace hearthmap::ui {

/// Why a tile cannot be presented (Ok when it can).
enum class PresentBlock : std::uint8_t {
  Ok,
  NotImage,           ///< null, not an lv_image, or its source is not `dsc`
  NotRgb565,          ///< the descriptor is not RGB565 with a stride of at least w * 2
  Refreshing,         ///< called from inside an LVGL refresh
  NotOnActiveScreen,  ///< not the active screen, or a screen-load animation is running
  Hidden,             ///< it or an ancestor is hidden
  NotOpaque,          ///< opacity, image opacity or recolour short of full, or layered
                      ///< opacity, a blend mode or a mask along its ancestry
  Transformed,        ///< scaled, rotated, or offset by an image or style transform
  SizeMismatch,       ///< the object's area is not exactly the image (padding, border, size)
  Clipped,            ///< part of it is outside an ancestor or the display, or an
                      ///< ancestor clips rounded corners
  HasChildren,        ///< something is drawn inside it
  Covered,            ///< an object drawn after it (including the top and system layers)
                      ///< reaches into its area, with that object's extra draw size, or is
                      ///< transformed
};

/// The LVGL-side conditions for presenting `image`, whose source must be `dsc`. Updates the
/// layout first so coordinates are current. Limits: an ancestor's post-draw parts (scrollbars,
/// outlines drawn after children) are not checked; the UI's tile parents draw none.
PresentBlock present_check(lv_obj_t* image, const lv_image_dsc_t& dsc);

/// `image` (on the active screen, layout current) lies wholly under one object drawn after it
/// that covers its whole area opaquely, by LVGL's own test (lv_refr_get_top_obj(): inside the
/// object, not hidden, not layered or translucent, and its LV_EVENT_COVER_CHECK says it covers).
/// Then nothing of the image is visible: a frame of it need not be drawn at all. Meant for an
/// image present_check() found Covered; false whenever in doubt.
bool covered_whole(lv_obj_t* image);

/// For an image present_check() found Covered: when one object drawn after it hides a band
/// across the whole image at one edge (by the same test as covered_whole()), and nothing drawn
/// after it reaches into the rest, writes the rest (display px) to `out`. That rectangle can be
/// pushed as it is: what lies outside it does not show. False otherwise (up to eight objects
/// reaching into the image are tried; a transformed one refuses).
bool visible_part(lv_obj_t* image, lv_area_t* out);

enum class TileShown : std::uint8_t { Presented, Invalidated };

/// Where show_tile_frame()'s time went, for an embedder's perf log: added to, never reset.
/// Without a clock nothing is timed (the counts still are).
struct ShowTiming {
  std::uint32_t (*micros)() = nullptr;  ///< a microsecond clock; nullptr: no times
  std::uint32_t checks = 0;             ///< present_check() calls
  std::uint64_t check_us = 0;           ///< in present_check()
  std::uint64_t present_us = 0;         ///< in Presenter::present(), whether it accepted or not
  std::uint64_t presented_px = 0;       ///< pixels of the frames the presenter accepted
};

/// Shows the next frame of an animated opaque tile. `image` is an lv_image whose source is
/// `dsc`, which the caller owns for the image's lifetime with a fixed header (RGB565, w, h, and
/// a stride of at least w * 2: a piece of a larger frame reads its rows at that frame's stride,
/// D-070). Points `dsc.data` at `frame` (h rows of w pixels at that stride) without invalidating,
/// then presents the frame when present_check() is Ok and the presenter succeeds; otherwise
/// invalidates the image so LVGL's next refresh draws it. Either way any later LVGL repaint of
/// that area draws `frame` too, so a stale frame never returns. Call from LVGL's thread (the main
/// loop), outside LVGL callbacks. `why`, when given, receives present_check()'s verdict;
/// `timing`, when given, is added to.
TileShown show_tile_frame(lv_obj_t* image, lv_image_dsc_t& dsc, const std::uint16_t* frame,
                          Presenter& presenter, PresentBlock* why = nullptr,
                          ShowTiming* timing = nullptr);

}  // namespace hearthmap::ui
