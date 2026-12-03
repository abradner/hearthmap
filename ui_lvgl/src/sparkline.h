// Internal: the overlay's history graphs as opaque RGB565 pixels (D-081).
//
// Drawn by plain integer code into a buffer from the memory port, once when the overlay opens
// and again only when the graph changes (a bucket completes, a seed lands, a day passes): LVGL
// then copies an opaque image, the cheapest thing it draws (D-053's cost model), instead of
// drawing lines, markers and a translucent band itself on every repaint of the card. Nothing
// animates. Text (the title, low and high, the time axis) is LVGL labels around the image.
#pragma once

#include <cstdint>

#include "hearthmap/history.h"

namespace hearthmap::ui::detail {

/// The images' width, and the plot inside it: columns kGraphMargin .. kGraphMargin +
/// kGraphColumns - 1, so the newest-value marker at the last column is not cut off. Every size
/// is a multiple of theme::kTileAlign, and the Screen places the images at aligned display
/// positions, so LVGL's 8 px rounding of a repaint never pokes past them (D-053).
inline constexpr int kGraphWidth = 536;
inline constexpr int kGraphMargin = 8;
inline constexpr int kGraphColumns = kGraphWidth - 2 * kGraphMargin;  // 520
/// The image's gap to the card's right edge; the card's left side holds the scale labels.
inline constexpr int kGraphRightGap = 34;
/// The main graph's tallest (a plant's, or a climate pin's with up to three stats), and the
/// second graph's height.
inline constexpr int kGraphMaxHeight = 192;
inline constexpr int kGraphSmallHeight = 56;

/// How one graph is drawn.
struct GraphStyle {
  int line_px = 3;      ///< line thickness, at least 2
  bool markers = true;  ///< low and high marked with dots (the main graph)
  int latest_radius = 5;
};

/// Row of `value` in a plot `height` rows tall spanning scale_min (bottom row) .. scale_max
/// (top row), rounded to the nearest row and clamped to the plot. A degenerate scale puts every
/// value in the middle row.
int sparkline_row(int value, int scale_min, int scale_max, int height);

/// Writes `view` into `px` (`width` x `height`, tightly packed, every pixel written). In order:
/// - the card colour;
/// - a faint vertical line (theme::kTrack) at each day tick;
/// - the band's rows, where they fall inside the scale: theme::kOk at theme::kHappyRangeOpa over
///   the card, its top and bottom edge rows (where inside) at theme::kBandEdgeOpa, so dry and
///   wet edges read;
/// - a tick (theme::kTextMuted, 6 rows) at the bottom of each day tick;
/// - the line in theme::kTextPrimary, `line_px` rows thick, each column joined to the one before
///   it unless that one is a gap (kSparkGap columns draw no line, so gaps stay gaps);
/// - with markers, a dot (radius 3, theme::kTextSecondary) on the low and the high sample;
/// - the newest sample as a dot of `latest_radius` in theme::kTextPrimary inside a card-coloured
///   ring two pixels wide.
/// Column c of the view is pixel column kGraphMargin + c; columns past the view draw no line.
void render_graph(const HistoryView& view, std::uint16_t* px, int width, int height,
                  const GraphStyle& style);

}  // namespace hearthmap::ui::detail
