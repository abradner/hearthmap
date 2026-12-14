// screen.h — the LVGL object tree for one hearthmap screen, driven by core's ViewModel.
//
// Construction builds everything that depends only on the config (rooms, walls, labels, one
// widget per pin, the HUD card pool, the detail panel). update() then changes only what differs
// from the previous update: it compares what each widget would show and touches LVGL only where
// that changed. Nothing is rebuilt per update except the layer tabs, and those only when the set of
// enabled layers changes.
//
// The Screen draws; it does not decide (AGENTS.md principle 2). Its only inputs are the config,
// the view model, the header text, `now` (for "seen N min ago") and the embedder's SourceStatus.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/ui/fonts.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/ports.h"
#include "hearthmap/ui/present.h"
#include "hearthmap/ui/sprite_composer.h"
#include "hearthmap/ui/worker.h"
#include "hearthmap/view_model.h"
#include "lvgl.h"

namespace hearthmap::ui {

/// Text for the top bar, formatted by the embedder (it owns the clock and the time zone).
struct HeaderText {
  std::string clock;    ///< e.g. "09:00"
  std::string summary;  ///< e.g. "House 21.4°   52% RH   PM2.5 6"
};

/// What the embedder knows about its sources and its heat image that the view model does not
/// carry (docs/decisions.md D-046). None of it is a judgement core could make: it describes the
/// plumbing around core, so it stays out of the ViewModel. The defaults are the host's: a fixture
/// whose timestamps are the source's own, nothing to be disconnected from, and a heat image that
/// is always drawn for the layer shown.
struct SourceStatus {
  /// The readings' source is disconnected (on the panel: Home Assistant's API connection with
  /// its state subscription is down). The top bar shows "Offline" in the warn colour instead of
  /// the house summary, until a later update clears it.
  bool offline = false;
  /// The readings' last_updated were set by the embedder, not the source: the device re-stamps
  /// every value while connected (readings.h, D-012), so its "last seen" would always read "just
  /// now". The overlay then shows the room only, with no "seen" time.
  bool restamped = false;
  /// The heat image does not show the view model's active layer yet (a rebuild for the newly
  /// selected layer is in progress, or no image has been drawn). The heat image is hidden (the map
  /// shows the background under walls, labels and pins) until an update clears it, then revealed in
  /// bands over about half a second, so a layer's colours are never shown under another
  /// layer's tab (D-052).
  bool heat_behind = false;
  /// The heat image shown carries the walls and room labels (Screen::bake_rows() ran over all
  /// of it). The wall and label objects are then hidden, so LVGL no longer draws them (D-055).
  bool heat_baked = false;
};

/// The Screen's bulk storage (sprites, the bake, images) comes from the memory port
/// (hearthmap/ui/memory.h, D-064): install the embedder's before constructing a Screen.
struct ScreenDeps {
  Fonts fonts;
  EventSink* sink = nullptr;              ///< Required.
  const ImageProvider* photos = nullptr;  ///< Optional: nullptr draws every plant as a leaf.
  /// Optional: how sprite frames are composed (D-054). nullptr: plain C++
  /// (cpu_sprite_composer()).
  const SpriteComposer* sprite_composer = nullptr;
  /// Memory the pulse sprites may hold, bytes (D-053, D-054). 0: 2 MiB. Pulsing pins and rooms
  /// past it show their badge or a steady state instead of an animation.
  std::size_t pulse_memory_bytes = 0;
  /// Optional: a microsecond clock, so pulse_counters() can say how long frames and captures
  /// take (the panel's perf log). ui_lvgl reads no clock of its own.
  std::uint32_t (*micros)() = nullptr;
  /// Memory the map bake may hold, bytes (D-055; 3 per map pixel). 0: 4 MiB. Without enough,
  /// walls and labels stay LVGL objects.
  std::size_t bake_memory_bytes = 0;
  /// Keep at most 1/N of the pulse frames per cycle (1, 2, 4 or 8), whatever memory allows. For
  /// tests, and for a target that wants the memory back.
  std::uint32_t pulse_min_divisor = 1;
  /// Optional: where pulse sprites' tables and frames are computed (D-069), its Sprites lane
  /// used by this Screen alone, outliving it. nullptr: inline, a step per prepare_step(), as
  /// before. Captures always happen in prepare_step(), on the caller (they render through LVGL).
  Worker* worker = nullptr;
  /// Optional: where deferred pulse frames are admitted once checked (D-082), instead of being
  /// checked and presented one by one; a FramePlayer over the same table pushes them. Outlives
  /// the Screen, which sizes it (PresentTable::reserve) and revokes everything in it before it
  /// frees anything a piece points at. Its lock must be the one the player and LVGL's flushes
  /// take. The Screen also revokes every piece an LVGL invalidation touches, from a display
  /// event callback registered at construction: register any rounder before it.
  PresentTable* present_table = nullptr;
};

/// How pulse sprites run (Screen::set_pulse_mode()).
enum class PulseMode : std::uint8_t { Animated, Still, Off };

/// The pulse sprites' counters (D-053), for an embedder's performance log.
struct PulseCounters {
  std::uint32_t frames = 0;    ///< ring frames and room steps shown since construction
  std::uint32_t dropped = 0;   ///< ring frames skipped because the clock moved on
  std::uint32_t captures = 0;  ///< sprite backgrounds rendered since construction
  std::size_t tile_bytes = 0;  ///< memory the sprites hold now
  std::size_t rings_shown = 0;
  std::size_t rooms_animated = 0;
  std::uint64_t frame_us = 0;       ///< composing frames, in LVGL's timer (with ScreenDeps::micros)
  std::uint64_t prepare_us = 0;     ///< in prepare_step() (with ScreenDeps::micros)
  std::uint32_t frame_divisor = 1;  ///< 1: full frame rate; 2, 4, 8: fewer frames to fit memory
  /// The rate step in thirds of a divisor: 3 full (48 ring frames a cycle, 30/s), 4 for 4/3
  /// (36, 22.7/s), 6, 12, 24. frame_divisor is this / 3, rounded down.
  std::uint32_t frame_rate3 = 3;
  /// What every step (3, 4, 6, 12, 24) would hold at its peak now, and the budget (D-053).
  std::array<std::size_t, 5> need_bytes{};
  std::size_t budget_bytes = 0;
  std::uint32_t not_ready = 0;       ///< frames held back: set incomplete, or index out of range
  std::uint32_t alloc_failures = 0;  ///< sprite buffers the memory port refused (D-064)
  bool builds_paused = false;        ///< Screen::set_sprite_builds_paused() is in force
  std::uint32_t sets_built = 0;      ///< frame sets composed and adopted
  std::uint32_t sets_discarded = 0;  ///< built for inputs that changed meanwhile, thrown away
  std::uint32_t sets_kept = 0;       ///< recaptures that changed nothing: no set rebuilt
  std::uint64_t composed_px = 0;     ///< pixels of every frame composed since construction
  std::uint64_t captured_px = 0;     ///< pixels rendered by sprite captures since construction
  std::size_t ring_units = 0;        ///< sprite units that hold ring frames now (D-085)
  std::size_t ring_unit_px = 0;      ///< and their pixels
  std::size_t ring_pieces = 0;       ///< ring pieces in the shown layer's cut (D-085)
  std::size_t ring_slivers = 0;      ///< of those, with a side of 8 px or less
  std::size_t crowded_pieces = 0;    ///< pieces more rings or rooms can reach than one composes
  /// Sprite units the memory port refused a buffer, now (D-085): freed (what needs them hidden),
  /// asked again on a timer.
  std::size_t starved_units = 0;
};

/// Raw pointers to the widgets, for tests and for embedders that want to restyle. Owned by the
/// Screen; valid until it is destroyed (tab pointers until the tab set changes).
struct ScreenWidgets {
  lv_obj_t* root = nullptr;
  /// Everything but the detail panel (top bar, map, HUD), under the root: hidden while a takeover
  /// is open (D-083).
  lv_obj_t* base = nullptr;
  lv_obj_t* clock = nullptr;
  lv_obj_t* summary = nullptr;
  std::vector<lv_obj_t*> tabs;        ///< One per ViewModel::tabs entry, same order.
  lv_obj_t* map = nullptr;            ///< Click target for TapMap; at canvas.map_area.
  lv_obj_t* heat_image = nullptr;     ///< Container of the heat image's strip images (D-052).
  std::vector<lv_obj_t*> room_pulse;  ///< Per room, config order. Hidden when not pulsing.
  lv_obj_t* outline_pulse = nullptr;  ///< Every room outline's tiles (cells of a grid).
  std::vector<lv_obj_t*> room_label;  ///< Per room, config order.
  std::vector<lv_obj_t*> pin;         ///< Per pin, config order: the pin's container.
  std::vector<lv_obj_t*> pin_value;   ///< Per pin: value label (plain pins), else nullptr.
  std::vector<lv_obj_t*> pin_badge;   ///< Per pin: warn/danger badge.
  /// Per pin: an empty marker the size and place of its danger ring's tile, shown while the ring
  /// is (it draws nothing; the ring's pixels are drawn by `ring_pulse`'s pieces, D-085).
  std::vector<lv_obj_t*> pin_pulse;
  lv_obj_t* ring_pulse = nullptr;   ///< Every danger ring's pieces (a fixed cut of their tiles).
  std::vector<lv_obj_t*> pin_ring;  ///< Per pin: moisture arc (plant/soil pins), else nullptr.
  lv_obj_t* hud_count = nullptr;
  lv_obj_t* hud_empty = nullptr;
  std::vector<lv_obj_t*> hud_card;  ///< Pool of config.hud.max_items cards.
  std::vector<lv_obj_t*> hud_name;
  std::vector<lv_obj_t*> hud_room;
  std::vector<lv_obj_t*> hud_percent;
  lv_obj_t* hud_more = nullptr;
  /// The selected pin's detail panel (D-083; "overlay" in the names below is its old name), in
  /// the placement the config resolves to (detail_placement()): the sidebar's card in the HUD
  /// column, or the takeover's over the whole canvas. Hidden while nothing is selected; never
  /// over the visible map.
  lv_obj_t* detail = nullptr;
  lv_obj_t* overlay_card = nullptr;  ///< the panel's opaque card (the same object as `detail`)
  /// Its close control, sending Touch::detail_close(): the sidebar's back pill ("‹  Thirsty
  /// plants" and the count) or the takeover's round cross, top right.
  lv_obj_t* detail_close = nullptr;
  lv_obj_t* detail_count = nullptr;  ///< the back pill's count; empty when nothing is thirsty
  /// The feedback button (D-086), sending Touch::detail_feedback(), and its label: shown when the
  /// view model offers it (ViewModel::detail_feedback), beside the back pill or left of the
  /// takeover's close control.
  lv_obj_t* detail_feedback = nullptr;
  lv_obj_t* detail_feedback_label = nullptr;
  lv_obj_t* overlay_title = nullptr;
  /// The room; in a takeover form the room and the seen time ("Kitchen   seen 5 min ago").
  lv_obj_t* overlay_subtitle = nullptr;
  lv_obj_t* overlay_seen = nullptr;    ///< the sidebar's seen time, a line of its own
  lv_obj_t* overlay_thirst = nullptr;  ///< Thirst row container (plant and soil pins only).
  lv_obj_t* overlay_verdict = nullptr;
  lv_obj_t* overlay_happy = nullptr;
  /// The plateau soil rule's note under the moisture block (D-086): "now 14%, last night 31%".
  lv_obj_t* overlay_soil_note = nullptr;
  std::vector<lv_obj_t*> overlay_stat_label;
  std::vector<lv_obj_t*> overlay_stat_value;
  /// The main history graph (D-081): its title ("Soil moisture, 7 days"), the window's low and
  /// high on the title's line, an opaque RGB565 image hidden unless the graph is available (then
  /// "No history yet", or why it is not shown, sits in its place), and the time axis under it:
  /// "-7d", a weekday letter at each day tick that clears the ends, and the newest value.
  lv_obj_t* overlay_history_title = nullptr;
  lv_obj_t* overlay_history_range = nullptr;
  /// The scale's top and bottom values, at the plot's left (the scale moves with the data).
  lv_obj_t* overlay_history_scale_hi = nullptr;
  lv_obj_t* overlay_history_scale_lo = nullptr;
  lv_obj_t* overlay_sparkline = nullptr;
  lv_obj_t* overlay_history_none = nullptr;
  lv_obj_t* overlay_history_start = nullptr;
  lv_obj_t* overlay_history_now = nullptr;
  std::vector<lv_obj_t*> overlay_history_days;  ///< kHistoryMaxDayTicks letters
  /// The second, smaller graph (a climate pin's other quantity): title, low / high / newest on
  /// the title's line, image, "No history yet". All hidden when the pin keeps no second series.
  lv_obj_t* overlay_history2_title = nullptr;
  lv_obj_t* overlay_history2_range = nullptr;
  lv_obj_t* overlay_history2_scale_hi = nullptr;
  lv_obj_t* overlay_history2_scale_lo = nullptr;
  lv_obj_t* overlay_sparkline2 = nullptr;
  lv_obj_t* overlay_history2_none = nullptr;
};

class Screen {
 public:
  /// Builds the tree under `parent` (normally lv_screen_active()), at the parent's origin, sized
  /// to config.canvas, in theme::current()'s colours, which it keeps for its whole life:
  /// theme::select() is refused while any Screen exists (D-084). `config` must outlive the Screen.
  /// `heat_image` describes the caller's RGB565 buffer (HeatRasterizer's size); the Screen shows it
  /// but never writes it. The parent must not move afterwards: the pulse sprites' captures, the map
  /// bake and the pieces a present table holds are in display coordinates taken here. If it does
  /// move, no piece is admitted to the present table any more (every frame falls back to
  /// invalidation).
  Screen(lv_obj_t* parent, const Config& config, const lv_image_dsc_t* heat_image, ScreenDeps deps);
  ~Screen();
  Screen(const Screen&) = delete;
  Screen& operator=(const Screen&) = delete;

