#include "hearthmap/ui/detail_layout.h"

#include <algorithm>

#include "hearthmap/ui/theme.h"

namespace hearthmap::ui {

namespace {

constexpr int kAlign = theme::kTileAlign;

int align_up(int v) {
  return (v + kAlign - 1) / kAlign * kAlign;
}
int align_down(int v) {
  return v / kAlign * kAlign;
}

// The moisture block's height: the bar and legend, and the soil rule's note when shown.
int thirst_h(const DetailShape& shape) {
  return kDetailThirstH + (shape.soil_note ? kDetailThirstNoteH : 0);
}

// The graphs from `y` (card coordinates) down to `bottom`, the images at `image_x`, `image_w`
// wide. `title_gap`: from a graph's title line to its image; `range_own_line`: the main graph's
// low and high get a line of their own under its title (the sidebar's 312 px are too narrow for
// both on one line). `second_share` (tenths): the second graph's share of the height the two
// images share, at most `second_max` tall (0: no cap).
struct GraphSpec {
  int text_x = 0;
  int text_w = 0;
  int image_x = 0;
  int image_w = 0;
  int title_gap = 30;
  bool range_own_line = false;
  int second_gap = 6;  ///< from the axis line to the second graph's title
  int second_share = 4;
  int second_max = 0;
};

void place_graphs(DetailLayout& l, const DetailShape& shape, int y, int bottom,
                  const GraphSpec& g) {
  l.a_title = DetailBox{g.text_x, y, g.text_w, kDetailLineH};
  if (g.range_own_line) {
    y += kDetailLineH + 2;
    l.a_range = DetailBox{g.text_x, y, g.text_w, kDetailLineH};
  } else {
    l.a_range = l.a_title;
  }
  const int a_y = align_up(y + g.title_gap);
  const int after_a = kDetailAxisH + g.second_gap + g.title_gap;  // axis, gap, b's title line
  int a_h = 0;
  int b_h = 0;
  if (!shape.second) {
    a_h = align_down(bottom - a_y - kDetailAxisH);
  } else {
    const int both = bottom - a_y - after_a;
    b_h = align_down(both * g.second_share / 10);
    if (g.second_max > 0) b_h = std::min(b_h, g.second_max);
    b_h = std::max(b_h, kDetailMinGraphH);
    a_h = align_down(both - b_h);
  }
  a_h = std::max(a_h, kDetailMinGraphH);
  l.a_image = DetailBox{g.image_x, a_y, g.image_w, a_h};
  l.a_axis_y = a_y + a_h + 4;
  if (!shape.second) return;
  // The second graph's title line, then its image on the grid; give the main graph back what
  // the grid's rounding would push past the bottom.
  for (;;) {
    const int b_title_y = l.a_image.bottom() + kDetailAxisH + g.second_gap;
    const int b_y = align_up(b_title_y + g.title_gap);
    if (b_y + b_h <= bottom || l.a_image.h <= kDetailMinGraphH) {
      l.b_title = DetailBox{g.text_x, b_title_y, g.text_w, kDetailLineH};
      l.b_range = l.b_title;
      l.b_image = DetailBox{g.image_x, b_y, g.image_w, b_h};
      return;
    }
    l.a_image.h -= kAlign;
    l.a_axis_y -= kAlign;
  }
}

DetailLayout sidebar(int canvas_w, int canvas_h, const DetailShape& shape) {
  DetailLayout l;
  l.form = DetailForm::Sidebar;
  // The slot is the column's 360 px below the 64 px top bar; the card 8 px inside it.
  const int slot_x = canvas_w - kDetailSidebarWidth;
  l.card = DetailBox{align_down(slot_x + 8), theme::kTopBarHeight + 8, kDetailSidebarWidth - 16,
                     canvas_h - theme::kTopBarHeight - 16};
  const int w = l.card.w;  // 344
  constexpr int kPad = 16;
  const int inner = w - 2 * kPad;  // 312
  l.close = DetailBox{10, 10, w - 20, 48};
  if (shape.feedback) {
    l.close.w -= kDetailFeedbackW + 8;
    l.feedback = DetailBox{l.close.right() + 8, l.close.y, kDetailFeedbackW, kDetailFeedbackH};
  }
  constexpr int kDiscR = 48;
  l.disc = DetailBox{kPad, 72, 2 * kDiscR, 2 * kDiscR};
  const int tx = kPad + 2 * kDiscR + 16;
  l.title_px = 30;
  l.title = DetailBox{tx, 76, w - tx - kPad, 36};
  l.room = DetailBox{tx, 116, w - tx - kPad, kDetailLineH};
  l.seen = DetailBox{tx, 142, w - tx - kPad, kDetailLineH};
  int y = l.disc.bottom() + 14;  // 182
  if (shape.pot) {
    l.thirst = DetailBox{kPad, y, inner, thirst_h(shape)};
    y += l.thirst.h + 12;
  }
  l.stat_columns = 1;
  l.stat_row_h = 30;
  l.stats = DetailBox{kPad, y, inner, shape.stats * l.stat_row_h};
  y += l.stats.h + 10;
  l.divider = DetailBox{kPad, y, inner, 1};
  y += 10;
  GraphSpec g;
  g.text_x = kPad;
  g.text_w = inner;
  g.image_x = 8;
  g.image_w = w - 16;  // 328: plot 312
  g.title_gap = 30;
  g.range_own_line = true;
  g.second_gap = 6;
  g.second_share = 4;
  g.second_max = 128;
  l.scale_inside = true;
  l.b_scale = false;
  place_graphs(l, shape, y, l.card.h - 12, g);
  return l;
}

DetailLayout wide(int canvas_w, int canvas_h, const DetailShape& shape) {
  DetailLayout l;
  l.form = DetailForm::Wide;
  l.card = DetailBox{0, 0, canvas_w, canvas_h};
  constexpr int kBtn = 64;
  l.close = DetailBox{canvas_w - 24 - kBtn, 16, kBtn, kBtn};
  constexpr int kLeftX = 40;
  constexpr int kLeftW = 360;
  constexpr int kDiscR = 64;
  l.disc = DetailBox{kLeftX, 40, 2 * kDiscR, 2 * kDiscR};
  const int tx = kLeftX + 2 * kDiscR + 24;  // 192
  l.title_px = 34;
  l.title = DetailBox{tx, 52, l.close.x - 24 - tx, 40};
  l.room = DetailBox{tx, 100, l.close.x - 24 - tx, kDetailLineH};
  if (shape.feedback) {
    l.feedback = DetailBox{l.close.x - 16 - kDetailFeedbackWideW,
                           l.close.y + (l.close.h - kDetailFeedbackH) / 2, kDetailFeedbackWideW,
                           kDetailFeedbackH};
    l.title.w = l.feedback.x - 24 - tx;
  }
  int y = l.disc.bottom() + 32;  // 200
  const int top = y;
  if (shape.pot) {
    l.thirst = DetailBox{kLeftX, y, kLeftW, thirst_h(shape)};
    y += l.thirst.h + 28;
  }
  l.stat_columns = 1;
  l.stat_row_h = 40;
  l.stats = DetailBox{kLeftX, y, kLeftW, shape.stats * l.stat_row_h};
  // The graphs on the right, from the left column's top, their scale values in a gutter.
  GraphSpec g;
  g.image_x = align_up(kLeftX + kLeftW + 96);  // 496
  g.image_w = align_down(canvas_w - 40 - g.image_x);
  g.text_x = g.image_x + 8;
  g.text_w = g.image_w - 16;
  g.title_gap = 32;
  g.range_own_line = false;
  g.second_gap = 20;
  g.second_share = 3;  // the main graph keeps about two thirds of the shared height
  g.second_max = 0;
  l.scale_inside = false;
  l.scale_right = g.image_x - 6;
  l.b_scale = true;
  place_graphs(l, shape, top, canvas_h - 32, g);
  return l;
}

DetailLayout compact(int canvas_w, int canvas_h, const DetailShape& shape) {
  DetailLayout l;
  l.form = DetailForm::Compact;
  l.card = DetailBox{0, 0, canvas_w, canvas_h};
  constexpr int kBtn = 56;
  l.close = DetailBox{canvas_w - 12 - kBtn, 12, kBtn, kBtn};
  constexpr int kPad = 16;
  constexpr int kDiscR = 36;
  l.disc = DetailBox{kPad, 12, 2 * kDiscR, 2 * kDiscR};
  const int tx = kPad + 2 * kDiscR + 14;  // 102
  l.title_px = 30;
  l.title = DetailBox{tx, 14, l.close.x - 10 - tx, 36};
  l.room = DetailBox{tx, 52, l.close.x - 10 - tx, kDetailLineH};
  if (shape.feedback) {
    l.feedback =
        DetailBox{l.close.x - 8 - kDetailFeedbackW, l.close.y + (l.close.h - kDetailFeedbackH) / 2,
                  kDetailFeedbackW, kDetailFeedbackH};
    l.title.w = l.feedback.x - 10 - tx;
    l.room.w = l.title.w;
  }
  const int inner = canvas_w - 2 * kPad;
  int y = std::max(l.disc.bottom(), l.close.bottom()) + 12;  // 96
  if (shape.pot) {
    l.thirst = DetailBox{kPad, y, inner, thirst_h(shape)};
    y += l.thirst.h + 10;
  }
  l.stat_columns = 3;
  l.stat_row_h = 56;
  const int rows = (shape.stats + l.stat_columns - 1) / l.stat_columns;
  l.stats = DetailBox{kPad, y, inner, rows * l.stat_row_h};
  y += l.stats.h + 2;
  GraphSpec g;
  g.text_x = kPad;
  g.text_w = inner;
  g.image_x = 8;
  g.image_w = align_down(canvas_w - 16);
  g.title_gap = 28;
  g.range_own_line = false;
  g.second_gap = 6;
  g.second_share = 4;
  g.second_max = 0;
  l.scale_inside = true;
  l.b_scale = false;
  place_graphs(l, shape, y, canvas_h - 8, g);
  return l;
}

}  // namespace

DetailLayout layout_detail(DetailPlacement placement, int canvas_w, int canvas_h,
                           const DetailShape& shape) {
  DetailLayout l;
  if (placement == DetailPlacement::Sidebar) {
    l = sidebar(canvas_w, canvas_h, shape);
  } else if (canvas_w >= kDetailWideMinWidth && canvas_h >= kDetailWideMinHeight &&
             canvas_w > canvas_h) {
    l = wide(canvas_w, canvas_h, shape);
  } else {
    l = compact(canvas_w, canvas_h, shape);
  }
  if (!shape.pot) l.thirst = DetailBox{};
  if (!shape.feedback) l.feedback = DetailBox{};
  if (!shape.second) {
    l.b_title = DetailBox{};
    l.b_range = DetailBox{};
    l.b_image = DetailBox{};
  }
  l.columns = std::min(l.a_image.w - 16, kDetailMaxGraphColumns);
  return l;
}

}  // namespace hearthmap::ui
