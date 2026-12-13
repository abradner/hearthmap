// hearthmap-mockup: mock-up frames for issue 49 (the detail card moves out of the middle of the
// map). NOT the product: a throwaway renderer for choosing a design before the real build.
//
// The map, pins, pulses, top bar and HUD are the real Screen, drawn by host::App exactly as
// hearthmap-render draws them. On top of that this program builds the candidate detail
// presentations out of the real pieces: core's view model (the overlay rows and the history
// graphs reduced to this layout's column count), ui_lvgl's formatting (format.h), fonts, theme
// colours and the history graph rasteriser (detail::render_graph). Only the layout is new, and
// it lives here, not in ui_lvgl: nothing in this file is used by the panel or by any test.
//
//   hearthmap-mockup --config <json> --readings <json> --out <png> --mode <mode>
//                    [--pin <id>] [--layer L] [--mark none|outline|brackets|caret]
//                    [--photos <dir>] [--time-ms N] [--zoom-out <png>]
//
// Modes:
//   sidebar         the detail panel in the HUD column (360 x 736 at the right of 1280 x 800)
//   takeover        the detail covering the whole canvas, close control top right
//   takeover-small  the same laid out for a 480 x 480 canvas (written as a 480 x 480 PNG)
//   marks           three candidate "this pin is selected" marks on the map; --zoom-out writes
//                   a 2x close-up sheet of the six marked pins
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "app.h"
#include "headless.h"
#include "hearthmap/ui/fonts.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/theme.h"
#include "image_util.h"
#include "json_config.h"
#include "photos.h"
#include "png_io.h"
#include "sparkline.h"

namespace {

using namespace hearthmap;
namespace theme = hearthmap::ui::theme;
namespace detail = hearthmap::ui::detail;

// ---- small LVGL helpers (the Screen's are private to screen.cpp) ---------------------------

lv_color_t hex(std::uint32_t c) {
  return lv_color_hex(c);
}

lv_obj_t* box(lv_obj_t* parent) {
  lv_obj_t* o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_clickable(o, false);
  lv_obj_set_scrollable(o, false);
  return o;
}

lv_obj_t* rect(lv_obj_t* parent, int x, int y, int w, int h, std::uint32_t colour, int radius = 0,
               lv_opa_t opa = LV_OPA_COVER) {
  lv_obj_t* o = box(parent);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_set_style_bg_color(o, hex(colour), 0);
  lv_obj_set_style_bg_opa(o, opa, 0);
  lv_obj_set_style_radius(o, radius, 0);
  return o;
}

lv_obj_t* label(lv_obj_t* parent, const lv_font_t* font, std::uint32_t colour,
                const std::string& text, int x = 0, int y = 0) {
  lv_obj_t* l = lv_label_create(parent);
  lv_obj_remove_style_all(l);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, hex(colour), 0);
  lv_label_set_text(l, text.c_str());
  lv_obj_set_pos(l, x, y);
  return l;
}

int width_of(lv_obj_t* o) {
  lv_obj_update_layout(o);
  return lv_obj_get_width(o);
}

void right_at(lv_obj_t* l, int right) {
  lv_obj_set_x(l, right - width_of(l));
}

void single_line(lv_obj_t* l, int w, const lv_font_t* font) {
  lv_obj_set_size(l, w, lv_font_get_line_height(font));
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
}

lv_obj_t* circle(lv_obj_t* parent, int cx, int cy, int r, std::uint32_t fill, lv_opa_t opa) {
  lv_obj_t* o = rect(parent, cx - r, cy - r, 2 * r, 2 * r, fill, LV_RADIUS_CIRCLE, opa);
  return o;
}

lv_obj_t* ring(lv_obj_t* parent, int cx, int cy, int r, int width, std::uint32_t colour) {
  lv_obj_t* o = box(parent);
  lv_obj_set_pos(o, cx - r, cy - r);
  lv_obj_set_size(o, 2 * r, 2 * r);
  lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(o, width, 0);
  lv_obj_set_style_border_color(o, hex(colour), 0);
  lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
  return o;
}

// A filled triangle pointing down, with a dark rim (the badge's recipe, upside down).
void caret_draw_cb(lv_event_t* e) {
  lv_obj_t* obj = lv_event_get_current_target_obj(e);
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t a;
  lv_obj_get_coords(obj, &a);
  lv_draw_triangle_dsc_t d;
  lv_draw_triangle_dsc_init(&d);
  const std::int32_t mid = (a.x1 + a.x2 + 1) / 2;
  d.p[0].x = a.x1;
  d.p[0].y = a.y1;
  d.p[1].x = a.x2;
  d.p[1].y = a.y1;
  d.p[2].x = mid;
  d.p[2].y = a.y2;
  d.color = hex(theme::kBackground);
  d.opa = LV_OPA_COVER;
  lv_draw_triangle(layer, &d);
  d.p[0].x = a.x1 + 4;
  d.p[0].y = a.y1 + 3;
  d.p[1].x = a.x2 - 4;
  d.p[1].y = a.y1 + 3;
  d.p[2].y = a.y2 - 5;
  d.color = hex(theme::kTextPrimary);
  lv_draw_triangle(layer, &d);
}

// ---- the selected-pin marks -----------------------------------------------------------------

enum class Mark { None, Outline, Brackets, Caret };

std::optional<Mark> parse_mark(const std::string& s) {
  if (s == "none") return Mark::None;
  if (s == "outline") return Mark::Outline;
  if (s == "brackets") return Mark::Brackets;
  if (s == "caret") return Mark::Caret;
  return std::nullopt;
}

