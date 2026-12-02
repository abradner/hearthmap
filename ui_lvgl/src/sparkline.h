// Internal: the overlay's sparkline as opaque RGB565 pixels (D-081).
//
// Drawn by plain integer code into a buffer from the memory port, once when the overlay opens
// and again only when the series changes (a bucket completes, a seed lands): LVGL then copies an
// opaque image, the cheapest thing it draws (D-053's cost model), instead of drawing lines and
// a translucent band itself on every repaint of the card.
#pragma once

#include <cstdint>

#include "hearthmap/history.h"

namespace hearthmap::ui::detail {

/// The image's size. Both are multiples of theme::kTileAlign, and the Screen places the image at
/// an aligned display position, so LVGL's 8 px rounding of a repaint never pokes past it (D-053).
/// 584 px fits the card's inner width (596) after aligning its left edge; 72 rows fit above the
/// section's baseline.
inline constexpr int kSparklineWidth = 584;
inline constexpr int kSparklineHeight = 72;

/// Row of `permille` in a plot `height` rows tall spanning scale_min (bottom row) .. scale_max
/// (top row), rounded to the nearest row and clamped to the plot. A degenerate scale puts every
/// value in the middle row.
int sparkline_row(int permille, int scale_min, int scale_max, int height);

/// Writes `view` into `px` (`width` x `height`, tightly packed, every pixel written): the card
/// colour, the band rows (theme::kOk at theme::kHappyRangeOpa over the card) where `view.band`
/// is set, and the line in theme::kTextPrimary, two rows thick, each column joined to the one
/// before it unless that one is a gap (kSparkGap columns draw no line). Columns beyond
/// view.columns.size() draw no line.
void render_sparkline(const HistoryView& view, std::uint16_t* px, int width, int height);

}  // namespace hearthmap::ui::detail
