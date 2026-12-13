// sparkline.h: the overlay's history graphs as pixels (D-081). Pure pixel code, no LVGL.
#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "hearthmap/colour_scale.h"
#include "hearthmap/history.h"
#include "hearthmap/ui/theme.h"
#include "sparkline.h"

using namespace hearthmap;
using namespace hearthmap::ui;
using detail::kGraphMargin;

namespace {

Rgb565 rgb(std::uint32_t c) {
  return to_rgb565(Rgb888{static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8),
                          static_cast<std::uint8_t>(c)});
}

// `fg` at `a` over the card, rounded per channel.
Rgb565 over_card(std::uint32_t fg, int a) {
  auto mix = [a, fg](int shift) {
    const int f = static_cast<int>((fg >> shift) & 0xFFU);
    const int b = static_cast<int>((theme::current().card >> shift) & 0xFFU);
    return static_cast<std::uint8_t>((f * a + b * (255 - a) + 127) / 255);
  };
  return to_rgb565(Rgb888{mix(16), mix(8), mix(0)});
}

Rgb565 band_colour() {
  return over_card(theme::current().ok, theme::current().happy_range_opa);
}
Rgb565 edge_colour() {
  return over_card(theme::current().ok, theme::kBandEdgeOpa);
}

struct Plot {
  int w;
  int h;
  std::vector<Rgb565> px;
  Plot(int width, int height)
      : w(width), h(height), px(static_cast<std::size_t>(width * height), 0xABCD) {}
  Rgb565 at(int x, int y) const { return px[static_cast<std::size_t>(y * w + x)]; }
  // Pixel column of view column c.
  int count(int c, Rgb565 colour) const {
    int n = 0;
    for (int y = 0; y < h; ++y) n += at(kGraphMargin + c, y) == colour ? 1 : 0;
    return n;
  }
};

HistoryView view_of(std::vector<std::int16_t> cols, int lo, int hi) {
  HistoryView v;
  v.kept = true;
  v.available = true;
  v.columns = std::move(cols);
  v.scale_min = static_cast<std::int16_t>(lo);
  v.scale_max = static_cast<std::int16_t>(hi);
  v.samples = 2;
  v.latest_column = -1000;  // off the plot unless a test sets it
  return v;
}

detail::GraphStyle plain(int line = 2) {
  detail::GraphStyle s;
  s.line_px = line;
  s.markers = false;
  s.latest_radius = 0;
  return s;
}

}  // namespace

TEST_CASE("graph columns: one pixel each when they fill the plot, spread evenly when fewer") {
  // As many columns as the plot has pixels: column c at kGraphMargin + c.
  CHECK(detail::graph_column_x(0, 312, 328) == kGraphMargin);
  CHECK(detail::graph_column_x(311, 312, 328) == kGraphMargin + 311);
  // A week's 336 buckets over the wide takeover's 728 px plot: first to first, last to last,
  // evenly between.
  CHECK(detail::graph_column_x(0, 336, 744) == kGraphMargin);
  CHECK(detail::graph_column_x(335, 336, 744) == kGraphMargin + 727);
  for (int c = 1; c < 336; ++c) {
    const int step = detail::graph_column_x(c, 336, 744) - detail::graph_column_x(c - 1, 336, 744);
    CHECK(step >= 2);
    CHECK(step <= 3);
  }
}

TEST_CASE("graph rows: the top is scale_max, the bottom scale_min, rounded and clamped") {
  CHECK(detail::sparkline_row(600, 400, 600, 72) == 0);
  CHECK(detail::sparkline_row(400, 400, 600, 72) == 71);
  CHECK(detail::sparkline_row(500, 400, 600, 72) == 36);  // 35.5 rounds down the plot
  CHECK(detail::sparkline_row(900, 400, 600, 72) == 0);
  CHECK(detail::sparkline_row(0, 400, 600, 72) == 71);
  CHECK(detail::sparkline_row(500, 500, 500, 72) == 35);
  CHECK(detail::sparkline_row(-55, -100, 0, 101) == 55);  // negative tenths (temperature)
}