// The pin's own radius on the map (screen.cpp: plant disc 22 px; a plain dot 7 + 3 border).
int pin_radius(PinKind kind) {
  return (kind == PinKind::Plant || kind == PinKind::Soil) ? 22 : 10;
}

/// Draws `mark` around a pin at (cx, cy). Static: no animation of any kind.
void draw_mark(lv_obj_t* parent, Mark mark, int cx, int cy, int r) {
  switch (mark) {
    case Mark::None: return;
    case Mark::Outline: {
      // A light ring hugging the pin, with a dark keyline outside it so it reads on light heat.
      ring(parent, cx, cy, r + 9, 3, theme::kBackground);
      ring(parent, cx, cy, r + 7, 5, theme::kTextPrimary);
      return;
    }
    case Mark::Brackets: {
      // Four corners of a square just outside the pulse ring's largest radius (52 px + halo).
      const int half = theme::kPulseRingTo + 8;  // 60
      const int len = 18;
      const int t = 4;
      for (int sx : {-1, 1}) {
        for (int sy : {-1, 1}) {
          const int x0 = sx < 0 ? cx - half : cx + half - len;
          const int y0 = sy < 0 ? cy - half : cy + half - len;
          const int hx = sx < 0 ? cx - half : cx + half - t;  // the vertical arm's x
          const int vy = sy < 0 ? cy - half : cy + half - t;  // the horizontal arm's y
          // keyline first, then the light stroke
          rect(parent, x0 - 1, vy - 1, len + 2, t + 2, theme::kBackground);
          rect(parent, hx - 1, y0 - 1, t + 2, len + 2, theme::kBackground);
          rect(parent, x0, vy, len, t, theme::kTextPrimary);
          rect(parent, hx, y0, t, len, theme::kTextPrimary);
        }
      }
      return;
    }
    case Mark::Caret: {
      const int w = 26;
      const int h = 20;
      lv_obj_t* c = box(parent);
      lv_obj_set_pos(c, cx - w / 2, cy - r - 10 - h);
      lv_obj_set_size(c, w, h);
      lv_obj_add_event_cb(c, caret_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
      return;
    }
  }
}

// ---- detail content, from the real view model ----------------------------------------------

struct Ctx {
  const Config& config;
  ui::Fonts f;
  Timestamp now;
  const ui::ImageProvider* photos;
  const History* history;
  const Readings* readings;
  Layer layer;
  int utc_offset_min;
};

const OverlayRow* find_row(const OverlayView& ov, Role role) {
  for (const auto& row : ov.rows) {
    if (row.assessment.role == role) return &row;
  }
  return nullptr;
}

bool in_pot(PinKind kind) {
  return kind == PinKind::Plant || kind == PinKind::Soil;
}

std::string room_name(const Config& c, const std::string& id) {
  for (const Room& r : c.rooms) {
    if (r.id == id) return r.name;
  }
  return id;
}

struct Stat {
  std::string label;
  std::string value;
  std::uint32_t colour = 0;
};

Stat stat_of(const OverlayRow* row, Role role, PinKind kind) {
  Stat s;
  s.label = ui::role_label(role, kind);
  if (row == nullptr) {
    s.value = "none";
    s.colour = theme::kTextMuted;
  } else if (row->assessment.freshness == Freshness::Fresh && row->assessment.value) {
    s.value = ui::format_value(role, *row->assessment.value);
    const Severity sev = row->assessment.severity;
    s.colour = (sev == Severity::Warn || sev == Severity::Danger) ? ui::severity_colour(sev)
                                                                  : theme::kTextPrimary;
  } else {
    s.value = "no data";
    s.colour = theme::kStale;
  }
  return s;
}

// What screen.cpp's overlay_of() computes, as plain data.
struct Detail {
  const Pin* pin = nullptr;
  std::string title, room, seen;
  bool pot = false;
  bool stale = false;
  std::string verdict;
  std::uint32_t status_colour = theme::kTextSecondary;
  int ring_permille = -1;
  int bar_permille = -1;
  int happy_lo = -1, happy_hi = -1;
  std::vector<Stat> stats;
  ViewModel vm;  // with the overlay open and the graphs at this layout's column count
};

Detail detail_for(const Ctx& c, const std::string& pin_id, int columns) {
  Detail d;
  UiState st{c.layer, pin_id};
  build_view_model(
      c.config, *c.readings, c.now, st, d.vm,
      HistorySource{c.history, static_cast<std::size_t>(columns), c.utc_offset_min * 60});
  if (!d.vm.overlay) {
    std::cerr << "hearthmap-mockup: no pin " << pin_id << "\n";
    std::exit(1);
  }
  const OverlayView& ov = *d.vm.overlay;
  const Pin& pin = c.config.pins[ov.pin_index];
  d.pin = &pin;
  d.title = pin.name;
  d.room = room_name(c.config, pin.room_id);
  d.pot = in_pot(pin.kind);
  const OverlayRow* prow = find_row(ov, primary_role(pin.kind));
  d.seen = "never seen";
  if (prow != nullptr && prow->last_updated) d.seen = ui::format_seen(c.now - *prow->last_updated);
  const bool fresh = prow != nullptr && prow->assessment.freshness == Freshness::Fresh &&
                     prow->assessment.value.has_value();
  d.stale = !fresh;
  if (d.pot) {
    if (prow != nullptr) {
      d.verdict = ui::thirst_verdict(prow->assessment);
      d.status_colour = ui::severity_colour(prow->assessment.severity);
      if (fresh) {
        d.ring_permille = ui::ring_permille(*prow->assessment.value);
        d.bar_permille = 1000 - std::min(1000, std::max(0, static_cast<int>(std::lround(
                                                               *prow->assessment.value * 1000.0))));
      }
      if (prow->assessment.band) {
        d.happy_lo = ui::moisture_percent(prow->assessment.band->comfort_max);
        d.happy_hi = ui::moisture_percent(prow->assessment.band->comfort_min);
      }
    }
    for (Role r : {Role::Temperature, Role::Humidity, Role::Battery}) {
      d.stats.push_back(stat_of(find_row(ov, r), r, pin.kind));
    }
  } else {
    for (const auto& row : ov.rows) d.stats.push_back(stat_of(&row, row.assessment.role, pin.kind));
  }
  return d;
}

std::string history_value(Role role, int hundredths) {
  if (role == Role::Moisture) return std::to_string((hundredths + 50) / 100) + "%";
  return ui::format_value(role, hundredths / 100.0);
}

// The disc: the plant's photo (or a plain sensor's dot) inside its moisture ring.
void disc(const Ctx& c, lv_obj_t* parent, const Detail& d, int x, int y, int r) {
  lv_obj_t* face = rect(parent, x, y, 2 * r, 2 * r, d.pot ? theme::kPlantDisc : theme::kTabInactive,
                        LV_RADIUS_CIRCLE);
  lv_obj_set_style_clip_corner(face, true, 0);
  if (!d.pot) {
    circle(face, r, r, r / 4, d.stale ? theme::kStale : theme::kTextPrimary, LV_OPA_COVER);
    return;
  }
  const lv_image_dsc_t* photo =
      (c.photos != nullptr && d.pin->photo) ? c.photos->plant_photo(*d.pin->photo) : nullptr;
  if (photo != nullptr) {
    lv_obj_t* img = lv_image_create(face);
    lv_obj_remove_style_all(img);
    lv_image_set_src(img, photo);
    const int inner = 2 * r - 12;
    lv_image_set_scale(img, static_cast<std::uint32_t>(256 * inner / photo->header.w));
    lv_obj_center(img);
  }
  lv_obj_t* arc = lv_arc_create(parent);
  lv_obj_remove_style_all(arc);
  lv_obj_set_pos(arc, x, y);
  lv_obj_set_size(arc, 2 * r, 2 * r);
  lv_arc_set_rotation(arc, 270);
  lv_arc_set_bg_angles(arc, 0, 360);
  lv_arc_set_range(arc, 0, 1000);
  lv_arc_set_value(arc, d.ring_permille < 0 ? 0 : d.ring_permille);
  const int rw = r >= 48 ? 7 : 6;
  lv_obj_set_style_arc_width(arc, rw, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, hex(theme::kTrack), LV_PART_MAIN);
  lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, rw, LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(arc, hex(d.status_colour), LV_PART_INDICATOR);
  lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_INDICATOR);
}

