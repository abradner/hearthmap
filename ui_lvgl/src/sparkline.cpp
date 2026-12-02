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

// `fg` at `alpha` over `bg`, per channel, rounded: the colour LVGL shows for the overlay bar's
// translucent happy range, here precomputed so the image stays opaque.
Rgb565 over(std::uint32_t fg, std::uint32_t bg, int alpha) {
  const Rgb888 f = rgb888(fg);
  const Rgb888 b = rgb888(bg);
  auto mix = [alpha](std::uint8_t x, std::uint8_t y) {
    return static_cast<std::uint8_t>((x * alpha + y * (255 - alpha) + 127) / 255);
  };
  return to_rgb565(Rgb888{mix(f.r, b.r), mix(f.g, b.g), mix(f.b, b.b)});
}

}  // namespace

int sparkline_row(int permille, int scale_min, int scale_max, int height) {
  const int bottom = height - 1;
  const int span = scale_max - scale_min;
  if (span <= 0 || bottom <= 0) return bottom / 2;
  const int v = std::min(scale_max, std::max(scale_min, permille));
  return ((scale_max - v) * bottom + span / 2) / span;
}

void render_sparkline(const HistoryView& view, std::uint16_t* px, int width, int height) {
  if (px == nullptr || width <= 0 || height <= 0) return;
  const Rgb565 card = to_rgb565(rgb888(theme::kCard));
  const Rgb565 band = over(theme::kOk, theme::kCard, theme::kHappyRangeOpa);
  const Rgb565 line = to_rgb565(rgb888(theme::kTextPrimary));
  const int lo = view.scale_min;
  const int hi = view.scale_max;
  int band_top = height;  // no band: an empty row range
  int band_bottom = -1;
  if (view.band) {
    band_top = sparkline_row(view.band->second, lo, hi, height);
    band_bottom = sparkline_row(view.band->first, lo, hi, height);
  }
  // Background rows first, whole rows at a time.
  for (int y = 0; y < height; ++y) {
    const Rgb565 c = (y >= band_top && y <= band_bottom) ? band : card;
    std::fill(px + static_cast<std::ptrdiff_t>(y) * width,
              px + static_cast<std::ptrdiff_t>(y + 1) * width, c);
  }
  // The line: each column from its row to the previous column's (joined), two rows thick.
  const int n = std::min(width, static_cast<int>(view.columns.size()));
  int prev = -1;  // row of the previous column, -1 after a gap
  for (int x = 0; x < n; ++x) {
    const std::int16_t v = view.columns[static_cast<std::size_t>(x)];
    if (v == kSparkGap) {
      prev = -1;
      continue;
    }
    const int y = sparkline_row(v, lo, hi, height);
    const int top = prev < 0 ? y : std::min(y, prev);
    const int bottom = std::min(height - 1, (prev < 0 ? y : std::max(y, prev)) + 1);
    for (int r = top; r <= bottom; ++r) px[static_cast<std::ptrdiff_t>(r) * width + x] = line;
    prev = y;
  }
}

}  // namespace hearthmap::ui::detail