  /// Show `vm`. Only widgets whose shown state differs from the previous call are touched.
  void update(const ViewModel& vm, const HeaderText& header, Timestamp now,
              const SourceStatus& status);
  /// The columns to ask core for, HistorySource::columns: the graphs' plot width in pixels in
  /// this config's detail placement (312 in the sidebar), at most a week's 336 buckets, which a
  /// wider plot spreads without stairs (D-081, D-083).
  std::size_t history_columns() const;

  /// update() with the host's SourceStatus (all false).
  void update(const ViewModel& vm, const HeaderText& header, Timestamp now) {
    update(vm, header, now, SourceStatus{});
  }

  /// Tell LVGL the caller rewrote the heat image buffer.
  void invalidate_heat();

  /// One bounded unit of sprite preparation (capturing what lies under one pulse, a software
  /// render of about 112 x 112 px): call it from sliced work until it returns false. Pulses are
  /// not shown until their sprite is prepared; after a change under a sprite it shows its old
  /// background until prepared again. Never called from inside an LVGL event.
  bool prepare_step();
  PulseCounters pulse_counters() const;
  /// The images of the pieces that draw pin `pin`'s danger ring (its tile's pieces, D-085), top
  /// to bottom, left to right. For tests.
  std::vector<lv_obj_t*> pulse_ring_pieces(std::size_t pin) const;
  /// Every pulse tile LVGL or a presenter may show points at a whole, composed frame of its own
  /// size, equal to that frame composed again. False, with the first problem in `why`. For
  /// tests: walks and recomposes every tile.
  bool verify_pulse_frames(const char** why = nullptr);
  /// Pulse frame sets whose guard words have changed (a write outside a set), now. Cheap: a few
  /// words per set; the panel checks it once a second.
  std::uint32_t pulse_canary_failures() const;