// The moisture row: label and verdict, the bar with its happy range, dry / happy / wet.
// Returns the height used.
int moisture_block(const Ctx& c, lv_obj_t* p, const Detail& d, int x, int y, int w) {
  label(p, c.f.px20, theme::kTextPrimary, "Soil moisture", x, y + 4);
  lv_obj_t* v = label(p, c.f.px24, d.status_colour, d.verdict, 0, y);
  right_at(v, x + w);
  const int bar_y = y + 34;
  constexpr int kBarH = 18;
  lv_obj_t* track = rect(p, x, bar_y, w, kBarH, theme::kTrack, kBarH / 2);
  lv_obj_set_style_clip_corner(track, true, 0);
  if (d.happy_lo >= 0) {
    rect(track, w * d.happy_lo / 100, 0, w * (d.happy_hi - d.happy_lo) / 100, kBarH, theme::kOk, 0,
         theme::kHappyRangeOpa);
  }
  if (d.bar_permille >= 0) {
    rect(track, 0, 0, std::max(kBarH, w * d.bar_permille / 1000), kBarH, d.status_colour,
         kBarH / 2);
  }
  const int t_y = bar_y + kBarH + 6;
  label(p, c.f.px20, theme::kTextSecondary, "dry", x, t_y);
  lv_obj_t* wet = label(p, c.f.px20, theme::kTextSecondary, "wet", 0, t_y);
  right_at(wet, x + w);
  if (d.happy_lo >= 0) {
    lv_obj_t* h = label(
        p, c.f.px20, theme::kTextSecondary,
        "happy " + std::to_string(d.happy_lo) + " to " + std::to_string(d.happy_hi) + "%", 0, t_y);
    lv_obj_set_x(h, x + (w - width_of(h)) / 2);
  }
  return t_y + 24 - y;
}

// Stats as rows: label left, value right. Returns the height used.
int stat_rows(const Ctx& c, lv_obj_t* p, const Detail& d, int x, int y, int w, int row_h) {
  int yy = y;
  for (const Stat& s : d.stats) {
    label(p, c.f.px20, theme::kTextSecondary, s.label, x, yy + 2);
    lv_obj_t* v = label(p, c.f.px22, s.colour, s.value, 0, yy);
    right_at(v, x + w);
    yy += row_h;
  }
  return yy - y;
}

// Stats as columns: label over value. Returns the height used.
int stat_columns(const Ctx& c, lv_obj_t* p, const Detail& d, int x, int y, int w, int cols,
                 const lv_font_t* value_font) {
  int rows = 0;
  for (std::size_t i = 0; i < d.stats.size(); ++i) {
    const int col = static_cast<int>(i) % cols;
    const int row = static_cast<int>(i) / cols;
    rows = row + 1;
    const int cx = x + col * (w / cols);
    lv_obj_t* l = label(p, c.f.px20, theme::kTextSecondary, d.stats[i].label, cx, y + row * 56);
    single_line(l, w / cols - 8, c.f.px20);
    label(p, value_font, d.stats[i].colour, d.stats[i].value, cx, y + row * 56 + 24);
  }
  return rows * 56;
}

