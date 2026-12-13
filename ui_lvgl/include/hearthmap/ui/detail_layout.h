// detail_layout.h — where every part of the selected pin's detail panel goes (D-083).
//
// One content builder (the Screen's detail panel) is laid out for the rectangle its placement
// gives it. This file is that layout, as plain numbers: a pure function of the placement, the
// canvas size and what the pin shows, with no LVGL in it, so it can be tested at any size
// directly (down to a 480 x 480 canvas, which is not yet a valid config). The Screen applies it
// to its widgets; nothing else decides a position in the panel.
//
// Three forms, from the approved mock-ups (issue 49):
// - Sidebar: a 344 px card in the HUD column's 360 px slot (kDetailSidebarWidth, config.h),
//   below the top bar. A back pill on top, one reading per row, the graphs full width under them.
// - Wide takeover (a canvas at least kDetailWideMinWidth wide and kDetailWideMinHeight tall):
//   the whole canvas; the facts in a 360 px column on the left, the graphs on the right with
//   their scale in a gutter, a round close control top right.
// - Compact takeover (anything smaller, or portrait): the whole canvas in one column; the
//   readings three to a row, the graphs full width under them.
#pragma once

#include <cstdint>

#include "hearthmap/config.h"

namespace hearthmap::ui {

/// A rectangle in the panel's own coordinates (its card's top-left is 0, 0), except
/// DetailLayout::card, which is in canvas coordinates. w or h 0: not shown.
struct DetailBox {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  bool shown() const { return w > 0 && h > 0; }
  int right() const { return x + w; }
  int bottom() const { return y + h; }
};

/// What the selected pin shows, which decides the panel's rows.
struct DetailShape {
  bool pot = false;     ///< a plant or soil pin: the moisture block
  int stats = 0;        ///< reading rows, 0..6
  bool second = false;  ///< a second, smaller graph (a climate pin keeping both series)
  /// With the plateau soil rule (D-086), a pot's moisture block gets a line under its legend:
  /// the live reading beside last night's when they differ, and a watering today.
  bool soil_note = false;
  /// The feedback button (D-086), offered by the embedder for pots.
  bool feedback = false;
  bool operator==(const DetailShape& o) const {
    return pot == o.pot && stats == o.stats && second == o.second && soil_note == o.soil_note &&
           feedback == o.feedback;
  }
  bool operator!=(const DetailShape& o) const { return !(*this == o); }
};

enum class DetailForm : std::uint8_t { Sidebar, Wide, Compact };

/// The takeover is laid out in two columns from this canvas size up.
inline constexpr int kDetailWideMinWidth = 960;
inline constexpr int kDetailWideMinHeight = 560;
/// Text lines in the panel: every label is at least the 20 px font (fonts.h's floor).
inline constexpr int kDetailLineH = 24;
/// The moisture block: label and verdict, the bar, then "dry / happy N to M% / wet".
inline constexpr int kDetailThirstH = 82;
inline constexpr int kDetailThirstBarY = 34;
inline constexpr int kDetailThirstBarH = 18;
inline constexpr int kDetailThirstLegendY = 58;
/// The soil rule's note (DetailShape::soil_note), a line under the legend: the block grows by
/// kDetailThirstNoteH.
inline constexpr int kDetailThirstNoteY = kDetailThirstH + 2;
inline constexpr int kDetailThirstNoteH = kDetailLineH + 2;
/// The feedback button's height (a finger's target, as the back pill's) and its widths.
inline constexpr int kDetailFeedbackH = 48;
inline constexpr int kDetailFeedbackW = 148;
inline constexpr int kDetailFeedbackWideW = 160;
/// The time axis under the main graph (its labels' line and the gap above it).
inline constexpr int kDetailAxisH = 28;
/// The shortest a graph image is ever made.
inline constexpr int kDetailMinGraphH = 48;
/// The most graph columns asked of core: a week of 30-minute buckets (history.h). A wider plot
/// spreads them (sparkline.h, graph_column_x()) rather than repeating buckets into stairs.
inline constexpr int kDetailMaxGraphColumns = 336;

struct DetailLayout {
  DetailForm form = DetailForm::Sidebar;
  DetailBox card;   ///< canvas coordinates: the panel's opaque card
  DetailBox close;  ///< the back pill (sidebar) or the round close control (takeover)
  /// The feedback button (DetailShape::feedback): beside the back pill in the sidebar (the
  /// pill gives up the width), left of the close control in a takeover (the title, and in the
  /// compact form the room line, give it up). Not shown without shape.feedback.
  DetailBox feedback;
  DetailBox disc;  ///< the photo disc (a plain sensor's dot face), square
  DetailBox title;
  /// The sidebar gives the room and the seen time a line each; the takeovers put both on `room`
  /// ("Kitchen   seen 5 min ago"), and `seen` is not shown.
  DetailBox room;
  DetailBox seen;
  int title_px = 30;     ///< the title's font size
  DetailBox thirst;      ///< the moisture block; not shown unless shape.pot (taller by
                         ///< kDetailThirstNoteH with shape.soil_note)
  DetailBox stats;       ///< every reading row
  int stat_columns = 1;  ///< 1: label left, value right on each row; 3: label over value
  int stat_row_h = 30;
  DetailBox divider;  ///< a 1 px rule above the graphs (sidebar only)
  // The main graph: title, low and high (`range`: its own line in the sidebar, right-aligned on
  // the title's line otherwise), the image, and its time axis line.
  DetailBox a_title;
  DetailBox a_range;
  DetailBox a_image;
  int a_axis_y = 0;
  /// The scale's top and bottom values: over the plot's left edge (true), or right-aligned in a
  /// gutter left of the image ending at `scale_right` (false).
  bool scale_inside = true;
  int scale_right = 0;
  // The second graph: title and range on one line, then the image. Not shown unless
  // shape.second. Scale values only where they sit in a gutter (b_scale).
  DetailBox b_title;
  DetailBox b_range;
  DetailBox b_image;
  bool b_scale = false;
  /// Columns to ask core for (HistorySource::columns): the plot's width, at most
  /// kDetailMaxGraphColumns. Both images are the same width in every form.
  int columns = 0;
};

/// The panel's layout for `placement` on a canvas_w x canvas_h canvas showing `shape`. On a
/// canvas the placement is laid out for (the sidebar: canvas_h >= kDetailSidebarMinHeight, which
/// core's sidebar_fits() enforces; the takeovers: 480 x 480 up), every
/// box lies inside the card, rows do not overlap, and each graph image is a multiple of 8 px
/// tall and wide at a multiple of 8 px in the card (whose canvas position is a multiple of 8
/// too), at least kDetailMinGraphH tall. Sizes below a 480 x 480 canvas are not laid out for.
DetailLayout layout_detail(DetailPlacement placement, int canvas_w, int canvas_h,
                           const DetailShape& shape);

}  // namespace hearthmap::ui