TEST_CASE("every pixel is written: the card, the band with its edges, the line on top") {
  Plot p(2 * kGraphMargin + 6, 72);
  HistoryView v = view_of({500, 500, kSparkGap, 500, 500, 500}, 400, 600);
  v.band = std::make_pair<std::int16_t, std::int16_t>(450, 550);
  detail::render_graph(v, p.px.data(), p.w, p.h, plain());
  for (Rgb565 c : p.px) CHECK(c != 0xABCD);
  const int top = detail::sparkline_row(550, 400, 600, 72);
  const int bottom = detail::sparkline_row(450, 400, 600, 72);
  const int x = kGraphMargin + 2;           // the gap column
  CHECK(p.at(x, top) == edge_colour());     // the wet edge
  CHECK(p.at(x, bottom) == edge_colour());  // the dry edge
  CHECK(p.at(x, top + 1) == band_colour());
  CHECK(p.at(x, bottom - 1) == band_colour());
  CHECK(p.at(x, top - 1) == rgb(theme::current().card));
  CHECK(p.at(x, bottom + 1) == rgb(theme::current().card));
  CHECK(p.count(2, rgb(theme::current().text_primary)) == 0);  // a gap draws no line
  // A flat line is two rows thick, from its row down.
  CHECK(p.at(kGraphMargin, 36) == rgb(theme::current().text_primary));
  CHECK(p.at(kGraphMargin, 37) == rgb(theme::current().text_primary));
  CHECK(p.count(0, rgb(theme::current().text_primary)) == 2);
  CHECK(p.count(3, rgb(theme::current().text_primary)) == 2);  // after a gap: no join
  // The margins hold no line.
  for (int y = 0; y < p.h; ++y) CHECK(p.at(0, y) != rgb(theme::current().text_primary));
}

TEST_CASE("a band partly outside the scale is shaded to the edge, with no edge row there") {
  Plot p(2 * kGraphMargin + 2, 72);
  HistoryView v = view_of({kSparkGap, kSparkGap}, 400, 600);
  v.band = std::make_pair<std::int16_t, std::int16_t>(500, 900);  // the top runs off the plot
  detail::render_graph(v, p.px.data(), p.w, p.h, plain());
  CHECK(p.at(kGraphMargin, 0) == band_colour());  // shaded to the top, no edge row there
  CHECK(p.at(kGraphMargin, detail::sparkline_row(500, 400, 600, 72)) == edge_colour());
  // Wholly outside: nothing shaded.
  v.band = std::make_pair<std::int16_t, std::int16_t>(700, 900);
  detail::render_graph(v, p.px.data(), p.w, p.h, plain());
  for (Rgb565 c : p.px) {
    CHECK(c != band_colour());
    CHECK(c != edge_colour());
  }
}

TEST_CASE("day ticks: a faint line up the plot and a tick at the bottom") {
  Plot p(2 * kGraphMargin + 10, 40);
  HistoryView v = view_of(std::vector<std::int16_t>(10, kSparkGap), 0, 100);
  v.day_ticks = 1;
  v.day_tick_columns[0] = 4;
  detail::render_graph(v, p.px.data(), p.w, p.h, plain());
  const int x = kGraphMargin + 4;
  CHECK(p.at(x, 0) == rgb(theme::current().track));
  CHECK(p.at(x, 20) == rgb(theme::current().track));
  CHECK(p.at(x, 39) == rgb(theme::current().text_muted));
  CHECK(p.at(x, 34) == rgb(theme::current().text_muted));
  CHECK(p.at(x, 33) == rgb(theme::current().track));
  CHECK(p.at(x + 1, 39) == rgb(theme::current().card));
}

TEST_CASE("a jump is joined by a vertical run; the line can be thicker") {
  Plot p(2 * kGraphMargin + 3, 72);
  const HistoryView v = view_of({400, 600, 600}, 400, 600);  // a watering jump
  detail::render_graph(v, p.px.data(), p.w, p.h, plain(3));
  CHECK(p.count(0, rgb(theme::current().text_primary)) == 1);   // the bottom row: the rest clipped
  CHECK(p.count(1, rgb(theme::current().text_primary)) == 72);  // joined from row 71 up to row 0
  CHECK(p.count(2, rgb(theme::current().text_primary)) == 3);
}