std::deque<std::vector<std::uint16_t>> g_pixels;
std::deque<lv_image_dsc_t> g_dscs;

lv_obj_t* rgb565_image(lv_obj_t* parent, std::vector<std::uint16_t> px, int x, int y, int w,
                       int h) {
  g_pixels.push_back(std::move(px));
  g_dscs.emplace_back();
  detail::fill_image_dsc(g_dscs.back(), LV_COLOR_FORMAT_RGB565, static_cast<std::uint32_t>(w),
                         static_cast<std::uint32_t>(h), 2U, g_pixels.back().data());
  lv_obj_t* img = lv_image_create(parent);
  lv_obj_remove_style_all(img);
  lv_image_set_src(img, &g_dscs.back());
  lv_obj_set_pos(img, x, y);
  return img;
}

struct GraphOpts {
  int image_w = 0;  // the image; the plot is image_w - 16 columns
  int image_h = 0;
  bool main = true;            // main style (3 px line, low/high dots) or second (2 px)
  bool axis = true;            // -7d, weekday letters, now
  bool scale_in_plot = false;  // scale values over the plot's left edge (no gutter)
  int gutter_right = 0;        // with a gutter: the scale labels' right edge (parent coords)
};

// One graph image at (x, y) with its scale labels and, for the main graph, the time axis
// under it. Returns the height used below y (image + axis).
int graph(const Ctx& c, lv_obj_t* p, const HistoryView& h, int x, int y, const GraphOpts& o) {
  if (!h.available) {
    rect(p, x, y, o.image_w, o.image_h, theme::kCard);
    lv_obj_t* n = label(p, c.f.px20, theme::kTextMuted, "No history yet", 0, 0);
    lv_obj_set_pos(n, x + (o.image_w - width_of(n)) / 2, y + o.image_h / 2 - 12);
    return o.image_h;
  }
  std::vector<std::uint16_t> px(static_cast<std::size_t>(o.image_w * o.image_h));
  detail::GraphStyle style;
  if (!o.main) {
    style.line_px = 2;
    style.markers = false;
    style.latest_radius = 4;
  }
  detail::render_graph(h, px.data(), o.image_w, o.image_h, style);
  std::cerr << "graph " << (o.main ? "main" : "second") << ": image " << o.image_w << " x "
            << o.image_h << " at (" << x << ", " << y << ") in its parent, " << h.columns.size()
            << " columns\n";
  rgb565_image(p, std::move(px), x, y, o.image_w, o.image_h);

  const std::string hi = history_value(h.role, h.scale_max);
  const std::string lo = history_value(h.role, h.scale_min);
  const int line_h = lv_font_get_line_height(c.f.px20);
  if (o.scale_in_plot) {
    // A short second graph has no room for them over the line: its low and high on the title
    // line stand in.
    for (int k = 0; o.main && k < 2; ++k) {
      lv_obj_t* l = label(p, c.f.px20, theme::kTextSecondary, k == 0 ? hi : lo, 0, 0);
      lv_obj_set_style_bg_color(l, hex(theme::kCard), 0);
      lv_obj_set_style_bg_opa(l, 210, 0);
      lv_obj_set_style_pad_hor(l, 4, 0);
      lv_obj_set_style_radius(l, 4, 0);
      lv_obj_set_pos(l, x + detail::kGraphMargin, k == 0 ? y + 2 : y + o.image_h - line_h - 2);
    }
  } else {
    lv_obj_t* l1 = label(p, c.f.px20, theme::kTextMuted, hi, 0, y - 2);
    right_at(l1, o.gutter_right);
    lv_obj_t* l2 = label(p, c.f.px20, theme::kTextMuted, lo, 0, y + o.image_h + 2 - line_h);
    right_at(l2, o.gutter_right);
  }
  if (!o.axis) return o.image_h;

  const int axis_y = y + o.image_h + 4;
  lv_obj_t* start = label(p, c.f.px20, theme::kTextMuted, "-7d", x + detail::kGraphMargin, axis_y);
  lv_obj_t* now =
      label(p, c.f.px20, theme::kTextPrimary, "now " + history_value(h.role, h.latest), 0, axis_y);
  right_at(now, x + o.image_w - detail::kGraphMargin);
  static const char* const kLetters[7] = {"M", "T", "W", "T", "F", "S", "S"};
  const int left_end = lv_obj_get_x(start) + width_of(start) + 8;
  const int right_start = lv_obj_get_x(now) - 8;
  for (std::size_t k = 0; k < h.day_ticks; ++k) {
    int day = 0;
    if (h.day_ticks > 1) {
      const std::size_t j = k + 1 < h.day_ticks ? k : k - 1;
      day = h.day_tick_columns[j + 1] - h.day_tick_columns[j];
    }
    const int cx = x + detail::kGraphMargin + h.day_tick_columns[k] + day / 2;
    if (cx - 8 < left_end || cx + 8 > right_start) continue;
    lv_obj_t* l =
        label(p, c.f.px20, theme::kTextMuted, kLetters[h.day_tick_weekdays[k] % 7], 0, axis_y);
    lv_obj_set_x(l, cx - width_of(l) / 2);
  }
  return o.image_h + 4 + line_h;
}

std::string range_text(const HistoryView& h, bool with_now) {
  if (!h.available) return {};
  std::string s =
      "low " + history_value(h.role, h.low) + "   high " + history_value(h.role, h.high);
  if (with_now) s += "   now " + history_value(h.role, h.latest);
  return s;
}

