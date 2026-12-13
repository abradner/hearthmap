// Internal: the detail's history graphs as opaque RGB565 pixels (D-081).
//
// Drawn by plain integer code into a buffer from the memory port, once when the detail opens
// and again only when the graph changes (a bucket completes, a seed lands, a day passes): LVGL
// then copies an opaque image, the cheapest thing it draws (D-053's cost model), instead of
// drawing lines, markers and a translucent band itself on every repaint of the panel. Nothing
// animates. Text (the title, low and high, the time axis) is LVGL labels around the image.
#pragma once

#include <cstdint>

#include "hearthmap/history.h"

namespace hearthmap::ui::detail {

/// The plot inside an image: columns kGraphMargin .. width - kGraphMargin - 1, so the
/// newest-value marker at the last column is not cut off. The images' sizes and places come
/// from the detail's layout (detail_layout.h), each a multiple of theme::kTileAlign at an
/// aligned display position, so LVGL's 8 px rounding of a repaint never pokes past them (D-053).
inline constexpr int kGraphMargin = 8;

/// The pixel column (from the image's left edge) that view column `c` of `columns` is drawn at,
/// in an image `width` wide. With as many columns as the plot has pixels, column c is pixel
/// kGraphMargin + c. With fewer (a wide plot over a week's 336 buckets, D-083) the columns are
/// spread evenly from the plot's first pixel to its last, and render_graph() joins them with
/// straight segments, so the line has no stairs.
int graph_column_x(int c, int columns, int width);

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
/// - a faint vertical line (theme::current().track) at each day tick;
/// - the band's rows, where they fall inside the scale: theme::current().ok at
/// theme::current().happy_range_opa over
///   the card, its top and bottom edge rows (where inside) at theme::kBandEdgeOpa, so dry and
///   wet edges read;
/// - a tick (theme::current().text_muted, 6 rows) at the bottom of each day tick;
/// - the line in theme::current().text_primary, `line_px` rows thick, each column joined to the one
/// before
///   it unless that one is a gap (kSparkGap columns draw no line, so gaps stay gaps);
/// - with markers, a dot (radius 3, theme::current().text_secondary) on the low and the high
/// sample;
/// - the newest sample as a dot of `latest_radius` in theme::current().text_primary inside a
/// card-coloured
///   ring two pixels wide.
/// Column c of the view is at graph_column_x(c, columns, width); between two columns the line
/// runs straight from one's row to the next's, one pixel column at a time.
void render_graph(const HistoryView& view, std::uint16_t* px, int width, int height,
                  const GraphStyle& style);

}  // namespace hearthmap::ui::detail