TEST_CASE("markers: the low and the high get dots, the newest a ringed dot") {
  Plot p(2 * kGraphMargin + 40, 80);
  std::vector<std::int16_t> cols(40, 500);
  cols[5] = 200;   // low
  cols[20] = 800;  // high
  for (int c = 31; c < 40; ++c) cols[static_cast<std::size_t>(c)] = kSparkGap;
  HistoryView v = view_of(cols, 100, 900);
  v.low = 200;
  v.low_column = 5;
  v.high = 800;
  v.high_column = 20;
  v.latest = 500;
  v.latest_column = 30;
  detail::GraphStyle s;
  detail::render_graph(v, p.px.data(), p.w, p.h, s);
  const int ylow = detail::sparkline_row(200, 100, 900, 80);
  const int yhigh = detail::sparkline_row(800, 100, 900, 80);
  const int ylatest = detail::sparkline_row(500, 100, 900, 80);
  CHECK(p.at(kGraphMargin + 5 - 2, ylow) ==
        rgb(theme::current().text_secondary));  // beside the line
  CHECK(p.at(kGraphMargin + 20 + 2, yhigh) == rgb(theme::current().text_secondary));
  const int x = kGraphMargin + 30;
  const int yc = ylatest + 1;  // dots sit on the centre of the 3-row line
  CHECK(p.at(x, yc) == rgb(theme::current().text_primary));
  CHECK(p.at(x, yc - 5) == rgb(theme::current().text_primary));  // radius 5
  CHECK(p.at(x + 6, yc - 3) == rgb(theme::current().card));      // the ring
  CHECK(p.at(x - 6, yc) == rgb(theme::current().card));          // the ring cuts the line beside it
  CHECK(p.at(x, yc - 6) == rgb(theme::current().card));
  // Without markers: no dots.
  detail::render_graph(v, p.px.data(), p.w, p.h, plain());
  CHECK(p.at(kGraphMargin + 5 - 2, ylow) != rgb(theme::current().text_secondary));
}

TEST_CASE("a series with fewer columns than the plot is spread across it, with no stairs") {
  // Three values rising across a plot 25 px wide: spread at pixel columns 8, 20, 32 (from the
  // margin), and joined straight. With stairs (each value repeated over its share of the plot,
  // what asking core for more columns than buckets gives) the line's top row would stay flat
  // for several pixel columns at a time; spread and joined, it climbs at every pixel column.
  Plot p(2 * kGraphMargin + 25, 72);
  detail::render_graph(view_of({400, 500, 600}, 400, 600), p.px.data(), p.w, p.h, plain());
  int prev_top = 1000;
  for (int c = 0; c < 25; ++c) {
    int top = -1;
    for (int y = 0; y < p.h && top < 0; ++y) {
      if (p.at(kGraphMargin + c, y) == rgb(theme::current().text_primary)) top = y;
    }
    CAPTURE(c);
    REQUIRE(top >= 0);      // every pixel column of the plot carries the line
    CHECK(top < prev_top);  // and it rises at every one of them
    prev_top = top;
  }
  CHECK(p.count(0, rgb(theme::current().text_primary)) == 1);  // the bottom row; the 2nd is clipped
  // A gap still breaks the line: nothing drawn between the columns either side of it.
  Plot g(2 * kGraphMargin + 25, 72);
  detail::render_graph(view_of({500, kSparkGap, 500}, 400, 600), g.px.data(), g.w, g.h, plain());
  for (int c = 1; c < 24; ++c) CHECK(g.count(c, rgb(theme::current().text_primary)) == 0);
  CHECK(g.count(0, rgb(theme::current().text_primary)) == 2);
  CHECK(g.count(24, rgb(theme::current().text_primary)) == 2);
}