std::string graph_title(const HistoryView& h, const Pin& pin) {
  const Role r = h.kept ? h.role : primary_role(pin.kind);
  return r == Role::Moisture ? std::string("Soil moisture") : ui::role_label(r, pin.kind);
}

lv_obj_t* card(lv_obj_t* parent, int x, int y, int w, int h, bool stroke) {
  lv_obj_t* k = rect(parent, x, y, w, h, theme::kCard, stroke ? 12 : 0);
  if (stroke) {
    lv_obj_set_style_border_width(k, 2, 0);
    lv_obj_set_style_border_color(k, hex(theme::kCardStroke), 0);
  }
  return k;
}

// ---- (a) sidebar ------------------------------------------------------------------------------

// The HUD column's rectangle on the 1280 x 800 example: right of the map region (920) to the
// screen's edge, under the top bar. The card sits 8 px inside it.
constexpr int kSideX = 920;
constexpr int kSideY = 64;
constexpr int kSideW = 1280 - kSideX;  // 360
constexpr int kSideH = 800 - kSideY;   // 736
constexpr int kCardX = kSideX + 8;     // 928
constexpr int kCardY = kSideY + 8;     // 72
constexpr int kCardW = kSideW - 16;    // 344
constexpr int kCardH = kSideH - 16;    // 720
constexpr int kPad = 16;
// The graph images span the card less 8 px each side (their own 8 px margin makes it 16 to the
// plot), at x 936, on the 8 px grid: 328 px wide, so 312 plot columns.
constexpr int kSideGraphX = 8;
constexpr int kSideGraphW = kCardW - 16;  // 328

void back_header(const Ctx& c, lv_obj_t* k, int thirsty) {
  lv_obj_t* pill = rect(k, 10, 10, kCardW - 20, 48, theme::kTabInactive, 24);
  label(pill, c.f.px22, theme::kTextPrimary, std::string(LV_SYMBOL_LEFT) + "  Thirsty plants", 18,
        11);
  if (thirsty > 0) {
    lv_obj_t* n = label(pill, c.f.px22, theme::kDanger, std::to_string(thirsty), 0, 11);
    right_at(n, kCardW - 20 - 20);
  }
}

void title_block(const Ctx& c, lv_obj_t* k, const Detail& d, int y, int r) {
  disc(c, k, d, kPad, y, r);
  const int tx = kPad + 2 * r + 16;
  lv_obj_t* t = label(k, c.f.px30, theme::kTextPrimary, d.title, tx, y + 4);
  single_line(t, kCardW - tx - kPad, c.f.px30);
  lv_obj_t* rm = label(k, c.f.px20, theme::kTextSecondary, d.room, tx, y + 44);
  single_line(rm, kCardW - tx - kPad, c.f.px20);
  label(k, c.f.px20, theme::kTextMuted, d.seen, tx, y + 70);
}

void build_sidebar(const Ctx& c, lv_obj_t* scr, const std::string& pin_id, int thirsty) {
  const int columns = kSideGraphW - 2 * detail::kGraphMargin;  // 312
  const Detail d = detail_for(c, pin_id, columns);
  rect(scr, kSideX, kSideY, kSideW, kSideH, theme::kBackground);  // hides the HUD under it
  lv_obj_t* k = card(scr, kCardX, kCardY, kCardW, kCardH, true);
  back_header(c, k, thirsty);
  constexpr int kDiscR = 48;
  title_block(c, k, d, 72, kDiscR);
  int y = 72 + 2 * kDiscR + 14;  // 182
  const int inner = kCardW - 2 * kPad;
  if (d.pot) {
    y += moisture_block(c, k, d, kPad, y, inner) + 12;
  }
  y += stat_rows(c, k, d, kPad, y, inner, 30) + 10;
  rect(k, kPad, y, inner, 1, theme::kTrack);
  y += 10;

  const HistoryView& a = d.vm.overlay_history[0];
  const HistoryView& b = d.vm.overlay_history[1];
  const int bottom = kCardH - 12;
  const int line = 26;
  GraphOpts oa;
  oa.image_w = kSideGraphW;
  oa.scale_in_plot = true;
  // Title, then range, then image, axis.
  label(k, c.f.px20, theme::kTextSecondary, graph_title(a, *d.pin) + ", 7 days", kPad, y);
  y += line;
  label(k, c.f.px20, theme::kTextMuted, range_text(a, false), kPad, y);
  y += line + 4;
  if (!b.kept) {
    oa.image_h = (bottom - y - 28) / theme::kTileAlign * theme::kTileAlign;
    graph(c, k, a, kSideGraphX, y, oa);
    return;
  }
  // Two graphs: the second gets its title + range on one line, and ~40 % of the height.
  const int avail = bottom - y - 28 /*axis*/ - 10 - line - 4;
  oa.image_h = (avail * 6 / 10) / theme::kTileAlign * theme::kTileAlign;
  y += graph(c, k, a, kSideGraphX, y, oa) + 10;
  lv_obj_t* bt = label(k, c.f.px20, theme::kTextSecondary, graph_title(b, *d.pin), kPad, y);
  (void)bt;
  lv_obj_t* br = label(k, c.f.px20, theme::kTextMuted, range_text(b, false), 0, y);
  right_at(br, kCardW - kPad);
  y += line + 4;
  GraphOpts ob = oa;
  ob.main = false;
  ob.axis = false;
  ob.image_h = (bottom - y) / theme::kTileAlign * theme::kTileAlign;
  graph(c, k, b, kSideGraphX, y, ob);
}

// ---- (b) takeover, 1280 x 800 -------------------------------------------------------------------

