#include "hearthmap/ui/screen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "hearthmap/geometry.h"
#include "hearthmap/ui/detail_layout.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/theme.h"
#include "image_util.h"
#include "map_bake.h"
#include "pulse_layer.h"
#include "sparkline.h"
// The cover-check result is only writable through LVGL's private struct
// (detail::opaque_image_cover_cb). The root of the LVGL tree is on the include path in both builds
// (the host's CMake, and LVGL's own ESP-IDF component description).
#include "lvgl_private.h"

namespace hearthmap::ui {

namespace {

using detail::LeafImage;

// ---- geometry of the spec ------------------------------------------------------------------

constexpr int kPlainDotRadius = 7;
constexpr int kPlainDotBorder = 3;
constexpr int kPlantRadius = 22;
constexpr int kPinRingWidth = 6;
// Pulses are pre-rendered sprites (D-053, pulse_layer.h).
constexpr std::size_t kDefaultBakeMemory = 4U * 1024U * 1024U;
constexpr std::int32_t kPinOverflow = 140;  // how far a pin's value pill and badge may reach
// The heat image's strips (D-052), and how fast they come back after it caught up.
constexpr std::int32_t kHeatStrips = 16;
constexpr std::uint32_t kRevealStepMs = 30;
constexpr int kBadgeW = 28;
constexpr int kHudTextWidth = 146;  // card 328 - text x 84 - "100%" at 28 px - margins
constexpr int kPillMaxWidth = 120;  // room labels keep clear of a value pill this wide
constexpr int kLabelInsetLeft = 12;
constexpr int kLabelInsetRight = 8;
constexpr int kLabelInsetTop = 8;
constexpr int kHudBottomMargin = 12;
constexpr int kBadgeH = 25;
constexpr int kHudDiscRadius = 26;
constexpr int kHudTitleHeight = 40;
// The detail panel (D-083): positions come from layout_detail() (detail_layout.h).
/// The photo every detail disc is cut from: the largest disc (the wide takeover's 128 px), which
/// the build generates (the codegen's PHOTO_SIZES); a smaller disc is a scaled copy made once
/// per photo, since the panel cannot scale an RGB565 image (D-039).
constexpr int kOverlayDiscRadius = 64;
constexpr std::size_t kMaxStats = 6;

// The detail's layout for `shape` on this config's canvas (D-083).
DetailLayout layout_for(const Config& c, const DetailShape& shape) {
  return layout_detail(detail_placement(c), c.canvas.width, c.canvas.height, shape);
}

lv_color_t hex(std::uint32_t c) {
  return lv_color_hex(c);
}

lv_coord_t px(double v) {
  return static_cast<lv_coord_t>(std::lround(v));
}

bool in_pot(PinKind kind) {
  return kind == PinKind::Plant || kind == PinKind::Soil;
}

Role role_for_layer(Layer layer) {
  switch (layer) {
    case Layer::Temperature: return Role::Temperature;
    case Layer::Humidity: return Role::Humidity;
    case Layer::Soil: return Role::Moisture;
    case Layer::Air: return Role::Co2;
  }
  return Role::Temperature;
}

// A plain object with no theme styling, not clickable, not scrollable.
lv_obj_t* make_box(lv_obj_t* parent) {
  lv_obj_t* o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_clickable(o, false);
  lv_obj_set_scrollable(o, false);
  lv_obj_set_click_focusable(o, false);
  return o;
}

// Let `obj`'s children draw up to `px` beyond its edges. In LVGL 9.6 overflow_visible alone
// clips children to the parent's extended draw area, which is 0 unless someone sets it.
void ext_draw_cb(lv_event_t* e) {
  lv_event_set_ext_draw_size(
      e, static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(lv_event_get_user_data(e))));
}

void allow_overflow(lv_obj_t* obj, std::int32_t px) {
  lv_obj_set_overflow_visible(obj, true);
  lv_obj_add_event_cb(obj, ext_draw_cb, LV_EVENT_REFR_EXT_DRAW_SIZE,
                      reinterpret_cast<void*>(static_cast<std::intptr_t>(px)));
  lv_obj_refresh_ext_draw_size(obj);
}

lv_obj_t* make_label(lv_obj_t* parent, const lv_font_t* font, std::uint32_t colour) {
  lv_obj_t* l = lv_label_create(parent);
  lv_obj_remove_style_all(l);
  lv_obj_set_clickable(l, false);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, hex(colour), 0);
  lv_label_set_text(l, "");
  return l;
}

// One line, `width` wide, ellipsis at the end. A DOTS label with content height wraps instead,
// so the height is pinned to one line of `font`.
void single_line(lv_obj_t* label, std::int32_t width, const lv_font_t* font) {
  lv_obj_set_size(label, width, lv_font_get_line_height(font));
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
}

