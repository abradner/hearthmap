#include "sparkline.h"

#include <algorithm>
#include <cstddef>

#include "hearthmap/colour_scale.h"
#include "hearthmap/ui/theme.h"

namespace hearthmap::ui::detail {

namespace {

Rgb888 rgb888(std::uint32_t c) {
  return Rgb888{static_cast<std::uint8_t>(c >> 16U), static_cast<std::uint8_t>(c >> 8U),
                static_cast<std::uint8_t>(c)};
}

// `fg` at `alpha` over `bg`, per channel, rounded: precomputed so the image stays opaque.
Rgb565 over(std::uint32_t fg, std::uint32_t bg, int alpha) {
  const Rgb888 f = rgb888(fg);
  const Rgb888 b = rgb888(bg);
  auto mix = [alpha](std::uint8_t x, std::uint8_t y) {
    return static_cast<std::uint8_t>((x * alpha + y * (255 - alpha) + 127) / 255);
  };
  return to_rgb565(Rgb888{mix(f.r, b.r), mix(f.g, b.g), mix(f.b, b.b)});
}

struct Canvas {
  std::uint16_t* px;
  int w;
  int h;
  void set(int x, int y, Rgb565 c) const {
    if (x >= 0 && x < w && y >= 0 && y < h) px[static_cast<std::ptrdiff_t>(y) * w + x] = c;
  }
  // A filled disc of radius r (r <= 0: nothing); with `inner`, only the ring outside it.
  void disc(int cx, int cy, int r, Rgb565 c, int inner = -1) const {
    for (int dy = -r; dy <= r; ++dy) {
      for (int dx = -r; dx <= r; ++dx) {
        const int d2 = dx * dx + dy * dy;
        if (d2 <= r * r && d2 > inner * inner) set(cx + dx, cy + dy, c);
      }
    }
  }
};

}  // namespace

int sparkline_row(int value, int scale_min, int scale_max, int height) {
  const int bottom = height - 1;
  const int span = scale_max - scale_min;
  if (span <= 0 || bottom <= 0) return bottom / 2;
  const int v = std::min(scale_max, std::max(scale_min, value));
  return ((scale_max - v) * bottom + span / 2) / span;
}

int graph_column_x(int c, int columns, int width) {
  const int plot = width - 2 * kGraphMargin;
  if (columns <= 1 || columns >= plot) return kGraphMargin + c;
  return kGraphMargin + (c * (plot - 1) + (columns - 1) / 2) / (columns - 1);
}

void render_graph(const HistoryView& view, std::uint16_t* px, int width, int height,
                  const GraphStyle& style) {
  if (px == nullptr || width <= 0 || height <= 0) return;
  const Rgb565 card = to_rgb565(rgb888(theme::current().card));
  const Rgb565 band =
      over(theme::current().ok, theme::current().card, theme::current().happy_range_opa);
  const Rgb565 edge = over(theme::current().ok, theme::current().card, theme::kBandEdgeOpa);
  const Rgb565 grid = to_rgb565(rgb888(theme::current().track));
  const Rgb565 tick = to_rgb565(rgb888(theme::current().text_muted));
  const Rgb565 line = to_rgb565(rgb888(theme::current().text_primary));
  const Rgb565 marker = to_rgb565(rgb888(theme::current().text_secondary));
  const int lo = view.scale_min;
  const int hi = view.scale_max;
  const Canvas cv{px, width, height};
  const int n = static_cast<int>(view.columns.size());
  auto col_x = [n, width](int c) { return graph_column_x(c, n, width); };
  const int x0 = kGraphMargin;
  const int plot_end = n > 0 ? std::min(width, col_x(n - 1) + 1) : x0;
  const int band_x_end = std::max(plot_end, std::min(width, width - kGraphMargin));

  // Background, then the band's rows (clipped to the scale), whole rows at a time.
  int band_top = height;  // no band: an empty row range
  int band_bottom = -1;
  bool top_edge = false;
  bool bottom_edge = false;
  if (view.band && view.band->first <= hi && view.band->second >= lo) {
    band_top = sparkline_row(view.band->second, lo, hi, height);
    band_bottom = sparkline_row(view.band->first, lo, hi, height);
    top_edge = view.band->second <= hi;
    bottom_edge = view.band->first >= lo;
  }
  for (int y = 0; y < height; ++y) {
    std::uint16_t* row = px + static_cast<std::ptrdiff_t>(y) * width;
    std::fill(row, row + width, card);
    if (y < band_top || y > band_bottom) continue;
    const bool is_edge = (y == band_top && top_edge) || (y == band_bottom && bottom_edge);
    std::fill(row + x0, row + band_x_end, is_edge ? edge : band);
  }
  // Day boundaries: a faint line up the plot and a tick at its foot.
  const int tick_rows = std::min(6, height);
  for (std::size_t k = 0; k < view.day_ticks && k < view.day_tick_columns.size(); ++k) {
    const int x = col_x(view.day_tick_columns[k]);
    for (int y = 0; y < height; ++y) cv.set(x, y, y >= height - tick_rows ? tick : grid);
  }
  // The line, line_px rows thick: each pixel column from its row to the previous pixel column's
  // (joined). Between two view columns spread over several pixel columns the rows run straight
  // from one value's row to the next's; a gap column breaks the line.
  const int thick = std::max(2, style.line_px);
  auto draw_column = [&](int x, int y, int prev) {
    const int top = prev < 0 ? y : std::min(y, prev);
    const int bottom = std::min(height - 1, (prev < 0 ? y : std::max(y, prev)) + thick - 1);
    for (int r = top; r <= bottom; ++r) cv.set(x, r, line);
  };
  int prev_x = -1;  // pixel column of the previous view column, -1 after a gap
  int prev = -1;    // its row
  for (int c = 0; c < n; ++c) {
    const std::int16_t v = view.columns[static_cast<std::size_t>(c)];
    if (v == kSparkGap) {
      prev = -1;
      prev_x = -1;
      continue;
    }
    const int x = col_x(c);
    const int y = sparkline_row(v, lo, hi, height);
    if (prev < 0 || x <= prev_x + 1) {
      draw_column(x, y, prev);
    } else {
      // Straight from (prev_x, prev) to (x, y): each pixel column's row, rounded, joined to the
      // one before it.
      int last = prev;
      const int span = x - prev_x;
      for (int xx = prev_x + 1; xx <= x; ++xx) {
        const int k = xx - prev_x;
        const int num = (y - prev) * k;
        const int yy = prev + (num >= 0 ? (num + span / 2) / span : -((-num + span / 2) / span));
        draw_column(xx, yy, last);
        last = yy;
      }
    }
    prev = y;
    prev_x = x;
  }
  if (!view.available) return;
  const int mid = (thick - 1) / 2;  // the dots sit on the line's centre
  if (style.markers) {
    cv.disc(col_x(view.low_column), sparkline_row(view.low, lo, hi, height) + mid, 3, marker);
    cv.disc(col_x(view.high_column), sparkline_row(view.high, lo, hi, height) + mid, 3, marker);
  }
  if (style.latest_radius > 0) {
    const int x = col_x(view.latest_column);
    const int y = sparkline_row(view.latest, lo, hi, height) + mid;
    cv.disc(x, y, style.latest_radius + 2, card, style.latest_radius);
    cv.disc(x, y, style.latest_radius, line);
  }
}

}  // namespace hearthmap::ui::detail