void close_button(const Ctx& c, lv_obj_t* k, int x, int y, int size) {
  lv_obj_t* b = rect(k, x, y, size, size, theme::kTabInactive, LV_RADIUS_CIRCLE);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, hex(theme::kCardStroke), 0);
  lv_obj_t* l = label(b, size >= 60 ? c.f.px28 : c.f.px24, theme::kTextPrimary, LV_SYMBOL_CLOSE);
  lv_obj_center(l);
}

void build_takeover(const Ctx& c, lv_obj_t* scr, const std::string& pin_id) {
  // Right half: the graphs, with a left gutter for the scale values (as today's card).
  constexpr int kImgX = 496;                             // on the 8 px grid
  constexpr int kImgW = 1240 - kImgX;                    // 744
  const int columns = kImgW - 2 * detail::kGraphMargin;  // 728
  const Detail d = detail_for(c, pin_id, columns);
  lv_obj_t* k = card(scr, 0, 0, 1280, 800, false);
  close_button(c, k, 1280 - 24 - 64, 16, 64);

  // Left column, 40 .. 400.
  constexpr int kLeftX = 40;
  constexpr int kLeftW = 360;
  constexpr int kDiscR = 64;
  disc(c, k, d, kLeftX, 40, kDiscR);
  const int tx = kLeftX + 2 * kDiscR + 24;
  lv_obj_t* t = label(k, c.f.px34, theme::kTextPrimary, d.title, tx, 52);
  single_line(t, 1280 - 24 - 64 - 24 - tx, c.f.px34);
  label(k, c.f.px20, theme::kTextSecondary, d.room + "   " + d.seen, tx, 100);
  int y = 40 + 2 * kDiscR + 32;  // 200
  if (d.pot) y += moisture_block(c, k, d, kLeftX, y, kLeftW) + 28;
  y += stat_rows(c, k, d, kLeftX, y, kLeftW, 40);

  const HistoryView& a = d.vm.overlay_history[0];
  const HistoryView& b = d.vm.overlay_history[1];
  int gy = 200;
  label(k, c.f.px20, theme::kTextSecondary, graph_title(a, *d.pin) + ", 7 days", kImgX + 8, gy);
  lv_obj_t* ra = label(k, c.f.px20, theme::kTextMuted, range_text(a, false), 0, gy);
  right_at(ra, kImgX + kImgW - 8);
  gy += 32;
  GraphOpts oa;
  oa.image_w = kImgW;
  oa.gutter_right = kImgX - 6;
  const int bottom = 800 - 32;
  if (!b.kept) {
    oa.image_h = (bottom - gy - 28) / theme::kTileAlign * theme::kTileAlign;
    graph(c, k, a, kImgX, gy, oa);
    return;
  }
  const int avail = bottom - gy - 28 - 20 - 32;
  oa.image_h = (avail * 65 / 100) / theme::kTileAlign * theme::kTileAlign;
  gy += graph(c, k, a, kImgX, gy, oa) + 20;
  label(k, c.f.px20, theme::kTextSecondary, graph_title(b, *d.pin), kImgX + 8, gy);
  lv_obj_t* rb = label(k, c.f.px20, theme::kTextMuted, range_text(b, true), 0, gy);
  right_at(rb, kImgX + kImgW - 8);
  gy += 32;
  GraphOpts ob = oa;
  ob.main = false;
  ob.axis = false;
  ob.image_h = (bottom - gy) / theme::kTileAlign * theme::kTileAlign;
  graph(c, k, b, kImgX, gy, ob);
}

// ---- (b') takeover on a 480 x 480 canvas ------------------------------------------------------

void build_takeover_small(const Ctx& c, lv_obj_t* scr, const std::string& pin_id) {
  constexpr int S = 480;
  constexpr int kImgX = 8;
  constexpr int kImgW = S - 16;  // 464, plot 448 columns
  const Detail d = detail_for(c, pin_id, kImgW - 2 * detail::kGraphMargin);
  lv_obj_t* k = card(scr, 0, 0, S, S, false);
  lv_obj_set_style_clip_corner(k, true, 0);
  constexpr int kBtn = 56;
  close_button(c, k, S - 12 - kBtn, 12, kBtn);
  constexpr int kDiscR = 36;
  disc(c, k, d, 16, 12, kDiscR);
  const int tx = 16 + 2 * kDiscR + 14;
  lv_obj_t* t = label(k, c.f.px30, theme::kTextPrimary, d.title, tx, 14);
  single_line(t, S - 12 - kBtn - 10 - tx, c.f.px30);
  lv_obj_t* sub = label(k, c.f.px20, theme::kTextSecondary, d.room + "   " + d.seen, tx, 52);
  single_line(sub, S - 12 - kBtn - 10 - tx, c.f.px20);
  int y = 12 + 2 * kDiscR + 12;  // 96
  if (d.pot) y += moisture_block(c, k, d, 16, y, S - 32) + 10;
  y += stat_columns(c, k, d, 16, y, S - 32, 3, c.f.px22) + 2;

  const HistoryView& a = d.vm.overlay_history[0];
  const HistoryView& b = d.vm.overlay_history[1];
  label(k, c.f.px20, theme::kTextSecondary, b.kept ? graph_title(a, *d.pin) : "7 days", 16, y);
  lv_obj_t* ra = label(k, c.f.px20, theme::kTextMuted, range_text(a, false), 0, y);
  right_at(ra, S - 16);
  y += 28;
  GraphOpts oa;
  oa.image_w = kImgW;
  oa.scale_in_plot = true;
  const int bottom = S - 8;
  if (!b.kept) {
    oa.image_h = (bottom - y - 26) / theme::kTileAlign * theme::kTileAlign;
    graph(c, k, a, kImgX, y, oa);
    return;
  }
  const int avail = bottom - y - 26 - 6 - 28;
  oa.image_h = (avail * 6 / 10) / theme::kTileAlign * theme::kTileAlign;
  y += graph(c, k, a, kImgX, y, oa) + 6;
  label(k, c.f.px20, theme::kTextSecondary, graph_title(b, *d.pin), 16, y);
  lv_obj_t* rb = label(k, c.f.px20, theme::kTextMuted, range_text(b, false), 0, y);
  right_at(rb, S - 16);
  y += 28;
  GraphOpts ob = oa;
  ob.main = false;
  ob.axis = false;
  ob.image_h = (bottom - y) / theme::kTileAlign * theme::kTileAlign;
  graph(c, k, b, kImgX, y, ob);
}

