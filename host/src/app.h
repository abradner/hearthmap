// app.h — the host's composition of core and ui_lvgl: what the ESPHome component will do on the
// device, minus Home Assistant. Holds the one piece of UI state (core's UiState), turns queued
// UI events into the next state with core's apply(), and redraws through the Screen.
//
// Refresh path (docs/decisions.md D-022): view model, samples, field, cell colours and the heat
// image are all written into storage this object owns, so a warm refresh allocates nothing in
// core or in the rasterizer.
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "hearthmap/colour_scale.h"
#include "hearthmap/config.h"
#include "hearthmap/heat_field.h"
#include "hearthmap/history.h"
#include "hearthmap/readings.h"
#include "hearthmap/ui/heat_image.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/ports.h"
#include "hearthmap/ui/screen.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/view_model.h"
#include "json_config.h"
#include "lvgl.h"

namespace hearthmap::host {

/// The pulse sprites' budget on the panel, as the host models it: an estimate of what the panel
/// gets (its "boot: N KiB for pulse sprites" line: three quarters of the PSRAM left past the
/// reserve and the map bake), on the low side. The renderer and the perf proxy use it, so goldens
/// and budgets show the panel rather than a small target.
inline constexpr std::size_t kPanelPulseMemory = 8U * 1024U * 1024U;

class App final : public ui::EventSink {
 public:
  /// Builds the Screen under `parent`. `config` and `readings` are copied. `pulse_memory_bytes`
  /// is the pulse sprites' budget (0: the Screen's default, a small target's). `worker`
  /// (optional) computes sprite frames off the calling thread (D-069); nullptr: inline.
  /// `present_table` (optional, outliving the App) is where pulse frames are admitted once
  /// checked, for a FramePlayer to push (D-082).
  App(lv_obj_t* parent, Config config, Readings readings, Timestamp now, int utc_offset_minutes,
      const ui::ImageProvider* photos, std::size_t pulse_memory_bytes = 0,
      ui::Worker* worker = nullptr, ui::PresentTable* present_table = nullptr);

  /// ui::EventSink: queue only (LVGL is mid-callback).
  void on_ui_event(const UiEvent& event) override { pending_.push_back(event); }

  /// Apply queued events in order, then refresh. Returns how many were applied.
  std::size_t process_events();

  /// Rebuild the view model (and the heat image when the layer or data changed) and update.
  void refresh();

  /// Seeds each plant's history ring from `history` (json_config.h, FixtureHistory) through
  /// core's seed_history(), as the device seeds from Home Assistant's statistics, then refreshes.
  void seed_history(const FixtureHistory& history);

  void set_layer(Layer layer);
  /// Offers the detail's feedback button (D-086), as the panel does with `feedback: true`.
  /// `can_record`: whether a commit can be recorded (the panel: Home Assistant connected; the
  /// host records nothing, so false shows "Not saved", true "Saved"). The button's clock starts
  /// at 0 and moves only by advance_feedback().
  void offer_feedback(bool can_record);
  /// Moves the button's clock on by `ms` and commits what is due, then refreshes.
  void advance_feedback(std::uint32_t ms);
  /// Commits the host would have recorded (the panel fires its event for each).
  std::size_t feedback_records() const { return feedback_records_; }
  /// Rebuilds everything in `id`'s colours, as the panel does when its theme follows the sun
  /// (docs/decisions.md D-084): the Screen is destroyed (its sprites, bake, graphs and widgets
  /// with it), theme::select() runs, the heat colour tables are rebuilt from the new palette, and
  /// a new Screen is built and prepared, keeping UiState, readings and history. One theme's
  /// Screen in memory at a time. False (nothing changes) if select() refuses: another Screen
  /// exists in this process. `torn_down` (optional, for tests) runs between the old Screen's
  /// destruction and the new one's construction, when no Screen exists.
  bool set_theme(ui::theme::ThemeId id, const std::function<void()>& torn_down = {});
  /// New readings at `now`: the view model and the heat image are rebuilt, as the panel does
  /// when sensors change.
  void set_readings(Readings readings, Timestamp now);
  const UiState& ui_state() const { return state_; }
  const ViewModel& view_model() const { return vm_; }
  const History& history() const { return history_; }
  const ui::Screen& screen() const { return *screen_; }
  ui::Screen& screen() { return *screen_; }
  std::size_t heat_image_bytes() const { return heat_pixels_.size() * sizeof(Rgb565); }
  /// The heat image as last rendered (row-major, the canvas's size).
  const ui::BulkVector<Rgb565>& heat_pixels() const { return heat_pixels_; }
  std::size_t rasterizer_bytes() const { return raster_.working_bytes(); }

 private:
  void render_heat(Layer layer);
  HistorySource history_source() const;
  void build_luts();
  void build_screen();

  Config config_;
  Readings readings_;
  Timestamp now_;
  int utc_offset_minutes_;
  UiState state_;
  RoomMask mask_;
  ui::HeatRasterizer raster_;
  std::array<ColourLut, kLayerCount> luts_;
  std::vector<HeatSample> samples_;
  HeatField field_;
  // The embedder's bulk storage goes through the memory port too (D-064), as on the panel.
  ui::BulkVector<Rgb565> cell_colours_;
  ui::BulkVector<Rgb565> heat_pixels_;
  lv_image_dsc_t heat_dsc_{};
  ViewModel vm_;
  // Each plant's moisture history (D-081), its storage through the memory port as on the panel.
  ui::BulkVector<HistoryCode> history_storage_;
  History history_;
  std::optional<Timestamp> observed_minute_;  ///< the clock minute last observed into history_
  std::optional<Layer> heat_layer_;
  bool heat_baked_ = false;
  std::vector<UiEvent> pending_;
  FeedbackButton feedback_;
  bool feedback_offered_ = false;
  bool feedback_can_record_ = false;
  std::uint32_t feedback_ms_ = 0;
  std::size_t feedback_records_ = 0;
  lv_obj_t* parent_;
  ui::ScreenDeps deps_;
  std::unique_ptr<ui::Screen> screen_;
};

}  // namespace hearthmap::host
