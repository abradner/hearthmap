// detail_layout.h: where the detail panel's parts go, for every placement, size and shape
// (D-083). Pure numbers, no LVGL: tested here at sizes no valid config has yet (480 x 480).
#include <doctest/doctest.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "hearthmap/ui/detail_layout.h"
#include "hearthmap/ui/theme.h"

using namespace hearthmap;
using namespace hearthmap::ui;

namespace {

bool inside(const DetailBox& b, const DetailBox& card) {
  return b.x >= 0 && b.y >= 0 && b.right() <= card.w && b.bottom() <= card.h;
}

bool overlaps(const DetailBox& a, const DetailBox& b) {
  return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

// Every shape a pin can have: a plant or soil pin shows its moisture block, always three
// readings (soil temp, air humidity, battery: screen.cpp's overlay_of()) and one graph; any
// other pin 0..6 readings and one graph or two (a climate pin keeping both series, D-081).
// A pot also comes with the soil rule's note and the feedback button, each or both (D-086).
std::vector<DetailShape> all_shapes() {
  std::vector<DetailShape> out;
  for (const bool note : {false, true}) {
    for (const bool feedback : {false, true}) {
      out.push_back(DetailShape{true, 3, false, note, feedback});
    }
  }
  for (int stats = 0; stats <= 6; ++stats) {
    for (const bool second : {false, true}) out.push_back(DetailShape{false, stats, second});
  }
  return out;
}

// The sanity every layout must have, at any size it is asked for.
void check_sane(const DetailLayout& l, const DetailShape& shape) {
  const DetailBox& card = l.card;
  CAPTURE(shape.pot);
  CAPTURE(shape.stats);
  CAPTURE(shape.second);
  CAPTURE(shape.soil_note);
  CAPTURE(shape.feedback);
  // On the 8 px grid: the card's canvas position, and every image's place and size in it.
  CHECK(card.x % theme::kTileAlign == 0);
  CHECK(card.y % theme::kTileAlign == 0);
  for (const DetailBox* img : {&l.a_image, &l.b_image}) {
    if (!img->shown()) continue;
    CHECK(img->x % theme::kTileAlign == 0);
    CHECK(img->y % theme::kTileAlign == 0);
    CHECK(img->w % theme::kTileAlign == 0);
    CHECK(img->h % theme::kTileAlign == 0);
    CHECK(img->h >= kDetailMinGraphH);
  }
  // Every part inside the card.
  for (const DetailBox* b :
       {&l.close, &l.feedback, &l.disc, &l.title, &l.room, &l.seen, &l.thirst, &l.stats, &l.divider,
        &l.a_title, &l.a_range, &l.a_image, &l.b_title, &l.b_range, &l.b_image}) {
    if (b->shown()) CHECK(inside(*b, card));
  }
  CHECK(l.a_axis_y + kDetailLineH <= card.h);
  // The rows, top to bottom, never overlap: header, moisture, readings, graphs.
  const int header_bottom = std::max(l.disc.bottom(), l.room.bottom());
  if (l.thirst.shown()) {
    CHECK(l.thirst.y >= header_bottom);
    CHECK(l.stats.y >= l.thirst.bottom());
  } else {
    CHECK(l.stats.y >= header_bottom);
  }
  CHECK(shape.pot == l.thirst.shown());
  CHECK(shape.second == l.b_image.shown());
  if (l.form != DetailForm::Wide) {
    // One column: the graphs are under the readings.
    CHECK(l.a_title.y >= l.stats.bottom());
  } else {
    // Two columns: the facts on the left, the graphs to their right.
    CHECK(l.a_image.x >= l.stats.right());
    CHECK(l.a_image.x >= l.thirst.right());
  }
  CHECK(l.a_image.y >= l.a_range.bottom());
  CHECK(l.a_axis_y >= l.a_image.bottom());
  if (shape.second) {
    CHECK(l.b_title.y >= l.a_axis_y + kDetailLineH);
    CHECK(l.b_image.y >= l.b_title.bottom());
    CHECK(l.b_image.x == l.a_image.x);
    CHECK(l.b_image.w == l.a_image.w);
    CHECK(l.a_image.h >= l.b_image.h);  // the main graph stays the main thing
  }
  // The close control clears the title.
  CHECK_FALSE(overlaps(l.close, l.title));
  CHECK_FALSE(overlaps(l.close, l.disc));
  // The feedback button: shown exactly with the shape's, a finger's height, clear of the close
  // control and of every line of the header.
  CHECK(shape.feedback == l.feedback.shown());
  if (l.feedback.shown()) {
    CHECK(l.feedback.h == kDetailFeedbackH);
    for (const DetailBox* b : {&l.close, &l.title, &l.room, &l.seen, &l.disc, &l.thirst}) {
      if (b->shown()) CHECK_FALSE(overlaps(l.feedback, *b));
    }
    CHECK(l.title.w >= 120);  // the title keeps room for a name
  }
  // The note's line fits the moisture block.
  if (shape.pot) {
    CHECK(l.thirst.h == kDetailThirstH + (shape.soil_note ? kDetailThirstNoteH : 0));
    CHECK(kDetailThirstNoteY + kDetailLineH <= kDetailThirstH + kDetailThirstNoteH);
  }
  // Columns: the plot's width, never past a week's buckets.
  CHECK(l.columns == std::min(l.a_image.w - 16, kDetailMaxGraphColumns));
  CHECK(l.columns > 0);
}

}  // namespace

TEST_CASE("detail layout: the sidebar is the mock-up's, in the HUD column's 360 px") {
  const DetailLayout plant =
      layout_detail(DetailPlacement::Sidebar, 1280, 800, DetailShape{true, 3, false});
  CHECK(plant.form == DetailForm::Sidebar);
  // The card: 344 x 720 at (928, 72), 8 px inside the slot, below the top bar.
  CHECK(plant.card.x == 928);
  CHECK(plant.card.y == 72);
  CHECK(plant.card.w == 344);
  CHECK(plant.card.h == 720);
  CHECK(plant.close.w == 324);  // the back pill
  CHECK(plant.disc.w == 96);
  CHECK(plant.stat_columns == 1);  // one reading a row: three do not fit 312 px
  CHECK(plant.divider.shown());
  CHECK(plant.scale_inside);
  CHECK_FALSE(plant.b_scale);
  // The graph: 328 wide (312 columns), 232 tall for a plant; a climate pin's 192 and 128.
  CHECK(plant.a_image.w == 328);
  CHECK(plant.a_image.h == 232);
  CHECK(plant.columns == 312);
  CHECK(plant.a_range.y > plant.a_title.y);  // low and high on a line of their own
  const DetailLayout climate =
      layout_detail(DetailPlacement::Sidebar, 1280, 800, DetailShape{false, 2, true});
  CHECK(climate.a_image.h == 192);
  CHECK(climate.b_image.h == 128);
  for (const DetailShape& shape : all_shapes()) {
    check_sane(layout_detail(DetailPlacement::Sidebar, 1280, 800, shape), shape);
  }
  // A shorter landscape canvas of the same width still lays out.
  for (const DetailShape& shape : all_shapes()) {
    check_sane(layout_detail(DetailPlacement::Sidebar, 1280, 720, shape), shape);
  }
}

TEST_CASE("detail layout: the feedback button and the soil note (D-086)") {
  // Sidebar: the button takes the back pill's right end; nothing moves down for it.
  const DetailShape plain{true, 3, false};
  const DetailShape both{true, 3, false, true, true};
  const DetailLayout a = layout_detail(DetailPlacement::Sidebar, 1280, 800, plain);
  const DetailLayout b = layout_detail(DetailPlacement::Sidebar, 1280, 800, both);
  CHECK(b.close.w == 324 - kDetailFeedbackW - 8);
  CHECK(b.feedback.x == b.close.right() + 8);
  CHECK(b.feedback.right() == 334);
  CHECK(b.feedback.y == b.close.y);
  CHECK(b.disc.y == a.disc.y);
  // The note: the block 26 px taller, the readings and the graph below it moved by that, the
  // graph's image to the next 8 px row.
  CHECK(b.thirst.h == a.thirst.h + kDetailThirstNoteH);
  CHECK(b.stats.y == a.stats.y + kDetailThirstNoteH);
  CHECK(b.a_image.h < a.a_image.h);
  CHECK(b.a_image.h >= 200);  // on the 800 px panel the plant's graph keeps most of its height
  // The wide takeover: left of the close control, the title shortened to clear it.
  const DetailLayout w = layout_detail(DetailPlacement::Takeover, 1280, 800, both);
  CHECK(w.feedback.right() == w.close.x - 16);
  CHECK(w.feedback.w == kDetailFeedbackWideW);
  CHECK(w.title.right() <= w.feedback.x - 24);
  // The compact takeover at 480 x 480: the title and room line give way.
  const DetailLayout c = layout_detail(DetailPlacement::Takeover, 480, 480, both);
  CHECK(c.form == DetailForm::Compact);
  CHECK(c.feedback.right() == c.close.x - 8);
  CHECK(c.room.right() <= c.feedback.x);
  CHECK(c.a_image.h >= kDetailMinGraphH);
}

TEST_CASE("detail layout: the sidebar fits the card down to kDetailSidebarMinHeight") {
  // Every height from the minimum core's sidebar_fits() accepts up past the panel's 800, every
  // shape (plant, and 0..6 readings with one graph or two): every box inside the card.
  for (int h = static_cast<int>(kDetailSidebarMinHeight); h <= 900; ++h) {
    CAPTURE(h);
    for (const DetailShape& shape : all_shapes()) {
      const DetailLayout l = layout_detail(DetailPlacement::Sidebar, 1280, h, shape);
      check_sane(l, shape);
      // Not just inside the card: the layout's 12 px bottom margin holds too.
      const int limit = l.card.h - 12;
      if (l.b_image.shown()) {
        CHECK(l.b_image.bottom() <= limit);
      } else {
        CHECK(l.a_axis_y + kDetailLineH <= limit);
      }
    }
  }
}

TEST_CASE("detail layout: kDetailSidebarMinHeight is tight, one pixel less overflows") {
  bool overflows = false;
  const int h = static_cast<int>(kDetailSidebarMinHeight) - 1;
  for (const DetailShape& shape : all_shapes()) {
    const DetailLayout l = layout_detail(DetailPlacement::Sidebar, 1280, h, shape);
    const int limit = l.card.h - 12;
    if (l.b_image.shown() ? l.b_image.bottom() > limit : l.a_axis_y + kDetailLineH > limit) {
      overflows = true;
    }
  }
  CHECK(overflows);
}

TEST_CASE("detail layout: the wide takeover is two columns over the whole canvas") {
  const DetailLayout l =
      layout_detail(DetailPlacement::Takeover, 1280, 800, DetailShape{true, 3, false});
  CHECK(l.form == DetailForm::Wide);
  CHECK(l.card.x == 0);
  CHECK(l.card.y == 0);
  CHECK(l.card.w == 1280);
  CHECK(l.card.h == 800);
  CHECK(l.close.w == 64);
  CHECK(l.close.right() == 1280 - 24);
  CHECK(l.disc.w == 128);
  CHECK(l.title_px == 34);
  CHECK(l.a_image.x == 496);
  CHECK(l.a_image.w == 744);
  // 728 px of plot over a week's 336 buckets: 336 columns, spread without stairs.
  CHECK(l.columns == 336);
  CHECK_FALSE(l.scale_inside);
  CHECK(l.b_scale);
  CHECK(l.scale_right < l.a_image.x);
  for (const DetailShape& shape : all_shapes()) {
    check_sane(layout_detail(DetailPlacement::Takeover, 1280, 800, shape), shape);
  }
}

TEST_CASE("detail layout: the compact takeover lays out sanely down to 480 x 480") {
  for (const std::pair<int, int>& size : {std::pair<int, int>{480, 480},
                                          {800, 480},
                                          {640, 480},
                                          {480, 800},
                                          {800, 1280},
                                          {959, 600},
                                          {1280, 540}}) {
    const int w = size.first;
    const int h = size.second;
    CAPTURE(w);
    CAPTURE(h);
    for (const DetailShape& shape : all_shapes()) {
      const DetailLayout l = layout_detail(DetailPlacement::Takeover, w, h, shape);
      CHECK(l.form == DetailForm::Compact);
      CHECK(l.card.w == w);
      CHECK(l.card.h == h);
      check_sane(l, shape);
    }
  }
  // The 480 x 480 mock-up: three readings to a row, the graph full width, its scale inside.
  const DetailLayout l =
      layout_detail(DetailPlacement::Takeover, 480, 480, DetailShape{true, 3, false});
  CHECK(l.stat_columns == 3);
  CHECK(l.stats.h == l.stat_row_h);  // one row
  CHECK(l.a_image.w == 464);
  CHECK(l.columns == 336);
  CHECK(l.scale_inside);
  CHECK(l.a_image.h >= 120);
}