  /// How the pulse frames chosen since the last call were shown.
  struct ShownFrames {
    std::uint32_t presented = 0;
    std::uint32_t invalidated = 0;
    /// Per PresentBlock value, how often it stopped a present.
    std::array<std::uint32_t, 16> blocked{};
    /// present_check() calls and the time in them, the time in Presenter::present() and the
    /// pixels it accepted, and the whole of show_due_frames() (times with ScreenDeps::micros).
    std::uint32_t checks = 0;
    std::uint64_t check_us = 0;
    std::uint64_t present_us = 0;
    std::uint64_t presented_px = 0;
    std::uint64_t elapsed_us = 0;
    /// With a present table: pieces checked and admitted to it (counted in `presented` too,
    /// which then also counts frames of pieces already admitted, pushed by the player).
    std::uint32_t admitted = 0;
    /// Frames of pieces the open detail touches (none in normal operation since D-083: the
    /// rule stays as a safety net): neither presented nor invalidated, and the
    /// piece's descriptor left on the frame it shows (PresentTable::freeze(), D-082).
    std::uint32_t frozen = 0;
    std::uint32_t batches = 0;  ///< batches planned, the last time membership changed
  };
  /// With `deferred`, pulse frames are only chosen on LVGL's timer, and show_due_frames() shows
  /// them (D-058): call it from the main loop, outside LVGL callbacks. Without (the default),
  /// each frame is shown by invalidating its tile at once. Turning it off revokes every admitted
  /// piece and shows the frames already listed that way too, so none is admitted again.
  void set_frames_deferred(bool deferred);
  /// For bisecting a fault on the panel, not for normal use (D-063). Animated (the default) is
  /// the normal behaviour. Still composes and keeps every frame as usual but never advances them:
  /// each tile shows one fixed frame. Off never captures or composes a sprite (the map bake still
  /// runs), so pulses hold no frame memory and show nothing. Set it before the first update().
  void set_pulse_mode(PulseMode mode);
  /// Paused, no new sprite frames are built (a set being built is dropped and built again once
  /// resumed); pulses that already have frames keep playing, the rest wait. The embedder pauses
  /// when memory runs short, so the animation degrades instead of anything else (D-064).
  void set_sprite_builds_paused(bool paused);
  /// Shows every pulse frame chosen since the last call through `presenter` (present_check() and
  /// show_tile_frame(); an invalidation where it cannot present). Adds to `tally` when given.
  /// With ScreenDeps::present_table a piece is instead checked once and admitted to the table
  /// (the player pushes it from then on), and its later frames only move its descriptor until
  /// something revokes it; batches are replanned for `presenter` when admission changed.
  void show_due_frames(Presenter& presenter, ShownFrames* tally = nullptr);

  /// The walls and labels have been rendered for baking (by prepare_step()).
  bool bake_ready() const;
  /// Lay the walls and labels over rows [row_begin, row_end) of a freshly rasterised heat image
  /// (the size of the map area, `stride` pixels per row). Returns false, writing nothing, until
  /// bake_ready(). Pure pixel work: safe from the embedder's sliced heat steps.
  bool bake_rows(std::uint16_t* image, std::int32_t stride, std::int32_t row_begin,
                 std::int32_t row_end) const;

  /// Counts LVGL property writes made by update(), for tests of the diffing (and a cheap
  /// "did anything change" signal for embedders).
  std::size_t writes() const;

  const ScreenWidgets& widgets() const;

 private:
  /// Counts this Screen in theme::live_screens() from before its tree is built until after
  /// everything of it is gone (declared before impl_, so destroyed after it).
  struct ThemeHold {
    ThemeHold();
    ~ThemeHold();
    ThemeHold(const ThemeHold&) = delete;
    ThemeHold& operator=(const ThemeHold&) = delete;
  };
  ThemeHold theme_hold_;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hearthmap::ui
