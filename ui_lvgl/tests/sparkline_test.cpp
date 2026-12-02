// sparkline.h: the overlay's sparkline pixels (D-081). Pure pixel code, no LVGL.
#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "hearthmap/colour_scale.h"
#include "hearthmap/history.h"
#include "hearthmap/ui/theme.h"
#include "sparkline.h"

using namespace hearthmap;
using namespace hearthmap::ui;

namespace {

Rgb565 rgb(std::uint32_t c) {
  return to_rgb565(Rgb888{static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8),
                          static_cast<std::uint8_t>(c)});
}

// theme::kOk at kHappyRangeOpa over the card, rounded per channel, as the overlay's bar shows it.
Rgb565 band_colour() {
  auto mix = [](std::uint32_t fg, std::uint32_t bg, int shift) {
    const int a = theme::kHappyRangeOpa;
    const int f = static_cast<int>((fg >> shift) & 0xFFU);
    const int b = static_cast<int>((bg >> shift) & 0xFFU);
    return static_cast<std::uint8_t>((f * a + b * (255 - a) + 127) / 255);
  };
  return to_rgb565(Rgb888{mix(theme::kOk, theme::kCard, 16), mix(theme::kOk, theme::kCard, 8),
                          mix(theme::kOk, theme::kCard, 0)});
}

struct Plot {
  int w;
  int h;
  std::vector<Rgb565> px;
  Plot(int width, int height)
      : w(width), h(height), px(static_cast<std::size_t>(width * height), 0xABCD) {}
  Rgb565 at(int x, int y) const { return px[static_cast<std::size_t>(y * w + x)]; }
  int line_rows(int x) const {
    int n = 0;
    for (int y = 0; y < h; ++y) n += at(x, y) == rgb(theme::kTextPrimary) ? 1 : 0;
    return n;
  }
};

HistoryView view_of(std::vector<std::int16_t> cols, int lo, int hi) {
  HistoryView v;
  v.available = true;
  v.columns = std::move(cols);
  v.scale_min = static_cast<std::int16_t>(lo);
  v.scale_max = static_cast<std::int16_t>(hi);
  v.samples = 2;
  return v;
}

}  // namespace

TEST_CASE("the sparkline's size keeps it on LVGL's 8 px grid") {
  CHECK(detail::kSparklineWidth % theme::kTileAlign == 0);
  CHECK(detail::kSparklineHeight % theme::kTileAlign == 0);
}

TEST_CASE("sparkline rows: the top is scale_max, the bottom scale_min, rounded and clamped") {
  CHECK(detail::sparkline_row(600, 400, 600, 72) == 0);
  CHECK(detail::sparkline_row(400, 400, 600, 72) == 71);
  CHECK(detail::sparkline_row(500, 400, 600, 72) == 36);  // 35.5 rounds down the plot
  CHECK(detail::sparkline_row(900, 400, 600, 72) == 0);
  CHECK(detail::sparkline_row(0, 400, 600, 72) == 71);
  CHECK(detail::sparkline_row(500, 500, 500, 72) == 35);
}

TEST_CASE("every pixel is written: the card, the band behind, the line on top") {
  Plot p(6, 72);
  HistoryView v = view_of({500, 500, kSparkGap, 500, 500, 500}, 400, 600);
  v.band = std::make_pair<std::int16_t, std::int16_t>(450, 550);
  detail::render_sparkline(v, p.px.data(), p.w, p.h);
  for (Rgb565 c : p.px) CHECK(c != 0xABCD);
  const int band_top = detail::sparkline_row(550, 400, 600, 72);
  const int band_bottom = detail::sparkline_row(450, 400, 600, 72);
  // In the gap column: band rows in the band colour, the rest the card's.
  CHECK(p.at(2, band_top) == band_colour());
  CHECK(p.at(2, band_bottom) == band_colour());
  CHECK(p.at(2, band_top - 1) == rgb(theme::kCard));
  CHECK(p.at(2, band_bottom + 1) == rgb(theme::kCard));
  CHECK(p.line_rows(2) == 0);  // a gap draws no line
  // A flat line is two rows thick, from its row down.
  CHECK(p.at(0, 36) == rgb(theme::kTextPrimary));
  CHECK(p.at(0, 37) == rgb(theme::kTextPrimary));
  CHECK(p.line_rows(0) == 2);
  CHECK(p.line_rows(3) == 2);  // after a gap the line restarts without a join
}

TEST_CASE("a jump between columns is joined by a vertical run; no band, no band colour") {
  Plot p(3, 72);
  // A watering jump: dry, then wet.
  const HistoryView v = view_of({400, 600, 600}, 400, 600);
  detail::render_sparkline(v, p.px.data(), p.w, p.h);
  CHECK(p.line_rows(0) == 1);   // the bottom row: the second row is clipped
  CHECK(p.line_rows(1) == 72);  // joined from row 71 up to row 0
  CHECK(p.line_rows(2) == 2);
  for (Rgb565 c : p.px) CHECK(c != band_colour());
}

TEST_CASE("columns beyond the series draw no line") {
  Plot p(4, 72);
  detail::render_sparkline(view_of({500, 500}, 400, 600), p.px.data(), p.w, p.h);
  CHECK(p.line_rows(1) == 2);
  CHECK(p.line_rows(2) == 0);
  CHECK(p.line_rows(3) == 0);
}