lv_obj_t* make_circle(lv_obj_t* parent, int radius, std::uint32_t fill) {
  lv_obj_t* o = make_box(parent);
  lv_obj_set_size(o, 2 * radius, 2 * radius);
  lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(o, hex(fill), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  return o;
}

// The warn/danger badge: a filled triangle with "!" in it, drawn on demand, with a dark rim so
// it stays visible on heat of its own colour.
void badge_draw_cb(lv_event_t* e) {
  lv_obj_t* obj = lv_event_get_current_target_obj(e);
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t a;
  lv_obj_get_coords(obj, &a);
  lv_draw_triangle_dsc_t d;
  lv_draw_triangle_dsc_init(&d);
  const std::int32_t mid = (a.x1 + a.x2 + 1) / 2;
  d.p[0].x = mid;
  d.p[0].y = a.y1;
  d.p[1].x = a.x2;
  d.p[1].y = a.y2;
  d.p[2].x = a.x1;
  d.p[2].y = a.y2;
  d.color = lv_color_hex(theme::current().keyline);
  d.opa = LV_OPA_COVER;
  lv_draw_triangle(layer, &d);
  d.p[0].y = a.y1 + 4;
  d.p[1].x = a.x2 - 3;
  d.p[1].y = a.y2 - 2;
  d.p[2].x = a.x1 + 3;
  d.p[2].y = a.y2 - 2;
  d.color = lv_obj_get_style_bg_color(obj, LV_PART_MAIN);
  lv_draw_triangle(layer, &d);
}

// The detail's two icons, drawn rather than taken from a font: the built-in Montserrat's glyph
// set is ASCII plus the degree sign, so it has neither "‹" nor "×". Drawn, the panel and the host
// draw the same lines (D-083).
// A point from integers: lv_point_precise_t's fields are int32_t, or float with LV_USE_FLOAT=1,
// where a braced {int, int} is a narrowing error.
lv_point_precise_t precise_point(std::int32_t x, std::int32_t y) {
  lv_point_precise_t p;
  p.x = static_cast<lv_value_precise_t>(x);
  p.y = static_cast<lv_value_precise_t>(y);
  return p;
}

// The back chevron: an open "<" in the object's area, its stroke kTextPrimary.
void chevron_draw_cb(lv_event_t* e) {
  lv_obj_t* obj = lv_event_get_current_target_obj(e);
  lv_area_t a;
  lv_obj_get_coords(obj, &a);
  lv_draw_line_dsc_t d;
  lv_draw_line_dsc_init(&d);
  d.color = lv_color_hex(theme::current().text_primary);
  d.opa = LV_OPA_COVER;
  d.width = 3;
  d.round_start = 1;
  d.round_end = 1;
  const std::int32_t mid = (a.y1 + a.y2) / 2;
  const std::int32_t half = (a.y2 - a.y1) / 2;
  d.p1 = precise_point(a.x1 + 2 + half, a.y1 + 2);
  d.p2 = precise_point(a.x1 + 2, mid);
  lv_draw_line(lv_event_get_layer(e), &d);
  d.p1 = precise_point(a.x1 + 2 + half, a.y2 - 2);
  lv_draw_line(lv_event_get_layer(e), &d);
}

// The close cross: two diagonals across the object's area, inset 2 px.
void cross_draw_cb(lv_event_t* e) {
  lv_obj_t* obj = lv_event_get_current_target_obj(e);
  lv_area_t a;
  lv_obj_get_coords(obj, &a);
  lv_draw_line_dsc_t d;
  lv_draw_line_dsc_init(&d);
  d.color = lv_color_hex(theme::current().text_primary);
  d.opa = LV_OPA_COVER;
  d.width = 4;
  d.round_start = 1;
  d.round_end = 1;
  d.p1 = precise_point(a.x1 + 2, a.y1 + 2);
  d.p2 = precise_point(a.x2 - 2, a.y2 - 2);
  lv_draw_line(lv_event_get_layer(e), &d);
  d.p1 = precise_point(a.x2 - 2, a.y1 + 2);
  d.p2 = precise_point(a.x1 + 2, a.y2 - 2);
  lv_draw_line(lv_event_get_layer(e), &d);
}

// ---- what each widget shows, for diffing ----------------------------------------------------

struct PinLook {
  bool dim = false;
  bool stale = false;
  std::string value_text;
  std::uint32_t value_colour = 0;
  Severity badge = Severity::Ok;  // Ok: no badge
  bool pulse = false;
  int ring_permille = -1;  // -1: no arc
  std::uint32_t ring_colour = 0;
  bool operator==(const PinLook& o) const {
    return dim == o.dim && stale == o.stale && value_text == o.value_text &&
           value_colour == o.value_colour && badge == o.badge && pulse == o.pulse &&
           ring_permille == o.ring_permille && ring_colour == o.ring_colour;
  }
  bool operator!=(const PinLook& o) const { return !(*this == o); }
};

struct HudLook {
  struct Item {
    std::size_t pin = 0;
    int percent = 0;
    int permille = 0;
    std::uint32_t colour = 0;
    bool operator==(const Item& o) const {
      return pin == o.pin && percent == o.percent && permille == o.permille && colour == o.colour;
    }
  };
  std::vector<Item> items;
  std::size_t overflow = 0;
  bool operator==(const HudLook& o) const { return items == o.items && overflow == o.overflow; }
};

struct StatLook {
  std::string label;
  std::string value;
  std::uint32_t colour = 0;
  bool operator==(const StatLook& o) const {
    return label == o.label && value == o.value && colour == o.colour;
  }
};

struct OverlayLook {
  bool open = false;
  std::size_t pin = 0;
  std::string title;
  std::string room;
  std::string seen;         ///< empty: no seen time (re-stamped readings, D-046)
  std::size_t thirsty = 0;  ///< the back pill's count (the HUD's, D-083)
  bool pot = false;
  bool stale = false;
  int ring_permille = -1;
  std::uint32_t status_colour = 0;
  std::string verdict;
  int bar_permille = -1;  // -1: no fill
  int happy_lo = -1;      // moisture percent; -1: no happy range
  int happy_hi = -1;
  std::vector<StatLook> stats;
  bool soil_rule = false;  ///< a pot under the plateau soil rule: the note's line (D-086)
  SoilNote soil_note{};
  int feedback = -1;  ///< FeedbackPhase while the button is offered; -1: no button
  bool operator==(const OverlayLook& o) const {
    return open == o.open && pin == o.pin && title == o.title && room == o.room && seen == o.seen &&
           thirsty == o.thirsty && pot == o.pot && stale == o.stale &&
           ring_permille == o.ring_permille && status_colour == o.status_colour &&
           verdict == o.verdict && bar_permille == o.bar_permille && happy_lo == o.happy_lo &&
           happy_hi == o.happy_hi && stats == o.stats && soil_rule == o.soil_rule &&
           soil_note == o.soil_note && feedback == o.feedback;
  }
};

// A plant disc with its moisture ring: used on the map, in HUD cards and in the detail.
struct Disc {
  lv_obj_t* holder = nullptr;  // 2r x 2r
  lv_obj_t* face = nullptr;    // the clipped circle
  lv_obj_t* image = nullptr;
  lv_obj_t* ring = nullptr;
};

Disc make_disc(lv_obj_t* parent, int radius, int ring_width) {
  Disc d;
  d.holder = make_box(parent);
  lv_obj_set_size(d.holder, 2 * radius, 2 * radius);
  d.face = make_circle(d.holder, radius, theme::current().plant_disc);
  lv_obj_set_style_clip_corner(d.face, true, 0);
  d.image = lv_image_create(d.face);
  lv_obj_remove_style_all(d.image);
  lv_obj_set_clickable(d.image, false);
  lv_obj_set_size(d.image, 2 * radius, 2 * radius);
  lv_obj_center(d.image);
  d.ring = lv_arc_create(d.holder);
  lv_obj_remove_style_all(d.ring);
  lv_obj_set_clickable(d.ring, false);
  lv_obj_set_size(d.ring, 2 * radius, 2 * radius);
  lv_arc_set_rotation(d.ring, 270);
  lv_arc_set_bg_angles(d.ring, 0, 360);
  lv_arc_set_range(d.ring, 0, 1000);
  lv_arc_set_value(d.ring, 0);
  lv_obj_set_style_arc_width(d.ring, ring_width, LV_PART_MAIN);
  lv_obj_set_style_arc_color(d.ring, hex(theme::current().track), LV_PART_MAIN);
  lv_obj_set_style_arc_opa(d.ring, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_arc_width(d.ring, ring_width, LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(d.ring, true, LV_PART_INDICATOR);
  lv_obj_set_style_arc_opa(d.ring, LV_OPA_COVER, LV_PART_INDICATOR);
  return d;
}

}  // namespace

// ------------------------------------------------------------------------------------------------

struct Screen::Impl {
  const Config& config;
  ScreenDeps deps;
  ScreenWidgets w;
  std::size_t writes = 0;

  LeafImage pin_leaf{30, theme::current().leaf};
  LeafImage pin_leaf_stale{30, theme::current().leaf_stale};
  LeafImage hud_leaf{36, theme::current().leaf};
  LeafImage hud_leaf_stale{36, theme::current().leaf_stale};
  // The detail (D-083): where it goes, fixed by the config, and its layout for the pin shown.
  DetailPlacement placement = detail_placement(config);
  DetailLayout layout = layout_for(config, DetailShape{true, 3, false});
  std::optional<DetailShape> placed_shape;
  // The placeholder leaf at the detail disc's size: the 128 px disc's 88 px leaf, scaled.
  LeafImage overlay_leaf{layout.disc.w * 88 / 128, theme::current().leaf};
  LeafImage overlay_leaf_stale{layout.disc.w * 88 / 128, theme::current().leaf_stale};

  std::vector<std::vector<lv_point_precise_t>> room_points;
  BulkPtr<detail::PulseLayer> pulses;  // bulk storage, like everything sized by pixels (D-064)
  PulseMode pulse_mode = PulseMode::Animated;
  // The present table's side (D-082): the display whose invalidations revoke pieces, and the
  // batch planner's working memory, sized once with the table.
  lv_display_t* table_display = nullptr;
  std::uint32_t planned_membership = 0;
  bool planned = false;
  std::uint32_t last_batches = 0;
  /// The map's display position when the pulse layer was built: the pieces' positions are taken
  /// from it. show_due_frames() admits nothing once the map is elsewhere (the parent moved).
  lv_point_t map_at_build{};
  bool own_invalidation = false;  ///< inside invalidate_own(): it revokes and thaws nothing
  /// The detail was shown at the last show_due_frames(): its opening and closing are seen there.
  bool detail_was_open = false;
  /// A takeover is open: the map is not on screen (set_map_suspended()).
  bool map_suspended = false;

  /// A takeover covers the whole canvas while it is open, so nothing under it is drawn, checked,
  /// pushed, built or invalidated (D-083): everything but the card is hidden (LVGL then
  /// invalidates and draws none of it, whatever changes there), and the pulse layer is suspended
  /// (no frame chosen, nothing captured, composed or adopted, a job out on the worker asked to
  /// stop). The present table is revoked here, so the player pushes nothing from the moment the
  /// takeover opens. This is the takeover's own guarantee: the card's invalidation also revokes
  /// (D-082's display callbacks), but only if LVGL sends an event for it, which depends on the
  /// render mode and on invalidation being enabled (an earlier version relied on it and was
  /// wrong in FULL mode until on_refr_request()). Closing shows the rest again and resumes the
  /// pulses at the frame the clock says; each piece is checked and admitted afresh.
  void set_map_suspended(bool suspend) {
    if (suspend == map_suspended) return;
    map_suspended = suspend;
    if (suspend && deps.present_table != nullptr) deps.present_table->revoke_all();
    if (pulses) pulses->set_suspended(suspend);
    lv_obj_set_hidden(w.base, suspend);
    count();
  }

  /// Has LVGL draw a piece's own image, without that invalidation revoking or thawing anything:
  /// it lies inside that piece, which no other piece shares, and a frozen or refused piece must
  /// stay so through its own repaint (D-082). A render of it still revokes admitted pieces
  /// LVGL joins into it (on_render_start()).
  void invalidate_own(lv_obj_t* image) {
    own_invalidation = true;
    lv_obj_invalidate(image);
    own_invalidation = false;
  }

  /// The detail's opening and closing, seen by show_due_frames() (D-082, "Covered pieces"; the
  /// freeze rule, kept as the safety net for anything of the detail's that reaches a pulse
  /// piece). Opening: every piece its tree touches is revoked, admitted or refused, so its next
  /// frame freezes it (its own invalidation revokes only what meets its box; a draw margin may
  /// reach past that). Closing: every frozen piece thaws, so its next frame is checked and
  /// admitted at the frame the clock says. A sidebar lies beside the map and touches no piece.
  void follow_detail(PresentTable& table) {
    const bool open = w.detail != nullptr && !lv_obj_is_hidden(w.detail);
    if (open == detail_was_open) return;
    detail_was_open = open;
    if (!open) {
      table.thaw_frozen();
      return;
    }
    for (std::size_t s = 0; s < table.slots(); ++s) {
      PlanRect r;
      if (!table.watched(s, &r) || table.frozen(s)) continue;
      if (reaches_into(w.detail, lv_area_t{r.x, r.y, r.x + r.w - 1, r.y + r.h - 1})) {
        table.revoke(s);
      }
    }
  }
  BulkBuffer<PlanRect> plan_rects;
  BulkBuffer<std::uint32_t> plan_slots;
  BulkBuffer<PlannedBatch> plan_out;
  BulkBuffer<AnimBatch> plan_batches_out;
  BulkBuffer<std::uint32_t> plan_slot_list;
  lv_obj_t* press_marker = nullptr;
  struct RoundPhoto {
    BulkBuffer<std::uint16_t> px;
    lv_image_dsc_t dsc{};
  };
  std::map<std::string, BulkPtr<RoundPhoto>, std::less<>> round_photos;
  BulkPtr<detail::MapBake> bake;
  std::vector<lv_obj_t*> walls;
  std::optional<bool> objects_baked;

  std::vector<Disc> pin_disc;  // per pin; holder == nullptr for plain pins
  std::vector<lv_obj_t*> pin_dot;
  std::vector<Disc> hud_disc;
  Disc overlay_disc;
  lv_obj_t* overlay_dot_face = nullptr;
  lv_obj_t* overlay_dot = nullptr;
  lv_obj_t* overlay_bar_fill = nullptr;
  lv_obj_t* overlay_bar_happy = nullptr;
  lv_obj_t* overlay_stats = nullptr;
  /// One history graph (D-081): its widgets, its pixels and what they show. The pixels come from
  /// the memory port, taken the first time the graph is shown and kept.
  struct Graph {
    lv_obj_t* title = nullptr;
    lv_obj_t* range = nullptr;
    lv_obj_t* scale_hi = nullptr;
    lv_obj_t* scale_lo = nullptr;
    // What each label shows; nullopt: unknown (after a re-placement), so the next write always
    // lands. An empty string is a real state (a cleared label), never the "unknown" marker.
    std::optional<std::string> scale_hi_text;
    std::optional<std::string> scale_lo_text;
    lv_obj_t* image = nullptr;
    lv_obj_t* none = nullptr;
    int max_h = 0;  ///< the buffer's rows
    int h = 0;      ///< rows shown now
    detail::GraphStyle style;
    BulkBuffer<std::uint16_t> px;
    BulkBuffer<std::int16_t> cols;
    lv_image_dsc_t dsc{};
    bool drawn = false;  ///< px shows `shown` at height h
    HistoryView shown;   ///< everything but the columns (those are in `cols`)
    const char* none_text = nullptr;
    std::optional<std::string> title_text;
    std::optional<std::string> range_text;
    bool range_own_line = false;  ///< the range has a line of its own (else: right on the title's)
    std::optional<bool> visible;  ///< title shown at all
  };
  Graph graph_a;
  Graph graph_b;
  std::optional<std::string> now_text;
  /// Shown letters' x; -1: hidden; kDayUnknown: not known (after a re-placement), so the next
  /// update writes it whichever it is.
  static constexpr std::int16_t kDayUnknown = -2;
  std::array<std::int16_t, kHistoryMaxDayTicks> day_x{};
  std::array<std::uint8_t, kHistoryMaxDayTicks> day_wd{};
  std::optional<bool> axis_shown;
  std::optional<std::tuple<bool, int, bool>> graph_layout;  ///< (pot, stat rows, second shown)
  /// The card's top-left in canvas coordinates (the graphs' 8 px grid is the canvas').
  int card_y = 0;
  int card_x = 0;
  lv_obj_t* detail_label = nullptr;  ///< the back pill's "Thirsty plants"
  lv_obj_t* thirst_track = nullptr;
  lv_obj_t* thirst_label = nullptr;  ///< "Soil moisture", or "Moisture" beside a long verdict
  int graph_w = 0;        ///< both graph images' width (the layout's, the same in every shape)
  int graph_columns = 0;  ///< the columns asked of core (HistorySource::columns)
  lv_obj_t* detail_divider = nullptr;
  lv_obj_t* tabs_box = nullptr;
  lv_obj_t* hud_title = nullptr;

  // Previous shown state. Empty optionals mean "never shown": the first update writes all.
  std::optional<std::string> clock_text;
  std::optional<std::string> summary_text;
  std::optional<bool> summary_offline;
  std::optional<bool> heat_dimmed;
  /// The heat image is drawn as kHeatStrips horizontal image objects over slices of the
  /// embedder's buffer (D-052). While the image is behind the active layer every strip is
  /// hidden, so the map shows the background under the walls, labels and pins (a cheap fill, no
  /// image); when it catches up the strips come back one per timer tick, so the new image is
  /// revealed in bands rather than in one long refresh.
  const lv_image_dsc_t* heat_src = nullptr;
  const void* heat_data = nullptr;        ///< heat_src->data the strips point into
  std::vector<lv_image_dsc_t> strip_dsc;  // sized once: the strips keep pointers
  std::vector<lv_obj_t*> heat_strips;
  lv_timer_t* reveal_timer = nullptr;
  std::optional<std::vector<Layer>> tab_layers;
  std::optional<Layer> tab_active;
  std::vector<std::optional<Severity>> room_pulse;
  std::vector<std::optional<PinLook>> pin_look;
  std::optional<HudLook> hud_look;
  std::optional<OverlayLook> overlay_look;
  std::vector<std::string> hud_pin_ids;  // per card, for TapHudItem
  std::map<std::string, const lv_image_dsc_t*, std::less<>> photo_cache;
  /// Pre-sized photos by (photo id, disc diameter), where the provider has them.
  std::map<std::pair<std::string, int>, const lv_image_dsc_t*> sized_photo_cache;

  Impl(lv_obj_t* parent, const Config& cfg, const lv_image_dsc_t* heat, ScreenDeps d)
      : config(cfg), deps(std::move(d)) {
    load_photos();
    build_root(parent);
    build_top_bar();
    build_map(heat);
    build_hud();
    build_overlay();
  }

  // ---- event plumbing -------------------------------------------------------------------------

  void send(const UiEvent& e) const {
    if (deps.sink != nullptr) deps.sink->on_ui_event(e);
  }

  /// What a touch becomes is core's decision (route_touch(), D-013 as amended by D-083): the
  /// widgets only say what was touched, and whether the detail is open is what was last shown.
  void touched(const Touch& t) const {
    const bool open = overlay_look.has_value() && overlay_look->open;
    if (const std::optional<UiEvent> e = route_touch(placement, open, t)) send(*e);
  }

  static Impl* self(lv_event_t* e) { return static_cast<Impl*>(lv_event_get_user_data(e)); }

  static void on_map_click(lv_event_t* e) {
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    // Display coordinates -> canvas: the root sits at its parent's origin, wherever that is.
    lv_area_t root;
    lv_obj_get_coords(self(e)->w.root, &root);
    p.x -= root.x1;
    p.y -= root.y1;
    self(e)->touched(Touch::map(CanvasPoint{static_cast<double>(p.x), static_cast<double>(p.y)}));
  }

  // A press on a pin is acknowledged at once by a ring around it (D-056), drawn in the next
  // refresh, before the tap's event has been applied: core's hit_test() says which pin.
  static void on_map_press(lv_event_t* e) {
    Impl* s = self(e);
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr || s->press_marker == nullptr) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t root;
    lv_obj_get_coords(s->w.root, &root);
    const HitResult hit = hit_test(s->config, CanvasPoint{static_cast<double>(p.x - root.x1),
                                                          static_cast<double>(p.y - root.y1)});
    if (hit.kind != HitResult::Kind::Pin || hit.index >= s->config.pins.size()) return;
    const lv_point_precise_t c = s->map_px(s->config.pins[hit.index].position);
    const std::int32_t r = in_pot(s->config.pins[hit.index].kind)
                               ? kPlantRadius + 6
                               : kPlainDotRadius + kPlainDotBorder + 6;
    lv_obj_set_size(s->press_marker, 2 * r, 2 * r);
    lv_obj_set_pos(s->press_marker, static_cast<std::int32_t>(c.x) - r,
                   static_cast<std::int32_t>(c.y) - r);
    lv_obj_set_hidden(s->press_marker, false);
  }

  static void on_map_release(lv_event_t* e) {
    Impl* s = self(e);
    if (s->press_marker != nullptr) lv_obj_set_hidden(s->press_marker, true);
  }

  static void on_tab_click(lv_event_t* e) {
    auto* obj = lv_event_get_current_target_obj(e);
    const auto layer =
        static_cast<Layer>(reinterpret_cast<std::uintptr_t>(lv_obj_get_user_data(obj)));
    self(e)->touched(Touch::layer_tab(layer));
  }

  static void on_hud_click(lv_event_t* e) {
    Impl* s = self(e);
    auto* obj = lv_event_get_current_target_obj(e);
    const auto i = reinterpret_cast<std::uintptr_t>(lv_obj_get_user_data(obj));
    if (i < s->hud_pin_ids.size() && !s->hud_pin_ids[i].empty()) {
      s->touched(Touch::hud_row(s->hud_pin_ids[i]));
    }
  }

  static void on_detail_close_click(lv_event_t* e) { self(e)->touched(Touch::detail_close()); }
  static void on_detail_body_click(lv_event_t* e) { self(e)->touched(Touch::detail_body()); }
  static void on_detail_feedback_click(lv_event_t* e) {
    self(e)->touched(Touch::detail_feedback());
  }

  // ---- construction ---------------------------------------------------------------------------

  // LVGL frees the tree with its parent: if the embedder deletes the parent first, forget every
  // widget so update() and ~Screen() never touch freed objects, and stop the pulse clock.
  static void on_root_deleted(lv_event_t* e) {
    Impl* s = self(e);
    s->stop_table_events();
    s->w = ScreenWidgets{};
    if (s->pulses) s->pulses->forget_objects();
    s->press_marker = nullptr;
    if (s->bake) s->bake->forget_objects();
    s->heat_strips.clear();
    s->stop_reveal_timer();
  }

  ~Impl() {
    stop_reveal_timer();
    stop_table_events();
  }

  // Any LVGL invalidation touching an admitted piece revokes it: whatever changed may now cover
  // it, and LVGL's coming refresh draws that area (D-082). Registered after the embedder's
  // rounder, so the area is the rounded one LVGL repaints.
  static void on_invalidate(lv_event_t* e) {
    auto* s = static_cast<Impl*>(lv_event_get_user_data(e));
    const auto* a = static_cast<const lv_area_t*>(lv_event_get_param(e));
    // The Screen's own repaint of a frozen or refused piece (invalidate_own()) changes nothing
    // over anything: it lies inside that piece's image, which no other piece shares.
    if (s->own_invalidation) return;
    if (s->deps.present_table != nullptr && a != nullptr) {
      s->deps.present_table->revoke_area(a->x1, a->y1, a->x2, a->y2, 0);
    }
  }

  // In LVGL's FULL render mode (ESPHome's `lvgl: full_refresh: true`) lv_inv_area() sends no
  // LV_EVENT_INVALIDATE_AREA: it queues the whole screen and sends LV_EVENT_REFR_REQUEST. There
  // every invalidation repaints everything, so it is taken as an invalidation of the whole
  // screen, and every rule on_invalidate() carries holds in both modes: revocation at the
  // invalidation (not only at the render), refusals cleared, frozen pieces thawed. LVGL also
  // sends REFR_REQUEST when a layout is marked dirty, with nothing invalidated; revoking then
  // too only costs checks, never a push over something new. In PARTIAL and DIRECT modes
  // on_invalidate() has the area, and this does nothing.
  static void on_refr_request(lv_event_t* e) {
    auto* s = static_cast<Impl*>(lv_event_get_user_data(e));
    lv_display_t* d = s->table_display;
    if (s->own_invalidation || s->deps.present_table == nullptr || d == nullptr) return;
    if (d->render_mode != LV_DISPLAY_RENDER_MODE_FULL) return;
    s->deps.present_table->revoke_area(0, 0, lv_display_get_horizontal_resolution(d) - 1,
                                       lv_display_get_vertical_resolution(d) - 1, 0);
  }

  // LVGL joins neighbouring invalidated areas before it renders, so a refresh can repaint an
  // admitted piece that no single invalidation touched, from LVGL's own frame; and a push landing
  // between that render and its flush would be overwritten by it. So every area the refresh is
  // about to render revokes what it covers, here, after the join and before any drawing (D-082).
  static void on_render_start(lv_event_t* e) {
    auto* s = static_cast<Impl*>(lv_event_get_user_data(e));
    lv_display_t* d = s->table_display;
    if (s->deps.present_table == nullptr || d == nullptr) return;
    for (std::uint32_t i = 0; i < d->inv_p; ++i) {
      if (d->inv_area_joined[i] != 0U) continue;
      const lv_area_t& a = d->inv_areas[i];
      s->deps.present_table->revoke_rendered(a.x1, a.y1, a.x2, a.y2);
    }
  }

  // The table, the planner's buffers and the three display callbacks that revoke pieces, all or
  // nothing: without any one a piece could stay admitted under a repaint (D-082).
  void start_table() {
    PresentTable* table = deps.present_table;
    if (table == nullptr || !pulses) return;
    const std::size_t slots = pulses->present_slots();
    bool ok = slots != 0 && table->reserve(slots, slots) && plan_rects.resize(slots) &&
              plan_slots.resize(slots) && plan_out.resize(slots) &&
              plan_batches_out.resize(slots) && plan_slot_list.resize(slots);
    lv_display_t* disp = lv_obj_get_display(w.root);
    if (ok) {
      ok = lv_display_add_event_cb(disp, on_invalidate, LV_EVENT_INVALIDATE_AREA, this) != nullptr;
      ok = ok &&
           lv_display_add_event_cb(disp, on_render_start, LV_EVENT_RENDER_START, this) != nullptr;
      ok = ok &&
           lv_display_add_event_cb(disp, on_refr_request, LV_EVENT_REFR_REQUEST, this) != nullptr;
      if (!ok) {
        lv_display_remove_event_cb_with_user_data(disp, on_invalidate, this);
        lv_display_remove_event_cb_with_user_data(disp, on_render_start, this);
        lv_display_remove_event_cb_with_user_data(disp, on_refr_request, this);
      }
    }
    if (!ok) {
      // Refused (the memory port, or LVGL's allocator): frames are checked one by one, as
      // before. The table is left empty (no slots), so the embedder starts no player over it,
      // and one it kept from an earlier Screen copies nothing from it (FramePlayer::snapshot());
      // the planner gives back what it took.
      table->release();
      plan_rects.release();
      plan_slots.release();
      plan_out.release();
      plan_batches_out.release();
      plan_slot_list.release();
      deps.present_table = nullptr;
      return;
    }
    pulses->set_present_table(table);
    table_display = disp;
  }

  void stop_table_events() {
    if (table_display == nullptr) return;
    lv_display_remove_event_cb_with_user_data(table_display, on_invalidate, this);
    lv_display_remove_event_cb_with_user_data(table_display, on_render_start, this);
    lv_display_remove_event_cb_with_user_data(table_display, on_refr_request, this);
    table_display = nullptr;
  }

  // Batches over the admitted pieces (D-082): those changing frame together (the same frame
  // time) are planned together; a batch is kept only with two or more pieces and no holes, so
  // every pixel it pushes is an admitted piece's own (holes would need LVGL to render what lies
  // between the pieces on this thread: declined, D-082).
  std::uint32_t replan(PresentTable& table, const Presenter& presenter) {
    planned = true;
    planned_membership = table.membership();
    const std::size_t max_px = presenter.max_block_px();
    std::size_t nb = 0, nslots = 0;
    if (max_px > 0) {
      std::uint32_t times[4] = {};
      std::size_t ntimes = 0;
      for (std::size_t s = 0; s < table.slots(); ++s) {
        if (!table.published(s)) continue;
        const std::uint32_t fm = table.piece(s).frame_ms;
        bool known = false;
        for (std::size_t i = 0; i < ntimes; ++i) known = known || times[i] == fm;
        if (!known && ntimes < 4) times[ntimes++] = fm;
      }
      for (std::size_t ti = 0; ti < ntimes; ++ti) {
        std::size_t n = 0;
        for (std::size_t s = 0; s < table.slots() && n < plan_rects.size(); ++s) {
          if (!table.published(s) || table.piece(s).frame_ms != times[ti]) continue;
          const AnimPiece& p = table.piece(s);
          plan_rects[n] = PlanRect{p.x, p.y, p.w, p.h};
          plan_slots[n++] = static_cast<std::uint32_t>(s);
        }
        const std::size_t made =
            plan_batches(plan_rects.data(), n, max_px, 0, plan_out.data(), plan_out.size());
        for (std::size_t b = 0; b < made && nb < plan_batches_out.size(); ++b) {
          const PlannedBatch& pb = plan_out[b];
          if (pb.member_count < 2 || pb.hole_count != 0) continue;
          if (nslots + pb.member_count > plan_slot_list.size()) break;
          AnimBatch out;
          out.x = pb.box.x;
          out.y = pb.box.y;
          out.w = pb.box.w;
          out.h = pb.box.h;
          out.first = static_cast<std::uint32_t>(nslots);
          out.parts = static_cast<std::uint32_t>(pb.member_count);
          for (std::size_t m = 0; m < pb.member_count; ++m) {
            plan_slot_list[nslots++] = plan_slots[pb.members[m]];
          }
          plan_batches_out[nb++] = out;
        }
      }
    }
    table.set_batches(plan_batches_out.data(), nb, plan_slot_list.data(), nslots);
    last_batches = static_cast<std::uint32_t>(nb);
    return last_batches;
  }

  void build_root(lv_obj_t* parent) {
    w.root = make_box(parent);
    lv_obj_add_event_cb(w.root, on_root_deleted, LV_EVENT_DELETE, this);
    lv_obj_set_pos(w.root, 0, 0);
    lv_obj_set_size(w.root, config.canvas.width, config.canvas.height);
    lv_obj_set_style_bg_color(w.root, hex(theme::current().background), 0);
    lv_obj_set_style_bg_opa(w.root, LV_OPA_COVER, 0);
    // Everything but the detail panel: the top bar, the map and the HUD. A takeover hides it
    // while it is open, so nothing under it is invalidated or drawn (D-083).
    w.base = make_box(w.root);
    lv_obj_set_pos(w.base, 0, 0);
    lv_obj_set_size(w.base, config.canvas.width, config.canvas.height);
  }

  void build_top_bar() {
    w.clock = make_label(w.base, deps.fonts.px30, theme::current().text_primary);
    lv_obj_set_pos(w.clock, 24, 14);
    w.summary = make_label(w.base, deps.fonts.px22, theme::current().text_secondary);
    lv_obj_set_pos(w.summary, 24, 20);
    tabs_box = make_box(w.base);
    lv_obj_set_size(tabs_box, LV_SIZE_CONTENT, 44);
    lv_obj_set_flex_flow(tabs_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tabs_box, 12, 0);
    lv_obj_align(tabs_box, LV_ALIGN_TOP_RIGHT, -24, 10);
  }

  lv_point_precise_t map_px(MapPoint p) const {
    const CanvasRect& a = config.canvas.map_area;
    const CanvasPoint c = to_canvas(a, p);
    lv_point_precise_t out;
    out.x = px(c.x - a.x);
    out.y = px(c.y - a.y);
    return out;
  }

  // ---- room label layout (config only, so it never changes on update) ----------------------

  struct Box {
    std::int32_t x1, y1, x2, y2;
    bool hits(const Box& o) const { return x1 <= o.x2 && o.x1 <= x2 && y1 <= o.y2 && o.y1 <= y2; }
  };

  static std::int32_t text_width(const std::string& t, const lv_font_t* font) {
    lv_point_t sz;
    lv_text_get_size(&sz, t.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
  }

  // Map-pixel boxes a room label must not sit under: every pin's disc or dot, its badge, and for
  // plain pins the widest value pill they may show (kPillMaxWidth). Boxes are inclusive and
  // follow build_pin()'s geometry exactly.
  std::vector<Box> pin_obstacles() const {
    std::vector<Box> out;
    const std::int32_t pill_half = (lv_font_get_line_height(deps.fonts.px22) + 2) / 2;
    for (const Pin& pin : config.pins) {
      const lv_point_precise_t c = map_px(pin.position);
      if (in_pot(pin.kind)) {
        out.push_back(Box{c.x - kPlantRadius, c.y - kPlantRadius - kBadgeH / 2,
                          c.x + kPlantRadius + kBadgeW / 2, c.y + kPlantRadius});
      } else {
        constexpr std::int32_t r = kPlainDotRadius + kPlainDotBorder;
        out.push_back(Box{c.x - r, c.y - r, c.x + r, c.y + r});                       // dot
        out.push_back(Box{c.x - r + 2, c.y - r - kBadgeH - 8, c.x - r + 2 + kBadgeW,  // badge
                          c.y - r - 8});
        out.push_back(Box{c.x + r, c.y - pill_half, c.x + r + kPillMaxWidth,  // pill
                          c.y + pill_half});
      }
    }
    return out;
  }

  // Width-limited to the room (ellipsis), hidden when fewer than three characters would fit,
  // and placed in the first corner of the room's bounding box (top-left, top-right,
  // bottom-left, bottom-right) that lies inside the room and is clear of every pin. When no
  // corner is clear it stays top-left.
  void place_room_label(lv_obj_t* label, std::size_t r) {
    const Room& room = config.rooms[r];
    const lv_font_t* font = deps.fonts.px20;
    std::int32_t x1 = LV_COORD_MAX, y1 = LV_COORD_MAX, x2 = -LV_COORD_MAX, y2 = -LV_COORD_MAX;
    for (const auto& v : room.polygon) {
      const lv_point_precise_t p = map_px(v);
      x1 = std::min<std::int32_t>(x1, p.x);
      y1 = std::min<std::int32_t>(y1, p.y);
      x2 = std::max<std::int32_t>(x2, p.x);
      y2 = std::max<std::int32_t>(y2, p.y);
    }
    const std::int32_t full = text_width(room.name, font);
    // Narrow rooms get tighter insets before the name is shortened.
    std::int32_t inset_l = kLabelInsetLeft;
    std::int32_t inset_r = kLabelInsetRight;
    if ((x2 - x1) - inset_l - inset_r < full) {
      inset_l = 6;
      inset_r = 4;
    }
    const std::int32_t avail = (x2 - x1) - inset_l - inset_r;
    const std::int32_t least =
        room.name.size() <= 3 ? full : text_width(room.name.substr(0, 3) + "...", font);
    if (full > avail && avail < least) {
      lv_obj_set_hidden(label, true);
      return;
    }
    const std::int32_t lw = std::min(full, avail);
    const std::int32_t lh = lv_font_get_line_height(font);
    lv_obj_set_size(label, lw, lh);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);

    const std::int32_t left = x1 + inset_l;
    const std::int32_t right = x2 - inset_r - lw;
    const std::int32_t top = y1 + kLabelInsetTop;
    const std::int32_t bottom = y2 - kLabelInsetTop - lh;
    const Box candidates[] = {{left, top, left + lw - 1, top + lh - 1},
                              {right, top, right + lw - 1, top + lh - 1},
                              {left, bottom, left + lw - 1, bottom + lh - 1},
                              {right, bottom, right + lw - 1, bottom + lh - 1}};
    const std::vector<Box> obstacles = pin_obstacles();
    const CanvasRect& a = config.canvas.map_area;
    auto inside = [&](std::int32_t x, std::int32_t y) {
      return point_in_polygon(room.polygon, MapPoint{(x + 0.5) / a.width, (y + 0.5) / a.height});
    };
    Box chosen = candidates[0];
    for (const Box& b : candidates) {
      bool clear =
          inside(b.x1, b.y1) && inside(b.x2, b.y1) && inside(b.x1, b.y2) && inside(b.x2, b.y2);
      // The glyphs leave a couple of pixels of the line box empty: a touch there is not a hit.
      const Box ink{b.x1 + 2, b.y1 + 2, b.x2 - 2, b.y2 - 2};
      for (const Box& o : obstacles) clear = clear && !ink.hits(o);
      if (clear) {
        chosen = b;
        break;
      }
    }
    lv_obj_set_pos(label, chosen.x1, chosen.y1);
  }

  void build_map(const lv_image_dsc_t* heat) {
    const CanvasRect& a = config.canvas.map_area;
    w.map = make_box(w.base);
    lv_obj_set_pos(w.map, a.x, a.y);
    lv_obj_set_size(w.map, a.width, a.height);
    allow_overflow(w.map, 160);
    lv_obj_set_clickable(w.map, true);
    lv_obj_add_event_cb(w.map, on_map_click, LV_EVENT_CLICKED, this);
    lv_obj_add_event_cb(w.map, on_map_press, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(w.map, on_map_release, LV_EVENT_RELEASED, this);
    lv_obj_add_event_cb(w.map, on_map_release, LV_EVENT_PRESS_LOST, this);

    build_heat_strips(heat);

    // Walls (indoor rooms; the outdoor fill comes from the heat image). The pulse outlines are
    // sprites above the pins (build_pulses()).
    room_points.resize(config.rooms.size());
    for (std::size_t r = 0; r < config.rooms.size(); ++r) {
      auto& pts = room_points[r];
      for (const auto& v : config.rooms[r].polygon) pts.push_back(map_px(v));
      if (!pts.empty()) pts.push_back(pts.front());
    }
    for (std::size_t r = 0; r < config.rooms.size(); ++r) {
      if (config.rooms[r].outdoor) continue;
      lv_obj_t* wall = lv_line_create(w.map);
      lv_obj_remove_style_all(wall);
      lv_obj_set_clickable(wall, false);
      lv_line_set_points(wall, room_points[r].data(),
                         static_cast<std::uint32_t>(room_points[r].size()));
      lv_obj_set_style_line_width(wall, 2, 0);
      lv_obj_set_style_line_color(wall, hex(theme::current().wall), 0);
      lv_obj_set_style_line_opa(wall, LV_OPA_COVER, 0);
      walls.push_back(wall);
    }
    for (std::size_t r = 0; r < config.rooms.size(); ++r) {
      lv_obj_t* label = make_label(w.map, deps.fonts.px20, theme::current().text_secondary);
      lv_label_set_text(label, config.rooms[r].name.c_str());
      place_room_label(label, r);
      w.room_label.push_back(label);
    }
    room_pulse.assign(config.rooms.size(), std::nullopt);

    // The pins, then the pulse sprites above them (they compose the pins themselves).
    pin_disc.assign(config.pins.size(), Disc{});
    pin_dot.assign(config.pins.size(), nullptr);
    w.pin.assign(config.pins.size(), nullptr);
    w.pin_value.assign(config.pins.size(), nullptr);
    w.pin_badge.assign(config.pins.size(), nullptr);
    w.pin_ring.assign(config.pins.size(), nullptr);
    pin_look.assign(config.pins.size(), std::nullopt);
    for (std::size_t i = 0; i < config.pins.size(); ++i) build_pin(i);
    build_pulses();
    // Above the pulses: the press acknowledgement ring.
    press_marker = make_box(w.map);
    lv_obj_set_style_radius(press_marker, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(press_marker, 3, 0);
    lv_obj_set_style_border_color(press_marker, hex(theme::current().text_primary), 0);
    lv_obj_set_style_border_opa(press_marker, LV_OPA_COVER, 0);
    lv_obj_set_hidden(press_marker, true);
    // A press held while sprites are captured or the walls baked must not end up in either.
    if (pulses) pulses->hide_in_captures(press_marker);
    if (bake) bake->hide_too(press_marker);
  }

  /// The detail disc's photo at `d` px, cut round over the card colour, once per photo (D-056),
  /// so the disc needs no clipping mask; nullptr when the photo is not a square RGB565 image of
  /// at least `d` px. A smaller disc than the photo (the sidebar's 96 px from the 128 px photo)
  /// is an area-averaged copy, since the panel cannot scale an RGB565 image (D-039, D-083).
  const lv_image_dsc_t* rounded_overlay_photo(const Pin& pin, const lv_image_dsc_t* photo, int d) {
    if (photo == nullptr || !pin.photo.has_value() || photo->header.cf != LV_COLOR_FORMAT_RGB565 ||
        photo->header.w != photo->header.h || static_cast<int>(photo->header.w) < d || d <= 0 ||
        photo->data == nullptr)
      return nullptr;
    auto it = round_photos.find(*pin.photo);
    if (it != round_photos.end()) return &it->second->dsc;
    // Made on first opening, long after start-up: without memory for the holder or the cut copy
    // the disc shows the photo as it is (the caller's fallback), never an abort (D-064).
    auto round = try_make_bulk<RoundPhoto>();
    if (!round || !round->px.resize(static_cast<std::size_t>(d) * static_cast<std::size_t>(d)))
      return nullptr;
    const auto* src = reinterpret_cast<const std::uint16_t*>(photo->data);
    const int sw = static_cast<int>(photo->header.w);
    const std::size_t stride =
        photo->header.stride != 0 ? photo->header.stride / 2U : static_cast<std::size_t>(sw);
    const std::uint16_t card = rgb565(theme::current().card);
    const float rr = static_cast<float>(d) / 2.0f;
    for (int y = 0; y < d; ++y) {
      const int sy0 = y * sw / d;
      const int sy1 = std::max(sy0 + 1, (y + 1) * sw / d);
      for (int x = 0; x < d; ++x) {
        const int sx0 = x * sw / d;
        const int sx1 = std::max(sx0 + 1, (x + 1) * sw / d);
        // The mean of the source pixels under this one, per channel (exact at 1:1).
        std::uint32_t r = 0, g = 0, b = 0, n = 0;
        for (int sy = sy0; sy < sy1; ++sy) {
          for (int sx = sx0; sx < sx1; ++sx) {
            const std::uint16_t p =
                src[static_cast<std::size_t>(sy) * stride + static_cast<std::size_t>(sx)];
            r += (p >> 11U) & 0x1FU;
            g += (p >> 5U) & 0x3FU;
            b += p & 0x1FU;
            ++n;
          }
        }
        const auto mean = static_cast<std::uint16_t>((((r + n / 2) / n) << 11U) |
                                                     (((g + n / 2) / n) << 5U) | ((b + n / 2) / n));
        const float dx = static_cast<float>(x) + 0.5f - rr;
        const float dy = static_cast<float>(y) + 0.5f - rr;
        const float cov = std::min(1.0f, std::max(0.0f, rr - std::sqrt(dx * dx + dy * dy) + 0.5f));
        const std::size_t i =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(d) + static_cast<std::size_t>(x);
        round->px[i] = blend565(card, mean, static_cast<std::uint32_t>(cov * 255.0f + 0.5f));
      }
    }
    detail::fill_image_dsc(round->dsc, LV_COLOR_FORMAT_RGB565, static_cast<std::uint32_t>(d),
                           static_cast<std::uint32_t>(d), 2, round->px.data());
    const lv_image_dsc_t* out = &round->dsc;
    round_photos.emplace(*pin.photo, std::move(round));
    return out;
  }

  void build_pulses() {
    // Sprites and the bake capture in display coordinates: take the map's real position, which
    // differs from the canvas one when the embedder's parent is not at the display's origin.
    lv_obj_update_layout(w.root);
    lv_area_t map_coords;
    lv_obj_get_coords(w.map, &map_coords);
    CanvasRect a = config.canvas.map_area;
    a.x = map_coords.x1;
    a.y = map_coords.y1;
    map_at_build = lv_point_t{a.x, a.y};
    std::vector<lv_point_t> centres;
    for (const Pin& pin : config.pins) {
      const lv_point_precise_t c = map_px(pin.position);
      centres.push_back(lv_point_t{static_cast<std::int32_t>(c.x), static_cast<std::int32_t>(c.y)});
    }
    // Per pin, the layers its ring can pulse on (a binding that feeds an enabled layer, as the
    // view model decides on_active_layer): each layer's ring tiles are cut by those pins only.
    std::vector<std::uint8_t> pin_layers;
    for (const Pin& pin : config.pins) {
      std::uint8_t m = 0;
      for (const EntityBinding& b : pin.entities) {
        const std::optional<Layer> l = layer_of(b.role);
        if (l && config.layer(*l).enabled && feeds_layer(pin.kind, b.role)) {
          m = static_cast<std::uint8_t>(m | (1U << index_of(*l)));
        }
      }
      pin_layers.push_back(m);
    }
    detail::PulseBudget budget;
    if (deps.pulse_memory_bytes != 0) budget.memory_bytes = deps.pulse_memory_bytes;
    budget.micros = deps.micros;
    budget.min_divisor = deps.pulse_min_divisor;
    budget.worker = deps.worker;
    pulses = make_bulk<detail::PulseLayer>(
        w.map, lv_point_t{a.x, a.y}, lv_point_t{a.width, a.height}, room_points, centres, w.pin,
        budget,
        deps.sprite_composer != nullptr ? *deps.sprite_composer : detail::cpu_sprite_composer(),
        pin_layers);
    w.room_pulse = pulses->room_objects();
    w.pin_pulse = pulses->ring_objects();
    w.outline_pulse = pulses->outline_object();
    w.ring_pulse = pulses->ring_pieces_object();
    start_table();

    // The walls and room labels, baked into the heat image when memory allows (D-055).
    std::vector<lv_obj_t*> draw = walls;
    // Labels too narrow for their room were hidden by place_room_label(): not drawn, not baked.
    for (lv_obj_t* l : w.room_label) {
      if (!lv_obj_is_hidden(l)) draw.push_back(l);
    }
    std::vector<lv_obj_t*> hide{w.heat_image};
    for (lv_obj_t* p : w.pin) hide.push_back(p);
    hide.push_back(w.outline_pulse);
    hide.push_back(w.ring_pulse);
    const lv_area_t area{a.x, a.y, a.x + a.width - 1, a.y + a.height - 1};
    bake = make_bulk<detail::MapBake>(w.map, area, std::move(draw), std::move(hide));
    const std::size_t bake_budget =
        deps.bake_memory_bytes != 0 ? deps.bake_memory_bytes : kDefaultBakeMemory;
    if (bake->bytes_needed() <= bake_budget) bake->start();
  }

  void update_baked(bool baked) {
    if (!bake || objects_baked == baked) return;
    // Only an image that carries the bake may stand in for the wall and label objects.
    const bool hide = baked && bake->ready();
    bake->set_objects_hidden(hide);
    objects_baked = baked;
    count();
  }

  void build_heat_strips(const lv_image_dsc_t* heat) {
    w.heat_image = make_box(w.map);
    lv_obj_set_pos(w.heat_image, 0, 0);
    heat_src = heat;
    if (heat == nullptr || heat->data == nullptr) {
      lv_obj_set_size(w.heat_image, config.canvas.map_area.width, config.canvas.map_area.height);
      return;
    }
    const auto width = static_cast<std::int32_t>(heat->header.w);
    const auto height = static_cast<std::int32_t>(heat->header.h);
    const std::uint32_t stride = heat->header.stride;
    lv_obj_set_size(w.heat_image, width, height);
    const std::int32_t n = std::max<std::int32_t>(1, std::min<std::int32_t>(kHeatStrips, height));
    strip_dsc.assign(static_cast<std::size_t>(n), *heat);
    heat_data = heat->data;
    for (std::int32_t k = 0; k < n; ++k) {
      const std::int32_t y0 = height * k / n;
      const std::int32_t y1 = height * (k + 1) / n;
      lv_image_dsc_t& d = strip_dsc[static_cast<std::size_t>(k)];
#if defined(__GNUC__)
#pragma GCC diagnostic push
// lv_image_header_t is a set of bit-fields; a strip's height is at most the image's.
#pragma GCC diagnostic ignored "-Wconversion"
#endif
      d.header.h = static_cast<std::uint32_t>(y1 - y0);
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
      d.data_size = static_cast<std::uint32_t>(y1 - y0) * stride;
      d.data = heat->data + static_cast<std::size_t>(y0) * stride;
      lv_obj_t* img = lv_image_create(w.heat_image);
      lv_obj_remove_style_all(img);
      lv_obj_set_clickable(img, false);
      lv_obj_set_pos(img, 0, y0);
      lv_image_set_src(img, &d);
      lv_obj_add_event_cb(img, detail::opaque_image_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
      heat_strips.push_back(img);
    }
  }

  /// The embedder swapped the buffer behind its descriptor (a back buffer coming to the front):
  /// point the strips at the new pixels. Like the single image before, this invalidates nothing;
  /// the embedder decides when to repaint (invalidate_heat(), or its own bands).
  void sync_heat_source() {
    if (heat_src == nullptr || heat_src->data == heat_data || strip_dsc.empty()) return;
    std::size_t offset = 0;
    for (lv_image_dsc_t& d : strip_dsc) {
      d.data = heat_src->data + offset;
      offset += d.data_size;
    }
    heat_data = heat_src->data;
    // The map under every sprite changed: a new image of the same layer (the embedder's buffer
    // swap), close to the old one, so sprites keep their old background until recaptured.
    if (pulses) pulses->mark_all_dirty(false);
  }

  lv_obj_t* make_badge(lv_obj_t* parent) {
    lv_obj_t* b = make_box(parent);
    lv_obj_set_size(b, kBadgeW, kBadgeH);
    lv_obj_add_event_cb(b, badge_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_t* mark = make_label(b, deps.fonts.px20, theme::current().badge_mark);
    lv_label_set_text(mark, "!");
    lv_obj_align(mark, LV_ALIGN_CENTER, 0, 3);
    lv_obj_set_hidden(b, true);
    return b;
  }

  void build_pin(std::size_t i) {
    const Pin& pin = config.pins[i];
    const lv_point_precise_t c = map_px(pin.position);
    if (in_pot(pin.kind)) {
      lv_obj_t* box = make_box(w.map);
      allow_overflow(box, kPinOverflow);
      lv_obj_set_size(box, 2 * kPlantRadius, 2 * kPlantRadius);
      lv_obj_set_pos(box, c.x - kPlantRadius, c.y - kPlantRadius);
      Disc d = make_disc(box, kPlantRadius, kPinRingWidth);
      if (pin.kind == PinKind::Plant) {
        set_disc_image(d, photo_for(pin, 2 * kPlantRadius), &pin_leaf);
      }
      lv_obj_t* badge = make_badge(box);
      lv_obj_set_pos(badge, 2 * kPlantRadius - kBadgeW / 2, -kBadgeH / 2);
      w.pin[i] = box;
      w.pin_badge[i] = badge;
      w.pin_ring[i] = d.ring;
      pin_disc[i] = d;
    } else {
      constexpr int r = kPlainDotRadius + kPlainDotBorder;
      lv_obj_t* box = make_box(w.map);
      allow_overflow(box, kPinOverflow);
      lv_obj_set_size(box, 2 * r, 2 * r);
      lv_obj_set_pos(box, c.x - r, c.y - r);
      lv_obj_t* dot = make_circle(box, r, theme::current().text_primary);
      lv_obj_set_style_border_width(dot, kPlainDotBorder, 0);
      lv_obj_set_style_border_color(dot, hex(theme::current().keyline), 0);
      lv_obj_set_style_border_opa(dot, LV_OPA_COVER, 0);
      lv_obj_t* value = make_label(box, deps.fonts.px22, theme::current().text_primary);
      // A dark backing so the value reads on any heat colour, including its own status colour.
      lv_obj_set_style_bg_color(value, hex(theme::current().pill_backing), 0);
      lv_obj_set_style_bg_opa(value, theme::current().pill_backing_opa, 0);
      lv_obj_set_style_radius(value, 6, 0);
      lv_obj_set_style_pad_hor(value, 6, 0);
      lv_obj_set_style_pad_ver(value, 1, 0);
      lv_obj_align(value, LV_ALIGN_LEFT_MID, 2 * r + 2, 0);
      lv_obj_t* badge = make_badge(box);
      lv_obj_set_pos(badge, 2, -kBadgeH - 8);
      w.pin[i] = box;
      w.pin_value[i] = value;
      w.pin_badge[i] = badge;
      pin_dot[i] = dot;
    }
  }

  // Each photo id is asked of the provider once, at construction, and the pointer reused by
  // every widget that shows it (ports.h: descriptors live as long as the Screen).
  void load_photos() {
    if (deps.photos == nullptr) return;
    for (const Pin& pin : config.pins) {
      if (!pin.photo.has_value() || photo_cache.count(*pin.photo) != 0) continue;
      photo_cache.emplace(*pin.photo, deps.photos->plant_photo(*pin.photo));
      for (int diameter : {2 * kPlantRadius, 2 * kHudDiscRadius, 2 * kOverlayDiscRadius}) {
        const lv_image_dsc_t* sized = deps.photos->plant_photo_sized(*pin.photo, diameter);
        // Only an exact fit is used as pre-sized: anything else would still need scaling.
        if (sized != nullptr && static_cast<int>(sized->header.w) == diameter &&
            static_cast<int>(sized->header.h) == diameter) {
          sized_photo_cache.emplace(std::make_pair(*pin.photo, diameter), sized);
        }
      }
    }
  }

  /// The photo for a disc of `diameter`: pre-sized when the provider has it, else the one
  /// plant_photo() gave (scaled to cover), else nullptr (the leaf).
  const lv_image_dsc_t* photo_for(const Pin& pin, int diameter) const {
    if (!pin.photo.has_value()) return nullptr;
    auto sized = sized_photo_cache.find(std::make_pair(*pin.photo, diameter));
    if (sized != sized_photo_cache.end()) return sized->second;
    auto it = photo_cache.find(*pin.photo);
    return it == photo_cache.end() ? nullptr : it->second;
  }

  static void set_disc_image(Disc& d, const lv_image_dsc_t* photo, const LeafImage* leaf) {
    if (photo != nullptr) {
      lv_image_set_src(d.image, photo);
      // A photo already the disc's size is centred, not scaled: no software transform.
      const bool fits =
          static_cast<int32_t>(photo->header.w) == lv_obj_get_style_width(d.image, LV_PART_MAIN) &&
          static_cast<int32_t>(photo->header.h) == lv_obj_get_style_height(d.image, LV_PART_MAIN);
      lv_image_set_inner_align(d.image, fits ? LV_IMAGE_ALIGN_CENTER : LV_IMAGE_ALIGN_COVER);
    } else if (leaf != nullptr) {
      lv_image_set_src(d.image, leaf->dsc());
      lv_image_set_inner_align(d.image, LV_IMAGE_ALIGN_CENTER);
    } else {
      lv_image_set_src(d.image, nullptr);
    }
  }

  void build_hud() {
    const Fonts& f = deps.fonts;
    hud_title = make_label(w.base, f.px24, theme::current().text_primary);
    lv_label_set_text(hud_title, "Thirsty plants");
    lv_obj_set_pos(hud_title, theme::kHudX, theme::kHudY);
    w.hud_count = make_label(w.base, f.px24, theme::current().danger);
    lv_obj_align_to(w.hud_count, hud_title, LV_ALIGN_OUT_RIGHT_MID, 10, 0);
    w.hud_empty = make_label(w.base, f.px20, theme::current().text_muted);
    lv_label_set_text(w.hud_empty, "Nothing needs water");
    lv_obj_set_pos(w.hud_empty, theme::kHudX, theme::kHudY + kHudTitleHeight);
    lv_obj_set_hidden(w.hud_empty, true);

    // Gap between cards: the spec's 10 px, reduced (never the cards) so the cards plus the
    // "+N more" line end kHudBottomMargin above the screen's bottom edge. Below 4 px it stops
    // shrinking, and the pool holds only the cards that then fit: with a larger max_items the
    // items beyond the pool are counted in "+N more" (update_hud).
    const int start = theme::kHudY + kHudTitleHeight;
    // int32_t is long on the ESP32-P4 toolchain: name every conversion to int.
    const int more_h = static_cast<int>(lv_font_get_line_height(f.px20));
    const int usable =
        static_cast<int>(config.canvas.height) - kHudBottomMargin - more_h - 2 - start;
    const int fits = std::max(1, usable / (theme::kHudCardHeight + 4));
    const auto cap = static_cast<std::size_t>(
        std::min<std::int32_t>(std::max<std::int32_t>(0, config.hud.max_items), fits));
    hud_pin_ids.assign(cap, std::string());
    const int n = static_cast<int>(cap);
    int gap = theme::kHudCardGap;
    if (n > 0) {
      const int room = static_cast<int>(config.canvas.height) - kHudBottomMargin - more_h - 2 -
                       start - n * theme::kHudCardHeight;
      gap = std::max(4, std::min(theme::kHudCardGap, room / n));
    }
    for (std::size_t i = 0; i < cap; ++i) {
      lv_obj_t* card = make_box(w.base);
      lv_obj_set_size(card, theme::kHudWidth, theme::kHudCardHeight);
      lv_obj_set_pos(card, theme::kHudX,
                     start + static_cast<int>(i) * (theme::kHudCardHeight + gap));
      lv_obj_set_style_radius(card, 12, 0);
      lv_obj_set_style_bg_color(card, hex(theme::current().card), 0);
      lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
      lv_obj_set_clickable(card, true);
      lv_obj_set_user_data(card, reinterpret_cast<void*>(static_cast<std::uintptr_t>(i)));
      lv_obj_add_event_cb(card, on_hud_click, LV_EVENT_CLICKED, this);
      Disc d = make_disc(card, kHudDiscRadius, kPinRingWidth);
      lv_obj_set_pos(d.holder, 16, (theme::kHudCardHeight - 2 * kHudDiscRadius) / 2);
      lv_obj_t* name = make_label(card, f.px22, theme::current().text_primary);
      lv_obj_set_pos(name, 84, 13);
      single_line(name, kHudTextWidth, f.px22);
      lv_obj_t* room = make_label(card, f.px20, theme::current().text_secondary);
      lv_obj_set_pos(room, 84, 45);
      single_line(room, kHudTextWidth, f.px20);
      lv_obj_t* pct = make_label(card, f.px28, theme::current().text_primary);
      lv_obj_align(pct, LV_ALIGN_RIGHT_MID, -18, 0);
      lv_obj_set_hidden(card, true);
      w.hud_card.push_back(card);
      w.hud_name.push_back(name);
      w.hud_room.push_back(room);
      w.hud_percent.push_back(pct);
      hud_disc.push_back(d);
    }
    w.hud_more = make_label(w.base, f.px20, theme::current().text_secondary);
    lv_obj_set_hidden(w.hud_more, true);
    lv_obj_set_pos(w.hud_more, theme::kHudX + 4, start + n * (theme::kHudCardHeight + gap) + 2);
  }

  // ---- the detail panel (D-083) ----------------------------------------------------------------

  /// One content builder for both placements: the card and everything in it, built once; its
  /// rows are placed by place_detail() from layout_detail() for the pin shown.
  void build_overlay() {
    const Fonts& f = deps.fonts;
    // The card is the last child of the root, so it is drawn over everything else: a sidebar
    // card beside the map, or a takeover card over the whole canvas.
    card_x = layout.card.x;
    card_y = layout.card.y;
    lv_obj_t* card = make_box(w.root);
    w.overlay_card = card;
    w.detail = card;
    lv_obj_set_size(card, layout.card.w, layout.card.h);
    lv_obj_set_pos(card, layout.card.x, layout.card.y);
    lv_obj_set_hidden(card, true);
    // Square, opaque, its 2 px stroke as four thin fills (D-056): a rounded corner and a border
    // are masked shapes LVGL draws at about 1 us per pixel of the card's area on the panel.
    lv_obj_set_style_bg_color(card, hex(theme::current().card), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    const int cw = layout.card.w;
    const int ch = layout.card.h;
    // The takeover is the whole screen: no edge to stroke.
    for (const lv_area_t& edge :
         {lv_area_t{0, 0, cw - 1, 1}, lv_area_t{0, ch - 2, cw - 1, ch - 1},
          lv_area_t{0, 0, 1, ch - 1}, lv_area_t{cw - 2, 0, cw - 1, ch - 1}}) {
      if (layout.form != DetailForm::Sidebar) break;
      lv_obj_t* line = make_box(card);
      lv_obj_set_pos(line, edge.x1, edge.y1);
      lv_obj_set_size(line, lv_area_get_width(&edge), lv_area_get_height(&edge));
      lv_obj_set_style_bg_color(line, hex(theme::current().card_stroke), 0);
      lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    }
    // A tap on the card that is not its close control sends nothing (route_touch()).
    lv_obj_set_clickable(card, true);
    lv_obj_add_event_cb(card, on_detail_body_click, LV_EVENT_CLICKED, this);

    if (layout.form != DetailForm::Sidebar) {
      // The takeover's close control, top right: a round button with a drawn cross (no font
      // has a "×" on both the host and the panel).
      lv_obj_t* button = make_box(card);
      w.detail_close = button;
      lv_obj_set_pos(button, layout.close.x, layout.close.y);
      lv_obj_set_size(button, layout.close.w, layout.close.h);
      lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
      lv_obj_set_style_bg_color(button, hex(theme::current().tab_inactive), 0);
      lv_obj_set_style_bg_color(button, hex(theme::current().card_stroke), LV_STATE_PRESSED);
      lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
      lv_obj_set_style_border_width(button, 2, 0);
      lv_obj_set_style_border_color(button, hex(theme::current().card_stroke), 0);
      lv_obj_set_style_border_opa(button, LV_OPA_COVER, 0);
      lv_obj_set_clickable(button, true);
      lv_obj_add_event_cb(button, on_detail_close_click, LV_EVENT_CLICKED, this);
      lv_obj_t* cross_icon = make_box(button);
      const int icon = layout.close.w * 3 / 8;  // 24 px in the 64 px button
      lv_obj_set_size(cross_icon, icon, icon);
      lv_obj_center(cross_icon);
      lv_obj_add_event_cb(cross_icon, cross_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    } else {
      // The back pill: "‹  Thirsty plants" and the count, a drawn chevron (no font has one on
      // both the host and the panel).
      lv_obj_t* pill = make_box(card);
      w.detail_close = pill;
      lv_obj_set_pos(pill, layout.close.x, layout.close.y);
      lv_obj_set_size(pill, layout.close.w, layout.close.h);
      lv_obj_set_style_radius(pill, layout.close.h / 2, 0);
      lv_obj_set_style_bg_color(pill, hex(theme::current().tab_inactive), 0);
      lv_obj_set_style_bg_color(pill, hex(theme::current().card_stroke), LV_STATE_PRESSED);
      lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
      lv_obj_set_clickable(pill, true);
      lv_obj_add_event_cb(pill, on_detail_close_click, LV_EVENT_CLICKED, this);
      lv_obj_t* chevron = make_box(pill);
      lv_obj_set_pos(chevron, 18, (layout.close.h - 18) / 2);
      lv_obj_set_size(chevron, 13, 18);
      lv_obj_add_event_cb(chevron, chevron_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
      detail_label = make_label(pill, f.px22, theme::current().text_primary);
      lv_label_set_text(detail_label, "Thirsty plants");
      lv_obj_set_pos(detail_label, 42, (layout.close.h - lv_font_get_line_height(f.px22)) / 2);
      w.detail_count = make_label(pill, f.px22, theme::current().danger);
      lv_obj_set_width(w.detail_count, 60);
      lv_obj_set_style_text_align(w.detail_count, LV_TEXT_ALIGN_RIGHT, 0);
      lv_obj_set_pos(w.detail_count, layout.close.w - 20 - 60,
                     (layout.close.h - lv_font_get_line_height(f.px22)) / 2);
    }

    // The feedback button (D-086): built hidden, placed and shown by place_detail() when the
    // view model offers it.
    w.detail_feedback = make_box(card);
    lv_obj_set_style_radius(w.detail_feedback, kDetailFeedbackH / 2, 0);
    lv_obj_set_style_bg_color(w.detail_feedback, hex(theme::current().tab_inactive), 0);
    lv_obj_set_style_bg_color(w.detail_feedback, hex(theme::current().card_stroke),
                              LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(w.detail_feedback, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(w.detail_feedback, 2, 0);
    lv_obj_set_style_border_color(w.detail_feedback, hex(theme::current().card_stroke), 0);
    lv_obj_set_style_border_opa(w.detail_feedback, LV_OPA_COVER, 0);
    lv_obj_set_clickable(w.detail_feedback, true);
    lv_obj_add_event_cb(w.detail_feedback, on_detail_feedback_click, LV_EVENT_CLICKED, this);
    w.detail_feedback_label =
        make_label(w.detail_feedback, f.px20, theme::current().text_secondary);
    lv_label_set_text_static(w.detail_feedback_label, feedback_label(FeedbackPhase::Idle));
    lv_obj_center(w.detail_feedback_label);
    lv_obj_set_hidden(w.detail_feedback, true);

    // Header: the disc (or a plain sensor's dot face), the title, the room and the seen time.
    const int r = layout.disc.w / 2;
    overlay_disc = make_disc(card, r, r >= 48 ? 7 : 6);
    lv_obj_set_pos(overlay_disc.holder, layout.disc.x, layout.disc.y);
    overlay_dot_face = make_circle(card, r, theme::current().tab_inactive);
    lv_obj_set_pos(overlay_dot_face, layout.disc.x, layout.disc.y);
    overlay_dot = make_circle(overlay_dot_face, r / 4, theme::current().text_primary);
    lv_obj_center(overlay_dot);
    const lv_font_t* title_font = layout.title_px >= 34 ? f.px34 : f.px30;
    w.overlay_title = make_label(card, title_font, theme::current().text_primary);
    lv_obj_set_pos(w.overlay_title, layout.title.x, layout.title.y);
    single_line(w.overlay_title, layout.title.w, title_font);
    w.overlay_subtitle = make_label(card, f.px20, theme::current().text_secondary);
    lv_obj_set_pos(w.overlay_subtitle, layout.room.x, layout.room.y);
    single_line(w.overlay_subtitle, layout.room.w, f.px20);
    w.overlay_seen = make_label(card, f.px20, theme::current().text_muted);
    if (layout.seen.shown()) {
      lv_obj_set_pos(w.overlay_seen, layout.seen.x, layout.seen.y);
      single_line(w.overlay_seen, layout.seen.w, f.px20);
    } else {
      lv_obj_set_hidden(w.overlay_seen, true);
    }

    // The moisture block: label, verdict, bar, then dry / happy N to M% / wet.
    // A glyph's antialiasing may reach a pixel or two past the row (the verdict is right-aligned
    // to its edge); the margin stays inside the card's 16 px padding, so nothing of the card
    // reaches beyond the card (D-083).
    w.overlay_thirst = make_box(card);
    allow_overflow(w.overlay_thirst, 8);
    thirst_label = make_label(w.overlay_thirst, f.px20, theme::current().text_primary);
    lv_label_set_text_static(thirst_label, "Soil moisture");
    lv_obj_set_pos(thirst_label, 0, 4);
    w.overlay_verdict = make_label(w.overlay_thirst, f.px24, theme::current().text_primary);
    lv_obj_align(w.overlay_verdict, LV_ALIGN_TOP_RIGHT, 0, 0);
    thirst_track = make_box(w.overlay_thirst);
    lv_obj_set_pos(thirst_track, 0, kDetailThirstBarY);
    lv_obj_set_style_radius(thirst_track, kDetailThirstBarH / 2, 0);
    lv_obj_set_style_bg_color(thirst_track, hex(theme::current().track), 0);
    lv_obj_set_style_bg_opa(thirst_track, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(thirst_track, true, 0);
    overlay_bar_happy = make_box(thirst_track);
    lv_obj_set_style_bg_color(overlay_bar_happy, hex(theme::current().ok), 0);
    lv_obj_set_style_bg_opa(overlay_bar_happy, theme::current().happy_range_opa, 0);
    lv_obj_set_height(overlay_bar_happy, kDetailThirstBarH);
    overlay_bar_fill = make_box(thirst_track);
    lv_obj_set_style_radius(overlay_bar_fill, kDetailThirstBarH / 2, 0);
    lv_obj_set_style_bg_opa(overlay_bar_fill, LV_OPA_COVER, 0);
    lv_obj_set_height(overlay_bar_fill, kDetailThirstBarH);
    lv_obj_t* dry = make_label(w.overlay_thirst, f.px20, theme::current().text_secondary);
    lv_label_set_text(dry, "dry");
    lv_obj_set_pos(dry, 0, kDetailThirstLegendY);
    w.overlay_happy = make_label(w.overlay_thirst, f.px20, theme::current().text_secondary);
    lv_obj_align(w.overlay_happy, LV_ALIGN_TOP_MID, 0, kDetailThirstLegendY);
    lv_obj_t* wet = make_label(w.overlay_thirst, f.px20, theme::current().text_secondary);
    lv_label_set_text(wet, "wet");
    lv_obj_align(wet, LV_ALIGN_TOP_RIGHT, 0, kDetailThirstLegendY);
    // The plateau soil rule's note (D-086), a line under the legend; shown by place_detail().
    w.overlay_soil_note = make_label(w.overlay_thirst, f.px20, theme::current().text_secondary);
    lv_obj_set_pos(w.overlay_soil_note, 0, kDetailThirstNoteY);
    lv_obj_set_hidden(w.overlay_soil_note, true);

    // The readings: up to six, placed by place_detail().
    overlay_stats = make_box(card);
    for (std::size_t i = 0; i < kMaxStats; ++i) {
      lv_obj_t* l = make_label(overlay_stats, f.px20, theme::current().text_secondary);
      lv_obj_t* v = make_label(overlay_stats, f.px22, theme::current().text_primary);
      w.overlay_stat_label.push_back(l);
      w.overlay_stat_value.push_back(v);
    }
    detail_divider = make_box(card);
    lv_obj_set_style_bg_color(detail_divider, hex(theme::current().track), 0);
    lv_obj_set_style_bg_opa(detail_divider, LV_OPA_COVER, 0);

    // History graphs (D-081). Every image is the layout's width in every shape; its buffer is as
    // tall as the tallest shape needs, taken once.
    graph_w = layout.a_image.w;
    graph_columns = layout.columns;
    int max_a = 0;
    int max_b = 0;
    // Every shape a pin can have (overlay_of()): a pot shows three readings and one graph; any
    // other pin up to kMaxStats readings and one graph or two.
    std::vector<DetailShape> shapes;
    for (const bool note : {false, true}) {
      for (const bool feedback : {false, true}) {
        shapes.push_back(DetailShape{true, 3, false, note, feedback});
      }
    }
    // (validate() makes every pin bind its primary role: at least one reading.)
    for (int stats = 1; stats <= static_cast<int>(kMaxStats); ++stats) {
      for (const bool second : {false, true}) shapes.push_back(DetailShape{false, stats, second});
    }
    for (const DetailShape& shape : shapes) {
      const DetailLayout l = layout_for(config, shape);
      max_a = std::max(max_a, l.a_image.h);
      max_b = std::max(max_b, l.b_image.h);
    }
    build_graph(graph_a, card, max_a);
    graph_a.style = detail::GraphStyle{};
    build_graph(graph_b, card, max_b);
    graph_b.style.line_px = 2;
    graph_b.style.markers = false;
    graph_b.style.latest_radius = 3;
    for (Graph* g : {&graph_a, &graph_b}) {
      const bool inside = layout.scale_inside && g == &graph_a;
      for (lv_obj_t* l : {g->scale_hi, g->scale_lo}) {
        if (!inside) continue;
        // Over the plot's left edge: a translucent card-coloured backing keeps it readable.
        lv_obj_set_style_text_color(l, hex(theme::current().text_secondary), 0);
        lv_obj_set_style_bg_color(l, hex(theme::current().card), 0);
        lv_obj_set_style_bg_opa(l, 210, 0);
        lv_obj_set_style_pad_hor(l, 4, 0);
        lv_obj_set_style_radius(l, 4, 0);
      }
    }
    lv_obj_set_style_text_color(graph_a.range, hex(theme::current().text_muted), 0);
    lv_obj_set_style_text_color(graph_b.range, hex(theme::current().text_muted), 0);
    w.overlay_history_title = graph_a.title;
    w.overlay_history_range = graph_a.range;
    w.overlay_history_scale_hi = graph_a.scale_hi;
    w.overlay_history_scale_lo = graph_a.scale_lo;
    w.overlay_history2_scale_hi = graph_b.scale_hi;
    w.overlay_history2_scale_lo = graph_b.scale_lo;
    w.overlay_sparkline = graph_a.image;
    w.overlay_history_none = graph_a.none;
    w.overlay_history2_title = graph_b.title;
    w.overlay_history2_range = graph_b.range;
    w.overlay_sparkline2 = graph_b.image;
    w.overlay_history2_none = graph_b.none;
    w.overlay_history_start = make_label(card, f.px20, theme::current().text_muted);
    lv_label_set_text_static(w.overlay_history_start, "-7d");
    w.overlay_history_now = make_label(card, f.px20, theme::current().text_primary);
    for (std::size_t k = 0; k < kHistoryMaxDayTicks; ++k) {
      lv_obj_t* d = make_label(card, f.px20, theme::current().text_muted);
      lv_obj_set_hidden(d, true);
      w.overlay_history_days.push_back(d);
      day_x[k] = kDayUnknown;
    }
    set_graph_text(graph_a, "No history yet");
    place_detail(DetailShape{true, 3, false});
  }

  void build_graph(Graph& g, lv_obj_t* card, int max_h) {
    const Fonts& f = deps.fonts;
    g.max_h = std::max(max_h, kDetailMinGraphH);
    g.h = g.max_h;
    g.title = make_label(card, f.px20, theme::current().text_secondary);
    g.range = make_label(card, f.px20, theme::current().text_secondary);
    g.scale_hi = make_label(card, f.px20, theme::current().text_muted);
    g.scale_lo = make_label(card, f.px20, theme::current().text_muted);
    g.none = make_label(card, f.px20, theme::current().text_muted);
    g.image = lv_image_create(card);
    lv_obj_remove_style_all(g.image);
    lv_obj_set_clickable(g.image, false);
    lv_obj_set_size(g.image, graph_w, g.max_h);
    lv_obj_add_event_cb(g.image, detail::opaque_image_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    lv_obj_set_hidden(g.image, true);
    // Scale labels and "No history yet" sit over or beside the image: after it in draw order.
    lv_obj_move_foreground(g.scale_hi);
    lv_obj_move_foreground(g.scale_lo);
  }

  /// Places the panel's rows for `shape` (layout_detail()), once per shape: opening another kind
  /// of pin, or a climate pin gaining or losing its second graph, moves them; nothing else does.
  void place_detail(const DetailShape& shape) {
    if (placed_shape == shape) return;
    placed_shape = shape;
    layout = layout_for(config, shape);
    const Fonts& f = deps.fonts;
    // The header gives the feedback button its room (D-086): the back pill shortens (and its
    // label with it), or the takeover's title (and the compact room line) does.
    lv_obj_set_hidden(w.detail_feedback, !layout.feedback.shown());
    if (layout.feedback.shown()) {
      lv_obj_set_pos(w.detail_feedback, layout.feedback.x, layout.feedback.y);
      lv_obj_set_size(w.detail_feedback, layout.feedback.w, layout.feedback.h);
    }
    if (layout.form == DetailForm::Sidebar) {
      lv_obj_set_size(w.detail_close, layout.close.w, layout.close.h);
      lv_label_set_text_static(detail_label,
                               layout.feedback.shown() ? "Thirsty" : "Thirsty plants");
      lv_obj_set_x(w.detail_count, layout.close.w - 20 - 60);
    }
    const lv_font_t* title_font = layout.title_px >= 34 ? f.px34 : f.px30;
    single_line(w.overlay_title, layout.title.w, title_font);
    single_line(w.overlay_subtitle, layout.room.w, f.px20);
    if (layout.thirst.shown()) {
      lv_obj_set_pos(w.overlay_thirst, layout.thirst.x, layout.thirst.y);
      lv_obj_set_size(w.overlay_thirst, layout.thirst.w, layout.thirst.h);
      lv_obj_set_size(thirst_track, layout.thirst.w, kDetailThirstBarH);
      single_line(w.overlay_soil_note, layout.thirst.w, f.px20);
    }
    lv_obj_set_hidden(w.overlay_soil_note, !shape.soil_note);
    lv_obj_set_pos(overlay_stats, layout.stats.x, layout.stats.y);
    lv_obj_set_size(overlay_stats, layout.stats.w,
                    std::max(layout.stats.h, layout.stat_row_h * static_cast<int>(kMaxStats)));
    const int line22 = static_cast<int>(lv_font_get_line_height(f.px22));
    for (std::size_t i = 0; i < kMaxStats; ++i) {
      lv_obj_t* l = w.overlay_stat_label[i];
      lv_obj_t* v = w.overlay_stat_value[i];
      if (layout.stat_columns == 1) {
        // Label left, value right, one reading a row.
        const int y = static_cast<int>(i) * layout.stat_row_h;
        lv_obj_set_pos(l, 0, y + 2);
        single_line(l, layout.stats.w * 2 / 3, f.px20);
        lv_obj_set_pos(v, 0, y);
        lv_obj_set_size(v, layout.stats.w, line22);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
      } else {
        // Label over value, layout.stat_columns to a row.
        const int col = static_cast<int>(i) % layout.stat_columns;
        const int row = static_cast<int>(i) / layout.stat_columns;
        const int cw = layout.stats.w / layout.stat_columns;
        lv_obj_set_pos(l, col * cw, row * layout.stat_row_h);
        single_line(l, cw - 8, f.px20);
        lv_obj_set_pos(v, col * cw, row * layout.stat_row_h + 24);
        lv_obj_set_size(v, cw - 8, line22);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_LEFT, 0);
      }
    }
    lv_obj_set_hidden(detail_divider, !layout.divider.shown());
    if (layout.divider.shown()) {
      lv_obj_set_pos(detail_divider, layout.divider.x, layout.divider.y);
      lv_obj_set_size(detail_divider, layout.divider.w, layout.divider.h);
    }
    place_graph(graph_a, layout.a_title, layout.a_range, layout.a_image, true);
    lv_obj_set_pos(w.overlay_history_start, layout.a_image.x + detail::kGraphMargin,
                   layout.a_axis_y);
    lv_obj_set_pos(w.overlay_history_now, 0, layout.a_axis_y);  // x follows its text
    for (lv_obj_t* d : w.overlay_history_days) lv_obj_set_y(d, layout.a_axis_y);
    if (layout.b_image.shown()) {
      place_graph(graph_b, layout.b_title, layout.b_range, layout.b_image, false);
    }
    // Letters and the newest value follow the image's x; a re-placement rewrites them all.
    for (auto& x : day_x) x = kDayUnknown;
    now_text.reset();
  }

  void place_graph(Graph& g, const DetailBox& title, const DetailBox& range, const DetailBox& image,
                   bool main) {
    lv_obj_set_pos(g.title, title.x, title.y);
    // Scale labels: inside the plot's left edge, or right-aligned in the gutter (their x then
    // follows their text: set_scale_labels).
    const int lh = static_cast<int>(lv_font_get_line_height(deps.fonts.px20));
    if (layout.scale_inside && main) {
      lv_obj_set_pos(g.scale_hi, image.x + detail::kGraphMargin, image.y + 2);
      lv_obj_set_pos(g.scale_lo, image.x + detail::kGraphMargin, image.bottom() - lh - 2);
    } else {
      lv_obj_set_y(g.scale_hi, image.y - 2);
      lv_obj_set_y(g.scale_lo, image.bottom() + 2 - lh);
    }
    g.scale_hi_text.reset();
    g.scale_lo_text.reset();
    lv_obj_set_pos(g.image, image.x, image.y);
    if (image.h != g.h) {
      g.h = std::min(image.h, g.max_h);
      g.drawn = false;  // redrawn at the new height
      lv_obj_set_height(g.image, g.h);
    }
    lv_obj_align_to(g.none, g.image, LV_ALIGN_CENTER, 0, 0);
    // The range: its own line (left), or right-aligned on the title's (set_range_text moves it).
    lv_obj_set_pos(g.range, range.x, range.y);
    g.range_own_line = range.y != title.y;
    g.range_text.reset();
  }

  void set_graph_text(Graph& g, const char* t) {
    if (g.none_text == t) return;
    lv_label_set_text_static(g.none, t);
    lv_obj_align_to(g.none, g.image, LV_ALIGN_CENTER, 0, 0);
    g.none_text = t;
    count();
  }

  void set_label(lv_obj_t* label, std::optional<std::string>& shown, const std::string& text) {
    if (shown == text) return;
    shown = text;
    lv_label_set_text(label, text.c_str());
    count();
  }

  // Right-aligned to the plot's right edge, on `y`'s line.
  void right_align(lv_obj_t* label, const Graph& g) {
    lv_obj_update_layout(label);
    const std::int32_t right = lv_obj_get_x(g.image) + graph_w - detail::kGraphMargin;
    lv_obj_set_x(label, right - lv_obj_get_width(label));
  }

  void show_obj(lv_obj_t* o, bool shown) {
    if (lv_obj_is_hidden(o) == !shown) return;
    lv_obj_set_hidden(o, !shown);
    count();
  }

  static bool same_graph(const HistoryView& a, const HistoryView& b) {
    return a.role == b.role && a.scale_min == b.scale_min && a.scale_max == b.scale_max &&
           a.band == b.band && a.low == b.low && a.high == b.high && a.low_column == b.low_column &&
           a.high_column == b.high_column && a.latest == b.latest &&
           a.latest_column == b.latest_column && a.day_ticks == b.day_ticks &&
           a.day_tick_columns == b.day_tick_columns;
  }

  static void copy_scalars(const HistoryView& from, HistoryView& to) {
    to.kept = from.kept;
    to.role = from.role;
    to.available = from.available;
    to.scale_min = from.scale_min;
    to.scale_max = from.scale_max;
    to.band = from.band;
    to.samples = from.samples;
    to.low = from.low;
    to.high = from.high;
    to.low_column = from.low_column;
    to.high_column = from.high_column;
    to.latest = from.latest;
    to.latest_column = from.latest_column;
    to.day_tick_columns = from.day_tick_columns;
    to.day_tick_weekdays = from.day_tick_weekdays;
    to.day_ticks = from.day_ticks;
  }

  // Draws `h` into `g` when it differs from what `g` shows: once when a detail with history
  // opens, and again only when the graph changes (a bucket completes, a seed lands, a day
  // passes). Never animated (D-081). Returns whether the image is shown.
  bool draw_graph(Graph& g, const HistoryView& h) {
    const auto n = static_cast<std::size_t>(graph_columns);
    if (!h.available || h.columns.size() != n) {
      show_obj(g.image, false);
      show_obj(g.none, true);
      set_graph_text(g, "No history yet");
      return false;
    }
    const bool same = g.drawn && same_graph(g.shown, h) && g.cols.size() == n &&
                      std::equal(h.columns.begin(), h.columns.end(), g.cols.data());
    if (!same) {
      const std::size_t pixels =
          static_cast<std::size_t>(graph_w) * static_cast<std::size_t>(g.max_h);
      if (!g.px.resize(pixels) || !g.cols.resize(n)) {
        // Never "No history yet" here: there is a history, it cannot be drawn.
        g.px.release();
        g.cols.release();
        g.drawn = false;
        show_obj(g.image, false);
        show_obj(g.none, true);
        set_graph_text(g, "History not shown: out of memory");
        return false;
      }
      detail::render_graph(h, g.px.data(), graph_w, g.h, g.style);
      std::copy(h.columns.begin(), h.columns.end(), g.cols.data());
      copy_scalars(h, g.shown);
      g.drawn = true;
      detail::fill_image_dsc(g.dsc, LV_COLOR_FORMAT_RGB565, static_cast<std::uint32_t>(graph_w),
                             static_cast<std::uint32_t>(g.h), 2U, g.px.data());
      lv_image_set_src(g.image, &g.dsc);
      lv_obj_invalidate(g.image);
      count();
    }
    show_obj(g.none, false);
    show_obj(g.image, true);
    return true;
  }

  /// A graph's low and high: "low 42%   high 58%", or, where that and the title would not both
  /// fit on the title's line, the shorter "42% to 58%" (D-083: the sidebar's 312 px).
  std::string range_text(const Graph& g, const HistoryView& h, const std::string& title,
                         const std::string& extra) const {
    std::string full =
        "low " + history_value(h.role, h.low) + "   high " + history_value(h.role, h.high) + extra;
    if (g.range_own_line) return full;
    const std::int32_t room = graph_w - 2 * detail::kGraphMargin;
    const lv_font_t* f = deps.fonts.px20;
    if (text_width(title, f) + 16 + text_width(full, f) <= room) return full;
    return history_value(h.role, h.low) + " to " + history_value(h.role, h.high) + extra;
  }

  // A graph value (hundredths of the display unit) as the detail prints it.
  static std::string history_value(Role role, int hundredths) {
    if (role == Role::Moisture) return std::to_string((hundredths + 50) / 100) + "%";
    return format_value(role, hundredths / 100.0);
  }

  // The scale's top and bottom values: over the plot's left edge (placed by place_graph()), or
  // right-aligned in the gutter left of the image. The sidebar and the compact takeover show
  // them on the main graph only (D-083).
  void set_scale_labels(Graph& g, const HistoryView* h, bool shown_here) {
    const bool show = h != nullptr && shown_here;
    show_obj(g.scale_hi, show);
    show_obj(g.scale_lo, show);
    if (!show) return;
    const bool inside = layout.scale_inside && &g == &graph_a;
    const std::int32_t right = layout.scale_right;
    const std::string hi = history_value(h->role, h->scale_max);
    const std::string lo = history_value(h->role, h->scale_min);
    if (hi != g.scale_hi_text) {
      set_label(g.scale_hi, g.scale_hi_text, hi);
      if (!inside) {
        lv_obj_update_layout(g.scale_hi);
        lv_obj_set_x(g.scale_hi, right - lv_obj_get_width(g.scale_hi));
      }
    }
    if (lo != g.scale_lo_text) {
      set_label(g.scale_lo, g.scale_lo_text, lo);
      if (!inside) {
        lv_obj_update_layout(g.scale_lo);
        lv_obj_set_x(g.scale_lo, right - lv_obj_get_width(g.scale_lo));
      }
    }
  }

  void update_graphs(const ViewModel& vm) {
    if (w.overlay_sparkline == nullptr || !vm.overlay ||
        vm.overlay->pin_index >= config.pins.size()) {
      return;
    }
    const Pin& pin = config.pins[vm.overlay->pin_index];
    const HistoryView& a = vm.overlay_history[0];
    const HistoryView& b = vm.overlay_history[1];

    // The main graph: a kept series by its role; otherwise the pin's primary role, "No history".
    const Role role_a = a.kept ? a.role : primary_role(pin.kind);
    set_label(
        graph_a.title, graph_a.title_text,
        (role_a == Role::Moisture ? std::string("Soil moisture") : role_label(role_a, pin.kind)) +
            ", 7 days");
    const bool shown_a = draw_graph(graph_a, a);
    std::string range;
    if (shown_a) range = range_text(graph_a, a, graph_a.title_text.value_or(""), "");
    set_label(graph_a.range, graph_a.range_text, range);
    if (!graph_a.range_own_line) right_align(graph_a.range, graph_a);
    set_scale_labels(graph_a, shown_a ? &a : nullptr, true);
    show_obj(w.overlay_history_start, shown_a);
    show_obj(w.overlay_history_now, shown_a);
    if (shown_a) {
      const std::string now = "now " + history_value(a.role, a.latest);
      if (now != now_text) {
        set_label(w.overlay_history_now, now_text, now);
        right_align(w.overlay_history_now, graph_a);
      }
    }
    update_day_letters(shown_a ? &a : nullptr);

    // The second graph.
    show_obj(graph_b.title, b.kept);
    show_obj(graph_b.range, b.kept);
    if (!b.kept) {
      set_scale_labels(graph_b, nullptr, false);
      show_obj(graph_b.image, false);
      show_obj(graph_b.none, false);
      return;
    }
    set_label(graph_b.title, graph_b.title_text, role_label(b.role, pin.kind));
    const bool shown_b = draw_graph(graph_b, b);
    std::string range_b;
    if (shown_b) {
      // Only the wide takeover has room for the newest value too (the second graph has no axis).
      const std::string now_b =
          layout.form == DetailForm::Wide ? "   now " + history_value(b.role, b.latest) : "";
      range_b = range_text(graph_b, b, graph_b.title_text.value_or(""), now_b);
    }
    set_label(graph_b.range, graph_b.range_text, range_b);
    right_align(graph_b.range, graph_b);
    set_scale_labels(graph_b, shown_b ? &b : nullptr, layout.b_scale);
  }

  // A weekday letter under each day, centred between its midnight and the next (the tick
  // spacing; one tick alone: on the tick), where it clears "-7d" and the newest value at the
  // ends of the axis.
  void update_day_letters(const HistoryView* h) {
    static const char* const kLetters[7] = {"M", "T", "W", "T", "F", "S", "S"};
    const std::int32_t image_x = lv_obj_get_x(graph_a.image);
    lv_obj_update_layout(w.overlay_history_start);
    const std::int32_t left_end =
        lv_obj_get_x(w.overlay_history_start) + lv_obj_get_width(w.overlay_history_start) + 8;
    const std::int32_t right_start = lv_obj_get_x(w.overlay_history_now) - 8;
    for (std::size_t k = 0; k < kHistoryMaxDayTicks; ++k) {
      lv_obj_t* d = w.overlay_history_days[k];
      std::int16_t x = -1;
      std::uint8_t wd = 0;
      if (h != nullptr && k < h->day_ticks) {
        std::int32_t day = 0;
        if (h->day_ticks > 1) {
          const std::size_t j = k + 1 < h->day_ticks ? k : k - 1;
          day = h->day_tick_columns[j + 1] - h->day_tick_columns[j];
        }
        const int n = static_cast<int>(h->columns.size());
        const int at = detail::graph_column_x(h->day_tick_columns[k], n, graph_w);
        const int next = detail::graph_column_x(h->day_tick_columns[k] + day, n, graph_w);
        const std::int32_t cx = image_x + at + (next - at) / 2;
        if (cx - 8 >= left_end && cx + 8 <= right_start) {
          x = static_cast<std::int16_t>(cx);
          wd = h->day_tick_weekdays[k] % 7;
        }
      }
      if (x == day_x[k] && (x < 0 || wd == day_wd[k])) continue;
      day_x[k] = x;
      day_wd[k] = wd;
      if (x < 0) {
        lv_obj_set_hidden(d, true);
      } else {
        lv_label_set_text_static(d, kLetters[wd]);
        lv_obj_update_layout(d);
        lv_obj_set_x(d, x - lv_obj_get_width(d) / 2);
        lv_obj_set_hidden(d, false);
      }
      count();
    }
  }

  // ---- update ---------------------------------------------------------------------------------

  void count() { ++writes; }

  void set_text(lv_obj_t* label, const std::string& text) {
    lv_label_set_text(label, text.c_str());
    count();
  }

  void set_hidden(lv_obj_t* obj, bool hidden) {
    if (hidden) {
      lv_obj_set_hidden(obj, true);
    } else {
      lv_obj_set_hidden(obj, false);
    }
    count();
  }

  void set_ring(const Disc& d, int permille, std::uint32_t colour) {
    if (permille < 0) {
      lv_obj_set_style_arc_opa(d.ring, LV_OPA_TRANSP, LV_PART_INDICATOR);
    } else {
      lv_obj_set_style_arc_opa(d.ring, LV_OPA_COVER, LV_PART_INDICATOR);
      lv_obj_set_style_arc_color(d.ring, hex(colour), LV_PART_INDICATOR);
      lv_arc_set_value(d.ring, permille);
    }
    count();
  }

  void update_header(const HeaderText& h, bool offline) {
    const bool clock_changed = clock_text != h.clock;
    if (clock_changed) {
      set_text(w.clock, h.clock);
      clock_text = h.clock;
    }
    // Offline replaces the summary (D-046): its averages come from readings nobody is
    // confirming any more, and the warning is what matters while the source is away.
    static const std::string kOffline = "Offline";
    const std::string& summary = offline ? kOffline : h.summary;
    if (summary_text != summary) {
      set_text(w.summary, summary);
      summary_text = summary;
    }
    if (summary_offline != offline) {
      lv_obj_set_style_text_color(
          w.summary, hex(offline ? theme::current().warn : theme::current().text_secondary), 0);
      count();
      summary_offline = offline;
    }
    if (clock_changed) {
      // The summary follows the clock, whose width depends on its text.
      lv_obj_update_layout(w.clock);
      lv_obj_align_to(w.summary, w.clock, LV_ALIGN_OUT_RIGHT_MID, 28, 2);
    }
  }

  void update_tabs(const ViewModel& vm) {
    if (tab_layers != vm.tabs) {
      for (lv_obj_t* t : w.tabs) lv_obj_delete(t);
      w.tabs.clear();
      for (Layer layer : vm.tabs) {
        lv_obj_t* pill = make_box(tabs_box);
        lv_obj_set_size(pill, LV_SIZE_CONTENT, 44);
        lv_obj_set_style_radius(pill, 22, 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(pill, 22, 0);
        lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(pill, true);
        // Pressed: the pill lightens at once, before the layer changes (D-056).
        lv_obj_set_style_bg_color(pill, hex(theme::current().card_stroke), LV_STATE_PRESSED);
        lv_obj_set_user_data(pill,
                             reinterpret_cast<void*>(static_cast<std::uintptr_t>(index_of(layer))));
        lv_obj_add_event_cb(pill, on_tab_click, LV_EVENT_CLICKED, this);
        lv_obj_t* label = make_label(pill, deps.fonts.px22, theme::current().text_secondary);
        lv_label_set_text(label, layer_label(layer).c_str());
        w.tabs.push_back(pill);
        count();
      }
      tab_layers = vm.tabs;
      tab_active.reset();
    }
    if (tab_active != vm.active_layer) {
      for (std::size_t i = 0; i < w.tabs.size(); ++i) {
        const bool active = (*tab_layers)[i] == vm.active_layer;
        lv_obj_set_style_bg_color(
            w.tabs[i], hex(active ? theme::current().text_primary : theme::current().tab_inactive),
            0);
        lv_obj_set_style_text_color(
            lv_obj_get_child(w.tabs[i], 0),
            hex(active ? theme::current().on_accent : theme::current().text_secondary), 0);
        count();
      }
      tab_active = vm.active_layer;
    }
  }

  void update_rooms(const ViewModel& vm) {
    for (const RoomView& rv : vm.rooms) {
      if (rv.room_index >= w.room_pulse.size()) continue;
      const Severity sev = rv.pulse == Severity::Stale ? Severity::Ok : rv.pulse;
      auto& prev = room_pulse[rv.room_index];
      if (prev == sev) continue;
      if (pulses) pulses->set_room(rv.room_index, sev != Severity::Ok, severity_colour(sev));
      count();
      prev = sev;
    }
  }

  PinLook look_of(const PinView& pv, Layer layer) const {
    const Pin& pin = config.pins[pv.pin_index];
    PinLook l;
    l.dim = !pv.on_active_layer;
    l.badge = (pv.active_severity == Severity::Warn || pv.active_severity == Severity::Danger)
                  ? pv.active_severity
                  : Severity::Ok;
    l.pulse = pv.on_active_layer && pv.active_severity == Severity::Danger;
    if (in_pot(pin.kind)) {
      const bool fresh = pv.primary.freshness == Freshness::Fresh && pv.primary.value.has_value();
      l.stale = !fresh;
      if (fresh) {
        l.ring_permille = ring_permille(*pv.primary.value);
        // Moisture feeding a disabled soil layer is not judged (D-020): a neutral ring.
        l.ring_colour = config.layer(Layer::Soil).enabled ? severity_colour(pv.primary.severity)
                                                          : theme::current().text_secondary;
      }
    } else if (pv.on_active_layer) {
      if (pv.active_value.has_value()) {
        l.value_text = format_value(role_for_layer(layer), *pv.active_value);
        l.value_colour =
            l.badge == Severity::Ok ? theme::current().text_primary : severity_colour(l.badge);
      } else {
        l.stale = true;
        l.value_text = "no data";
        l.value_colour = theme::current().stale;
      }
    } else {
      // Off the active layer: no value, but a silent sensor still looks silent (principle 1).
      l.stale = pv.primary.freshness != Freshness::Fresh;
    }
    return l;
  }

  void update_pins(const ViewModel& vm) {
    for (const PinView& pv : vm.pins) {
      const std::size_t i = pv.pin_index;
      if (i >= config.pins.size()) continue;
      const PinLook look = look_of(pv, vm.active_layer);
      auto& prev = pin_look[i];
      if (prev.has_value() && *prev == look) continue;
      const bool first = !prev.has_value();
      if (first || prev->dim != look.dim) {
        // Dim the disc or the dot and value, never the badge (it stays at full strength).
        const lv_opa_t opa = look.dim ? LV_OPA_40 : LV_OPA_COVER;
        if (pin_disc[i].holder != nullptr) {
          lv_obj_set_style_opa(pin_disc[i].holder, opa, 0);
        } else {
          lv_obj_set_style_opa(pin_dot[i], opa, 0);
          lv_obj_set_style_opa(w.pin_value[i], opa, 0);
        }
        count();
      }
      if (first || prev->badge != look.badge) {
        if (look.badge != Severity::Ok) {
          lv_obj_set_style_bg_color(w.pin_badge[i], hex(severity_colour(look.badge)), 0);
        }
        set_hidden(w.pin_badge[i], look.badge == Severity::Ok);
      }
      if (first || prev->pulse != look.pulse) {
        if (pulses) pulses->set_ring(i, look.pulse);
        count();
      }
      const Pin& pin = config.pins[i];
      if (in_pot(pin.kind)) {
        Disc& d = pin_disc[i];
        if (first || prev->ring_permille != look.ring_permille ||
            prev->ring_colour != look.ring_colour) {
          set_ring(d, look.ring_permille, look.ring_colour);
        }
        if (pin.kind == PinKind::Plant && (first || prev->stale != look.stale)) {
          const lv_image_dsc_t* photo = photo_for(pin, 2 * kPlantRadius);
          if (photo == nullptr) {
            set_disc_image(d, nullptr, look.stale ? &pin_leaf_stale : &pin_leaf);
            count();
          }
        }
      } else {
        if (first || prev->value_text != look.value_text) {
          set_text(w.pin_value[i], look.value_text);
          if (first || prev->value_text.empty() != look.value_text.empty()) {
            set_hidden(w.pin_value[i], look.value_text.empty());  // no empty backing pill
          }
        }
        if (first || prev->value_colour != look.value_colour) {
          lv_obj_set_style_text_color(w.pin_value[i], hex(look.value_colour), 0);
          count();
        }
        if (first || prev->stale != look.stale) {
          lv_obj_set_style_bg_color(
              pin_dot[i], hex(look.stale ? theme::current().stale : theme::current().text_primary),
              0);
          count();
        }
      }
      // What the pin draws reaches into nearby sprites: recapture them. A pin container may draw
      // up to its overflow (kPinOverflow) beyond itself (value pill, badge).
      if (pulses && !first) {
        lv_area_t a;
        lv_obj_get_coords(w.pin[i], &a);
        lv_area_increase(&a, kPinOverflow, kPinOverflow);
        pulses->mark_dirty(a);
      }
      prev = look;
    }
  }

  const std::string& room_name(const std::string& id) const {
    static const std::string kEmpty;
    for (const auto& r : config.rooms) {
      if (r.id == id) return r.name;
    }
    return kEmpty;
  }

  void update_hud(const ViewModel& vm) {
    if (sidebar_open()) return;
    HudLook look;
    for (const HudItem& item : vm.hud.items) {
      HudLook::Item li;
      li.pin = item.pin_index;
      li.percent = moisture_percent(item.thirst);
      li.permille = ring_permille(item.thirst);
      li.colour = severity_colour(item.severity);
      look.items.push_back(li);
    }
    // Items beyond the card pool (a max_items larger than the screen holds) join "+N more".
    const std::size_t total = vm.hud.items.size() + vm.hud.overflow;
    if (look.items.size() > w.hud_card.size()) look.items.resize(w.hud_card.size());
    look.overflow = total - look.items.size();
    if (hud_look.has_value() && *hud_look == look) return;

    set_text(w.hud_count, std::to_string(total));
    lv_obj_align_to(w.hud_count, hud_title, LV_ALIGN_OUT_RIGHT_MID, 10, 0);
    set_hidden(w.hud_count, total == 0);
    set_hidden(w.hud_empty, total != 0);
    for (std::size_t c = 0; c < w.hud_card.size(); ++c) {
      const bool used = c < look.items.size() && look.items[c].pin < config.pins.size();
      const bool was_same = hud_look.has_value() && c < hud_look->items.size() && used &&
                            hud_look->items[c] == look.items[c];
      if (!used) {
        hud_pin_ids[c].clear();
        set_hidden(w.hud_card[c], true);
        continue;
      }
      if (was_same) continue;
      const HudLook::Item& li = look.items[c];
      const Pin& pin = config.pins[li.pin];
      hud_pin_ids[c] = pin.id;
      set_text(w.hud_name[c], pin.name);
      set_text(w.hud_room[c], room_name(pin.room_id));
      set_text(w.hud_percent[c], std::to_string(li.percent) + "%");
      lv_obj_set_style_text_color(w.hud_percent[c], hex(li.colour), 0);
      set_ring(hud_disc[c], li.permille, li.colour);
      set_disc_image(hud_disc[c], photo_for(pin, 2 * kHudDiscRadius), &hud_leaf);
      set_hidden(w.hud_card[c], false);
    }
    if (look.overflow > 0) set_text(w.hud_more, "+" + std::to_string(look.overflow) + " more");
    set_hidden(w.hud_more, look.overflow == 0);
    hud_look = std::move(look);
  }

  static const OverlayRow* find_row(const OverlayView& ov, Role role) {
    for (const auto& r : ov.rows) {
      if (r.assessment.role == role) return &r;
    }
    return nullptr;
  }

  static StatLook stat_of(const OverlayRow* row, Role role, PinKind kind) {
    StatLook s;
    s.label = role_label(role, kind);
    if (row == nullptr) {
      s.value = "none";
      s.colour = theme::current().text_muted;
    } else if (row->assessment.freshness == Freshness::Fresh && row->assessment.value) {
      s.value = format_value(role, *row->assessment.value);
      const Severity sev = row->assessment.severity;
      s.colour = (sev == Severity::Warn || sev == Severity::Danger) ? severity_colour(sev)
                                                                    : theme::current().text_primary;
    } else {
      s.value = "no data";
      s.colour = theme::current().stale;
    }
    return s;
  }

  OverlayLook overlay_of(const ViewModel& vm, Timestamp now, bool restamped) const {
    OverlayLook o;
    if (!vm.overlay.has_value() || vm.overlay->pin_index >= config.pins.size()) return o;
    const OverlayView& ov = *vm.overlay;
    const Pin& pin = config.pins[ov.pin_index];
    o.open = true;
    o.pin = ov.pin_index;
    o.title = pin.name;
    o.pot = in_pot(pin.kind);
    const Role primary = primary_role(pin.kind);
    const OverlayRow* prow = find_row(ov, primary);
    // Re-stamped times say only "the source is connected" (D-012), never when the sensor last
    // reported, so they get no "seen" text at all (D-046).
    o.room = room_name(pin.room_id);
    if (!restamped) {
      o.seen = "never seen";
      if (prow != nullptr && prow->last_updated.has_value()) {
        o.seen = format_seen(now - *prow->last_updated);
      }
    }
    o.thirsty = vm.hud.items.size() + vm.hud.overflow;
    const bool fresh = prow != nullptr && prow->assessment.freshness == Freshness::Fresh &&
                       prow->assessment.value.has_value();
    o.stale = !fresh;
    if (o.pot) {
      if (prow != nullptr) {
        if (config.layer(Layer::Soil).enabled) {
          o.verdict = thirst_verdict(prow->assessment);
          o.status_colour = severity_colour(prow->assessment.severity);
        } else {
          // Not judged (D-020): the percentage alone, in a neutral colour, never "happy".
          o.verdict =
              fresh ? std::to_string(moisture_percent(*prow->assessment.value)) + "%" : "no data";
          o.status_colour = theme::current().text_secondary;
        }
        if (fresh) {
          o.ring_permille = ring_permille(*prow->assessment.value);
          o.bar_permille =
              1000 - std::min(1000, std::max(0, static_cast<int>(std::lround(
                                                    *prow->assessment.value * 1000.0))));
        }
        if (prow->assessment.band.has_value()) {
          o.happy_lo = moisture_percent(prow->assessment.band->comfort_max);
          o.happy_hi = moisture_percent(prow->assessment.band->comfort_min);
        }
      } else {
        o.verdict = "no data";
        o.status_colour = theme::current().stale;
      }
      for (Role r : {Role::Temperature, Role::Humidity, Role::Battery}) {
        o.stats.push_back(stat_of(find_row(ov, r), r, pin.kind));
      }
      // The plateau soil rule (D-086): the verdict above is already judged on E; the note says
      // what E came from.
      o.soil_rule = config.soil.rule == SoilRule::Plateau;
      if (o.soil_rule && ov.pin_index < vm.pins.size() && vm.pins[ov.pin_index].soil) {
        const SoilRuleResult& soil = *vm.pins[ov.pin_index].soil;
        o.soil_note = soil_note(soil);
        // A dry verdict held for the pot's history (after a reboot): the percentage alone, in a
        // neutral colour, never "happy" (as with a disabled layer, D-020).
        if (soil.held && fresh && config.layer(Layer::Soil).enabled) {
          o.verdict = std::to_string(moisture_percent(*prow->assessment.value)) + "%";
          o.status_colour = theme::current().text_secondary;
        }
      }
      if (vm.detail_feedback) o.feedback = static_cast<int>(*vm.detail_feedback);
    } else {
      for (const auto& row : ov.rows) {
        if (o.stats.size() >= kMaxStats) break;
        o.stats.push_back(stat_of(&row, row.assessment.role, pin.kind));
      }
    }
    return o;
  }

  void update_heat_dim(bool behind) {
    if (heat_dimmed == behind || w.heat_image == nullptr) return;
    if (behind) {
      // Hide the whole image at once: no colours of another layer, and the refresh is the
      // background fill under the walls, labels and pins (D-047, D-052). Sprites captured the
      // old image, so they go too until the new one is revealed and they are recaptured.
      stop_reveal_timer();
      for (lv_obj_t* strip : heat_strips) lv_obj_set_hidden(strip, true);
      if (pulses) {
        pulses->set_veiled(true);
        pulses->mark_all_dirty(true);
      }
    } else if (heat_dimmed.has_value()) {
      // Reveal the new image a strip at a time, from the top.
      if (reveal_timer == nullptr)
        reveal_timer = lv_timer_create(on_reveal_tick, kRevealStepMs, this);
      if (reveal_timer == nullptr) {
        // No timer (LVGL out of memory): reveal everything at once rather than never.
        while (reveal_step_now()) {
        }
        finish_reveal();
      }
    }
    count();
    heat_dimmed = behind;
  }

  static void on_reveal_tick(lv_timer_t* t) {
    static_cast<Impl*>(lv_timer_get_user_data(t))->reveal_step();
  }

  /// Shows the next hidden strip; false when none was left (and the reveal is finished).
  bool reveal_step_now() {
    for (lv_obj_t* strip : heat_strips) {
      if (lv_obj_is_hidden(strip)) {
        lv_obj_set_hidden(strip, false);
        return true;
      }
    }
    return false;
  }

  void reveal_step() {
    if (reveal_step_now()) return;
    stop_reveal_timer();
    finish_reveal();
  }

  // The new image is whole again: sprites are captured against it before they reappear.
  void finish_reveal() {
    if (pulses) {
      pulses->mark_all_dirty(true);
      pulses->set_veiled(false);
    }
  }

  void stop_reveal_timer() {
    if (reveal_timer != nullptr) lv_timer_delete(reveal_timer);
    reveal_timer = nullptr;
  }

  /// The sidebar takes the HUD column: the thirsty list is hidden while it is open, and shown
  /// again (rewritten by the next update_hud()) when it closes (D-083).
  bool sidebar_open() const {
    return layout.form == DetailForm::Sidebar && overlay_look.has_value() && overlay_look->open;
  }

  void set_hud_shown(bool shown) {
    set_hidden(hud_title, !shown);
    if (shown) {
      hud_look.reset();  // update_hud() rewrites every card, the count and "+N more"
      return;
    }
    set_hidden(w.hud_count, true);
    set_hidden(w.hud_empty, true);
    for (lv_obj_t* c : w.hud_card) set_hidden(c, true);
    set_hidden(w.hud_more, true);
  }

  void update_overlay(const ViewModel& vm, Timestamp now, bool restamped) {
    OverlayLook o = overlay_of(vm, now, restamped);
    // The rows' places follow the pin's shape, which the second graph is part of: placed before
    // anything is written, and whether or not anything else changed.
    if (o.open) {
      place_detail(DetailShape{o.pot, static_cast<int>(o.stats.size()), vm.overlay_history[1].kept,
                               o.soil_rule, o.feedback >= 0});
    }
    if (overlay_look.has_value() && *overlay_look == o) return;
    const OverlayLook* prev = overlay_look.has_value() ? &*overlay_look : nullptr;
    if (prev == nullptr || prev->open != o.open) {
      set_hidden(w.detail, !o.open);
      if (layout.form == DetailForm::Sidebar && (prev != nullptr || o.open)) set_hud_shown(!o.open);
      if (layout.form != DetailForm::Sidebar) set_map_suspended(o.open);
    }
    if (o.open) {
      // Opening, or switching to another pin, rewrites every group; otherwise only the groups
      // whose shown state changed (a minute passing touches the seen time and nothing else).
      const bool all = prev == nullptr || !prev->open || prev->pin != o.pin || prev->pot != o.pot;
      const Pin& pin = config.pins[o.pin];
      if (all || prev->title != o.title) set_text(w.overlay_title, o.title);
      if (layout.seen.shown()) {
        if (all || prev->room != o.room) set_text(w.overlay_subtitle, o.room);
        if (all || prev->seen != o.seen) set_text(w.overlay_seen, o.seen);
      } else if (all || prev->room != o.room || prev->seen != o.seen) {
        set_text(w.overlay_subtitle, o.seen.empty() ? o.room : o.room + "   " + o.seen);
      }
      if (w.detail_count != nullptr && (all || prev->thirsty != o.thirsty)) {
        set_text(w.detail_count, o.thirsty > 0 ? std::to_string(o.thirsty) : std::string());
      }
      if (all) {
        set_hidden(overlay_disc.holder, !o.pot);
        set_hidden(overlay_dot_face, o.pot);
        set_hidden(w.overlay_thirst, !o.pot);
      }
      if (o.pot) {
        if (all || prev->ring_permille != o.ring_permille ||
            prev->status_colour != o.status_colour) {
          set_ring(overlay_disc, o.ring_permille, o.status_colour);
        }
        if (all || prev->stale != o.stale) {
          if (pin.kind == PinKind::Plant) {
            const lv_image_dsc_t* photo = photo_for(pin, 2 * kOverlayDiscRadius);
            const lv_image_dsc_t* round = rounded_overlay_photo(pin, photo, layout.disc.w);
            // Without the round copy (no memory for it) the photo shows as it is if it is the
            // disc's size; an RGB565 photo of another size (the 128 px one in the sidebar's
            // 96 px disc) would need scaling, which the panel cannot do (D-039: it would draw
            // nothing), so the leaf shows instead.
            if (round == nullptr && photo != nullptr &&
                photo->header.cf == LV_COLOR_FORMAT_RGB565 &&
                (static_cast<int>(photo->header.w) != layout.disc.w ||
                 static_cast<int>(photo->header.h) != layout.disc.h)) {
              photo = nullptr;
            }
            set_disc_image(overlay_disc, round != nullptr ? round : photo,
                           o.stale ? &overlay_leaf_stale : &overlay_leaf);
            // A photo already cut round over the card needs no clipping mask (D-056).
            lv_obj_set_style_clip_corner(overlay_disc.face, round == nullptr, 0);
            lv_obj_set_style_bg_opa(overlay_disc.face,
                                    round == nullptr ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
          } else {
            set_disc_image(overlay_disc, nullptr, nullptr);
          }
          count();
        }
        if (all || prev->verdict != o.verdict || prev->status_colour != o.status_colour) {
          set_text(w.overlay_verdict, o.verdict);
          lv_obj_set_style_text_color(w.overlay_verdict, hex(o.status_colour), 0);
          // The label and the verdict share one line: in the sidebar's 312 px the long verdicts
          // ("40%  water soon") leave room for "Moisture" only.
          const char* label = "Soil moisture";
          if (text_width(label, deps.fonts.px20) + 16 + text_width(o.verdict, deps.fonts.px24) >
              layout.thirst.w) {
            label = "Moisture";
          }
          if (std::string(lv_label_get_text(thirst_label)) != label) {
            lv_label_set_text_static(thirst_label, label);
            count();
          }
        }
        if (all || prev->bar_permille != o.bar_permille || prev->status_colour != o.status_colour) {
          if (o.bar_permille >= 0) {
            lv_obj_set_width(overlay_bar_fill,
                             std::max(kDetailThirstBarH, layout.thirst.w * o.bar_permille / 1000));
            lv_obj_set_style_bg_color(overlay_bar_fill, hex(o.status_colour), 0);
          }
          set_hidden(overlay_bar_fill, o.bar_permille < 0);
        }
        if (all || prev->happy_lo != o.happy_lo || prev->happy_hi != o.happy_hi) {
          if (o.happy_lo >= 0) {
            lv_obj_set_x(overlay_bar_happy, layout.thirst.w * o.happy_lo / 100);
            lv_obj_set_width(overlay_bar_happy, layout.thirst.w * (o.happy_hi - o.happy_lo) / 100);
            set_text(w.overlay_happy, "happy " + std::to_string(o.happy_lo) + " to " +
                                          std::to_string(o.happy_hi) + "%");
          } else {
            set_text(w.overlay_happy, "");
          }
          set_hidden(overlay_bar_happy, o.happy_lo < 0);
        }
      } else if (all || prev->stale != o.stale) {
        lv_obj_set_style_bg_color(
            overlay_dot, hex(o.stale ? theme::current().stale : theme::current().text_primary), 0);
        count();
      }
      if (o.soil_rule && (all || prev->soil_note != o.soil_note)) {
        lv_label_set_text(w.overlay_soil_note, o.soil_note.data());
        count();
      }
      if (o.feedback >= 0 && (all || prev->feedback != o.feedback)) {
        const auto phase = static_cast<FeedbackPhase>(o.feedback);
        lv_label_set_text_static(w.detail_feedback_label, feedback_label(phase));
        lv_obj_set_style_text_color(w.detail_feedback_label, hex(feedback_colour(phase)), 0);
        lv_obj_center(w.detail_feedback_label);
        count();
      }
      for (std::size_t i = 0; i < kMaxStats; ++i) {
        const bool used = i < o.stats.size();
        const bool was_used = prev != nullptr && i < prev->stats.size();
        if (!all && used == was_used && (!used || prev->stats[i] == o.stats[i])) continue;
        set_text(w.overlay_stat_label[i], used ? o.stats[i].label : std::string());
        set_text(w.overlay_stat_value[i], used ? o.stats[i].value : std::string());
        if (used) {
          lv_obj_set_style_text_color(w.overlay_stat_value[i], hex(o.stats[i].colour), 0);
        }
      }
    }
    overlay_look = std::move(o);
  }
};

// ------------------------------------------------------------------------------------------------

Screen::ThemeHold::ThemeHold() {
  theme::detail::screen_born();
}
Screen::ThemeHold::~ThemeHold() {
  theme::detail::screen_died();
}

Screen::Screen(lv_obj_t* parent, const Config& config, const lv_image_dsc_t* heat_image,
               ScreenDeps deps)
    : impl_(std::make_unique<Impl>(parent, config, heat_image, std::move(deps))) {}

Screen::~Screen() {
  if (impl_ && impl_->w.root != nullptr) lv_obj_delete(impl_->w.root);
}

void Screen::update(const ViewModel& vm, const HeaderText& header, Timestamp now,
                    const SourceStatus& status) {
  if (impl_->w.root == nullptr) return;  // the tree went with its parent
  impl_->sync_heat_source();
  impl_->update_header(header, status.offline);
  impl_->update_heat_dim(status.heat_behind);
  impl_->update_baked(status.heat_baked);
  impl_->update_tabs(vm);
  // The shown layer's cut of the ring tiles, before any ring of it starts (D-085).
  if (impl_->pulses) impl_->pulses->set_layer(index_of(vm.active_layer));
  impl_->update_rooms(vm);
  impl_->update_pins(vm);
  // The detail first: an open sidebar takes the HUD's column (update_hud() then does nothing).
  impl_->update_overlay(vm, now, status.restamped);
  impl_->update_hud(vm);
  impl_->update_graphs(vm);
}

void Screen::invalidate_heat() {
  if (impl_->w.heat_image == nullptr) return;
  impl_->sync_heat_source();
  // A repaint the embedder asks for (a layer change, or the host rewriting in place): another
  // layer's colours may be under every sprite, so they step aside until recaptured.
  if (impl_->pulses) impl_->pulses->mark_all_dirty(true);
  lv_obj_invalidate(impl_->w.heat_image);
}

bool Screen::prepare_step() {
  if (impl_->w.root == nullptr) return false;
  // Under an open takeover nothing is captured or built: the bake and the sprites render the
  // map, which is hidden, and memory stays as it is until the takeover closes (D-083).
  if (impl_->map_suspended) return false;
  // The bake first: sprites captured afterwards see the final map.
  if (impl_->bake && impl_->bake->prepare_step()) return true;
  if (impl_->pulse_mode == PulseMode::Off) return false;
  return impl_->pulses && impl_->pulses->prepare_step();
}

void Screen::set_pulse_mode(PulseMode mode) {
  impl_->pulse_mode = mode;
  if (impl_->pulses) impl_->pulses->set_frozen(mode == PulseMode::Still);
}

void Screen::set_sprite_builds_paused(bool paused) {
  if (impl_->pulses) impl_->pulses->set_paused(paused);
}

bool Screen::bake_ready() const {
  return impl_->bake && impl_->bake->ready();
}

bool Screen::bake_rows(std::uint16_t* image, std::int32_t stride, std::int32_t row_begin,
                       std::int32_t row_end) const {
  return impl_->bake && impl_->bake->apply(image, stride, row_begin, row_end);
}

void Screen::set_frames_deferred(bool deferred) {
  // Undeferred, the pulse clock invalidates tiles itself: nothing may stay admitted.
  if (!deferred && impl_->deps.present_table != nullptr) impl_->deps.present_table->revoke_all();
  if (!impl_->pulses) return;
  impl_->pulses->set_defer(deferred);
  if (deferred) return;
  // Frames the clock listed while deferred go to LVGL now, as an undeferred tick shows them
  // (descriptor moved, tile invalidated): left listed, show_due_frames() would admit them again.
  for (const detail::PulseLayer::Due& d : impl_->pulses->take_due()) {
    d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
    if (impl_->w.root != nullptr && d.image != nullptr) lv_obj_invalidate(d.image);
  }
}

void Screen::show_due_frames(Presenter& presenter, ShownFrames* tally) {
  if (impl_->w.root == nullptr || !impl_->pulses) return;
  // Under an open takeover the pulse layer chooses no frame: nothing to show, check or admit.
  if (impl_->map_suspended) return;
  // A fallback invalidates the whole tile, and LVGL repaints the whole screen past 32 areas
  // pending. The main loop calls this on every pass, several times between two refreshes, so the
  // limit is on what is pending now (whatever invalidated it): past kMaxPendingAreas the
  // remaining frames wait for a call after the next refresh.
  constexpr std::uint32_t kMaxPendingAreas = 20;
  ShowTiming timing;
  timing.micros = impl_->deps.micros;
  const std::uint32_t t0 = timing.micros != nullptr ? timing.micros() : 0U;
  struct Totals {
    ShownFrames* tally;
    ShowTiming& timing;
    std::uint32_t t0;
    ~Totals() {
      if (tally == nullptr) return;
      tally->checks += timing.checks;
      tally->check_us += timing.check_us;
      tally->present_us += timing.present_us;
      tally->presented_px += timing.presented_px;
      if (timing.micros != nullptr) tally->elapsed_us += timing.micros() - t0;
    }
  } totals{tally, timing, t0};
  lv_display_t* disp = lv_obj_get_display(impl_->w.root);
  PresentTable* table = impl_->deps.present_table;
  // The pieces' positions were taken when the layer was built; a map that has moved since (the
  // embedder moved the Screen's parent, which it must not) would have them pushed where the map
  // was. Then nothing is admitted and every frame falls back to invalidation.
  bool moved = false;
  if (table != nullptr) {
    lv_area_t now;
    lv_obj_get_coords(impl_->w.map, &now);
    moved = now.x1 != impl_->map_at_build.x || now.y1 != impl_->map_at_build.y;
    if (moved) table->revoke_all();
    impl_->follow_detail(*table);
  }
  const BulkVector<detail::PulseLayer::Due>& due = impl_->pulses->take_due();
  for (const detail::PulseLayer::Due& d : due) {
    if (table != nullptr && table->frozen(d.slot)) {
      // The open detail touches it (a safety net, D-083): it stays on the frame it shows, which is
      // what the panel shows and what any LVGL repaint there draws. Nothing is pushed, drawn or
      // checked.
      if (tally != nullptr) ++tally->frozen;
      continue;
    }
    if (table != nullptr && table->published(d.slot)) {
      // Admitted: the player pushes it. LVGL's copy follows, for any repaint of its own.
      d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
      if (tally != nullptr) ++tally->presented;
      continue;
    }
    if (disp != nullptr && disp->inv_p >= kMaxPendingAreas) {
      impl_->pulses->requeue(d);
      continue;
    }
    if (table != nullptr && table->refused(d.slot)) {
      // Refused as partly covered, and nothing has changed over it since: LVGL draws it,
      // without the check being run again (it is released by a change there).
      d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
      impl_->invalidate_own(d.image);
      if (tally != nullptr) {
        ++tally->invalidated;
        ++tally->blocked[static_cast<std::size_t>(PresentBlock::Covered)];
      }
      continue;
    }
    if (table != nullptr && impl_->detail_was_open) {
      lv_area_t a;
      lv_obj_get_coords(d.image, &a);
      bool stop = reaches_into(impl_->w.detail, a);
      if (!stop) {
        // A piece of a ring that is still (another of its pieces frozen) stops with it.
        for (const auto& m : impl_->pulses->freeze_group(d.slot, d.frame, false)) {
          stop = stop || table->frozen(m.slot);
        }
      }
      if (stop) {
        // The detail touches it: frozen on this frame, drawn once by LVGL so the panel shows
        // exactly what its descriptor holds (the player may have pushed a frame either side of
        // it), then nothing until the detail closes or something changes over it (D-082). And
        // every piece of every ring it belongs to with it, on the same moment, so a ring is
        // animated or still as a whole (D-085: a ring is several pieces now).
        d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
        for (const auto& m : impl_->pulses->freeze_group(d.slot, d.frame)) {
          if (table->frozen(m.slot)) continue;
          impl_->invalidate_own(m.image);
          table->freeze(m.slot, m.area.x1, m.area.y1, lv_area_get_width(&m.area),
                        lv_area_get_height(&m.area));
        }
        if (tally != nullptr) ++tally->frozen;
        continue;
      }
    }
    PresentBlock why = PresentBlock::Ok;
    if (table != nullptr) {
      // Checked once, then admitted: the player pushes this piece by the clock from now on, and
      // later frames only move its descriptor (above) until something revokes it (D-082).
      d.dsc->data = reinterpret_cast<const std::uint8_t*>(d.frame);
      const std::uint32_t c0 = timing.micros != nullptr ? timing.micros() : 0U;
      why = present_check(d.image, *d.dsc);
      ++timing.checks;
      if (timing.micros != nullptr) timing.check_us += timing.micros() - c0;
      AnimPiece piece;
      if (why == PresentBlock::Ok && !moved && impl_->pulses->anim_piece(d.slot, piece) &&
          presenter.accepts(piece.x, piece.y, piece.w, piece.h)) {
        table->publish(d.slot, piece);
        if (tally != nullptr) {
          ++tally->presented;
          ++tally->admitted;
        }
        continue;
      }
      if (why == PresentBlock::Covered && !moved) {
        // Something other than the detail is drawn over it: LVGL draws it with each frame,
        // checked again only once something changes there (PresentTable::refuse()).
        lv_area_t a;
        lv_obj_get_coords(d.image, &a);
        table->refuse(d.slot, a.x1, a.y1, lv_area_get_width(&a), lv_area_get_height(&a));
        impl_->invalidate_own(d.image);
        if (tally != nullptr) {
          ++tally->invalidated;
          ++tally->blocked[static_cast<std::size_t>(PresentBlock::Covered)];
        }
        continue;
      }
      lv_obj_invalidate(d.image);
      if (tally != nullptr) {
        ++tally->invalidated;
        const auto k = static_cast<std::size_t>(why);
        if (k < tally->blocked.size()) ++tally->blocked[k];
      }
      continue;
    }
    const TileShown shown = show_tile_frame(d.image, *d.dsc, d.frame, presenter, &why, &timing);
    if (tally == nullptr) continue;
    if (shown == TileShown::Presented) {
      ++tally->presented;
    } else {
      ++tally->invalidated;
      const auto k = static_cast<std::size_t>(why);
      if (k < tally->blocked.size()) ++tally->blocked[k];
    }
  }
  if (table != nullptr && (!impl_->planned || table->membership() != impl_->planned_membership)) {
    impl_->replan(*table, presenter);
  }
  if (tally != nullptr) tally->batches = impl_->last_batches;
}

std::vector<lv_obj_t*> Screen::pulse_ring_pieces(std::size_t pin) const {
  std::vector<lv_obj_t*> out;
  if (!impl_->pulses) return out;
  for (std::size_t i : impl_->pulses->pieces_of_ring(pin)) {
    out.push_back(impl_->pulses->piece_view(i).image);
  }
  return out;
}

PulseCounters Screen::pulse_counters() const {
  PulseCounters c;
  if (!impl_->pulses) return c;
  const detail::PulseStats s = impl_->pulses->stats();
  c.frames = s.frames;
  c.dropped = s.dropped;
  c.captures = s.captures;
  c.tile_bytes = s.tile_bytes;
  c.rings_shown = s.rings_shown;
  c.rooms_animated = s.rooms_animated;
  c.frame_us = s.frame_us;
  c.prepare_us = s.prepare_us;
  c.frame_divisor = s.frame_divisor;
  c.frame_rate3 = s.frame_rate3;
  c.need_bytes = s.need_bytes;
  c.budget_bytes = s.budget_bytes;
  c.not_ready = s.not_ready;
  c.alloc_failures = s.alloc_failures;
  c.builds_paused = s.paused;
  c.sets_built = s.sets_built;
  c.sets_discarded = s.sets_discarded;
  c.sets_kept = s.sets_kept;
  c.composed_px = s.composed_px;
  c.captured_px = s.captured_px;
  c.ring_units = s.ring_units;
  c.ring_unit_px = s.ring_unit_px;
  c.ring_pieces = s.ring_pieces;
  c.ring_slivers = s.ring_slivers;
  c.crowded_pieces = s.crowded_pieces;
  c.starved_units = s.starved_units;
  return c;
}

bool Screen::verify_pulse_frames(const char** why) {
  return !impl_->pulses || impl_->pulses->verify_shown(why);
}

std::uint32_t Screen::pulse_canary_failures() const {
  return impl_->pulses ? impl_->pulses->check_canaries() : 0U;
}

std::size_t Screen::writes() const {
  return impl_->writes;
}

std::size_t Screen::history_columns() const {
  return static_cast<std::size_t>(impl_->graph_columns);
}

const ScreenWidgets& Screen::widgets() const {
  return impl_->w;
}

}  // namespace hearthmap::ui