// ---- marks --------------------------------------------------------------------------------------

struct MarkCase {
  Mark mark;
  const char* plain_pin;  // not pulsing
  const char* pulse_pin;  // pulsing (danger on the soil layer in thirsty-many)
  const char* name;
};

const MarkCase kMarkCases[3] = {
    {Mark::Outline, "plant_snake", "plant_basil", "(i) outline on the pin"},
    {Mark::Brackets, "plant_fiddle", "plant_lavender", "(ii) corner brackets"},
    {Mark::Caret, "plant_fern", "soil_planter", "(iii) caret above"},
};

std::optional<std::size_t> pin_index(const Config& c, const std::string& id) {
  for (std::size_t i = 0; i < c.pins.size(); ++i) {
    if (c.pins[i].id == id) return i;
  }
  return std::nullopt;
}

CanvasPoint pin_at(const ViewModel& vm, std::size_t idx) {
  for (const PinView& p : vm.pins) {
    if (p.pin_index == idx) return p.position;
  }
  return {};
}

void mark_pin(const Config& c, const ViewModel& vm, lv_obj_t* scr, Mark m, const std::string& id) {
  const auto idx = pin_index(c, id);
  if (!idx) {
    std::cerr << "hearthmap-mockup: no pin " << id << "\n";
    std::exit(1);
  }
  const CanvasPoint at = pin_at(vm, *idx);
  draw_mark(scr, m, static_cast<int>(std::lround(at.x)), static_cast<int>(std::lround(at.y)),
            pin_radius(c.pins[*idx].kind));
}

// ---- output -------------------------------------------------------------------------------------

std::optional<std::string> slurp(const std::string& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::nullopt;
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::optional<Layer> parse_layer(const std::string& s) {
  if (s == "temperature") return Layer::Temperature;
  if (s == "humidity") return Layer::Humidity;
  if (s == "soil") return Layer::Soil;
  if (s == "air") return Layer::Air;
  return std::nullopt;
}

class FullRenderPresenter final : public ui::Presenter {
 public:
  bool present(int, int, const ui::View565&) override { return true; }
};

bool write_crop(const std::string& out, const std::vector<std::uint16_t>& fb, int fb_w, int x0,
                int y0, int w, int h) {
  std::vector<std::uint16_t> crop(static_cast<std::size_t>(w * h));
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      crop[static_cast<std::size_t>(y * w + x)] =
          fb[static_cast<std::size_t>((y0 + y) * fb_w + (x0 + x))];
    }
  }
  const std::string err = host::write_png(
      out, host::from_rgb565(crop, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h)));
  if (!err.empty()) std::cerr << "hearthmap-mockup: " << out << ": " << err << "\n";
  return err.empty();
}

int usage(const char* msg) {
  std::cerr << "hearthmap-mockup: " << msg << "\n"
            << "usage: hearthmap-mockup --config <json> --readings <json> --out <png>\n"
            << "         --mode sidebar|takeover|takeover-small|marks [--pin <id>]\n"
            << "         [--layer L] [--mark none|outline|brackets|caret] [--photos <dir>]\n"
            << "         [--time-ms N] [--zoom-out <png>]\n";
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string config_path, readings_path, out_path, photos_dir, mode, pin, zoom_out;
  std::optional<Layer> layer;
  Mark mark = Mark::Brackets;
  long time_ms = 400;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (i + 1 >= argc) return usage(("missing value for " + a).c_str());
    const std::string v = argv[++i];
    if (a == "--config") {
      config_path = v;
    } else if (a == "--readings") {
      readings_path = v;
    } else if (a == "--out") {
      out_path = v;
    } else if (a == "--photos") {
      photos_dir = v;
    } else if (a == "--mode") {
      mode = v;
    } else if (a == "--pin") {
      pin = v;
    } else if (a == "--zoom-out") {
      zoom_out = v;
    } else if (a == "--layer") {
      layer = parse_layer(v);
      if (!layer) return usage("bad --layer");
    } else if (a == "--mark") {
      const auto m = parse_mark(v);
      if (!m) return usage("bad --mark");
      mark = *m;
    } else if (a == "--time-ms") {
      time_ms = std::strtol(v.c_str(), nullptr, 10);
    } else {
      return usage(("unknown option " + a).c_str());
    }
  }
  if (config_path.empty() || readings_path.empty() || out_path.empty() || mode.empty()) {
    return usage("--config, --readings, --out and --mode are required");
  }
  if (mode != "marks" && pin.empty()) return usage("--pin is required for this mode");

  const auto config_text = slurp(config_path);
  if (!config_text) return usage("cannot read config");
  const ConfigLoadResult loaded = host::JsonConfigSource(*config_text).load();
  if (!loaded.config) return usage("config refused");
  const auto readings_text = slurp(readings_path);
  if (!readings_text) return usage("cannot read readings");
  const host::ReadingsLoadResult rl = host::parse_readings(*readings_text);
  if (!rl.fixture) return usage(rl.error.c_str());

  const Config& config = *loaded.config;
  host::HeadlessDisplay display(config.canvas.width, config.canvas.height);
  std::unique_ptr<host::DirectoryPhotos> photos;
  if (!photos_dir.empty()) photos = std::make_unique<host::DirectoryPhotos>(photos_dir);
  host::App app(display.screen(), config, rl.fixture->readings, rl.fixture->now, 0, photos.get(),
                host::kPanelPulseMemory);
  if (!rl.fixture->history.empty()) app.seed_history(rl.fixture->history);
  if (layer) app.set_layer(*layer);
  display.run_timers();

  const Ctx ctx{config,
                ui::builtin_fonts(),
                rl.fixture->now,
                photos.get(),
                &app.history(),
                &rl.fixture->readings,
                app.view_model().active_layer,
                0};
  lv_obj_t* scr = display.screen();
  const ViewModel& vm = app.view_model();
  const int thirsty = static_cast<int>(vm.hud.items.size() + vm.hud.overflow);

  if (mode == "sidebar") {
    mark_pin(config, vm, scr, mark, pin);
    build_sidebar(ctx, scr, pin, thirsty);
  } else if (mode == "takeover") {
    build_takeover(ctx, scr, pin);
  } else if (mode == "takeover-small") {
    // A 480 x 480 area at the canvas' origin; the rest is cropped away when written.
    build_takeover_small(ctx, scr, pin);
  } else if (mode == "marks") {
    for (const MarkCase& mc : kMarkCases) {
      mark_pin(config, vm, scr, mc.mark, mc.plain_pin);
      mark_pin(config, vm, scr, mc.mark, mc.pulse_pin);
    }
  } else {
    return usage("unknown --mode");
  }

  app.screen().set_frames_deferred(true);
  display.set_time_ms(static_cast<std::uint32_t>(time_ms));
  display.run_timers();
  FullRenderPresenter presenter;
  app.screen().show_due_frames(presenter);
  display.render();

  const auto& fb = display.framebuffer();
  const int fw = display.width();
  if (mode == "takeover-small") {
    if (!write_crop(out_path, fb, fw, 0, 0, 480, 480)) return 1;
  } else if (!write_crop(out_path, fb, fw, 0, 0, fw, display.height())) {
    return 1;
  }

  if (mode == "marks" && !zoom_out.empty()) {
    // Close-ups, labelled: columns are the three looks, rows a still pin then a pulsing one,
    // each a 168 px square around the pin (moved inside the canvas at its edges), pixel-doubled,
    // laid out on a second frame drawn over the first.
    constexpr int kCrop = 168;
    constexpr int kCell = 2 * kCrop;
    constexpr int kLeft = 120;
    constexpr int kGapX = 20;
    constexpr int kTop = 56;
    constexpr int kGapY = 24;
    // Each pulsing pin's ring has its own phase, so each pulsing close-up is taken at a moment
    // that pin's ring is near its widest (still visible: it fades to nothing at 52 px).
    const std::uint32_t pulse_ms[3] = {1300, 1300, 520};
    std::vector<std::vector<std::uint16_t>> cells;
    for (int row = 0; row < 2; ++row) {
      for (int col = 0; col < 3; ++col) {
        if (row == 1) {
          display.set_time_ms(pulse_ms[col]);
          display.run_timers();
          app.screen().show_due_frames(presenter);
          display.render();
        }
        const char* id = row == 0 ? kMarkCases[col].plain_pin : kMarkCases[col].pulse_pin;
        const CanvasPoint at = pin_at(vm, *pin_index(config, id));
        int x0 = static_cast<int>(std::lround(at.x)) - kCrop / 2;
        int y0 = static_cast<int>(std::lround(at.y)) - kCrop / 2;
        x0 = std::clamp(x0, 0, fw - kCrop);
        y0 = std::clamp(y0, 0, display.height() - kCrop);
        std::vector<std::uint16_t> cell(static_cast<std::size_t>(kCell * kCell));
        for (int y = 0; y < kCell; ++y) {
          for (int x = 0; x < kCell; ++x) {
            cell[static_cast<std::size_t>(y * kCell + x)] =
                fb[static_cast<std::size_t>((y0 + y / 2) * fw + x0 + x / 2)];
          }
        }
        cells.push_back(std::move(cell));
      }
    }
    lv_obj_t* sheet = rect(scr, 0, 0, fw, display.height(), theme::kBackground);
    for (int col = 0; col < 3; ++col) {
      label(sheet, ctx.f.px22, theme::kTextPrimary, kMarkCases[col].name,
            kLeft + col * (kCell + kGapX), 18);
    }
    label(sheet, ctx.f.px22, theme::kTextSecondary, "still", 24, kTop + kCell / 2 - 12);
    label(sheet, ctx.f.px22, theme::kTextSecondary, "pulsing", 24,
          kTop + kCell + kGapY + kCell / 2 - 12);
    for (int row = 0; row < 2; ++row) {
      for (int col = 0; col < 3; ++col) {
        lv_obj_t* img =
            rgb565_image(sheet, std::move(cells[static_cast<std::size_t>(row * 3 + col)]),
                         kLeft + col * (kCell + kGapX), kTop + row * (kCell + kGapY), kCell, kCell);
        lv_obj_set_style_outline_width(img, 2, 0);
        lv_obj_set_style_outline_color(img, hex(theme::kCardStroke), 0);
        lv_obj_set_style_outline_opa(img, LV_OPA_COVER, 0);
      }
    }
    display.render();
    if (!write_crop(zoom_out, display.framebuffer(), fw, 0, 0, fw, display.height())) return 1;
  }
  return 0;
}
