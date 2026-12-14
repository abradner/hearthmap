// hearthmap_component.h — the ESPHome glue: Home Assistant states and the clock in, core in the
// middle, ui_lvgl's Screen out. Thin by design: every decision is core's (AGENTS.md principle 2),
// every pixel is ui_lvgl's, and the heavy work is PanelPipeline's, done in bounded slices from
// loop() so setup() returns at once (docs/decisions.md D-038). host/src/app.cpp is the same
// composition on the host.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "blitter_select.h"
#include "display_presenter.h"
#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "generated_photos.h"
#include "heap_watch.h"
#include "hearthmap/history.h"
#include "hearthmap/readings.h"
#include "hearthmap/ui/ports.h"
#include "hearthmap/ui/screen.h"
#include "hearthmap/view_model.h"
#include "hearthmap_gen/generated_config.h"
#include "history_seed.h"
#include "hosted_diag.h"
#include "internal_ram_guard.h"
#include "loop_breadcrumb.h"
#include "panel_pipeline.h"
#include "perf_stats.h"
#include "present_gate.h"
#include "presenter_task.h"
#include "sprite_budget.h"
#include "task_worker.h"
#include "theme_follow.h"
#include "theme_switch.h"
#ifdef USE_TOUCHSCREEN
#include "esphome/components/touchscreen/touchscreen.h"
#endif
#ifdef HEARTHMAP_HISTORY_SEED
#include "esphome/components/api/homeassistant_service.h"
#endif
#ifdef HEARTHMAP_FEEDBACK
#include "esphome/components/event/event.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "feedback_record.h"
#include "hearthmap/feedback.h"
#endif

namespace esphome::hearthmap_panel {

namespace hm = ::hearthmap;

/// Take over LVGL's log output (to ESPHome's log, as before) and count warnings and errors.
void hook_lvgl_log();
uint32_t lvgl_warnings();
uint32_t lvgl_errors();

#ifdef USE_TOUCHSCREEN
/// Tells PerfStats when the touchscreen reports a new contact, so the log can say how long LVGL
/// took to see it. Registered only when the YAML names the touchscreen (touchscreen_id).
class TouchProbe : public touchscreen::TouchListener {
 public:
  explicit TouchProbe(hearthmap_device::PerfStats* stats) : stats_(stats) {}
  void touch(touchscreen::TouchPoint tp) override;

 private:
  hearthmap_device::PerfStats* stats_;
};
#endif

class HearthmapComponent : public Component, public hm::ui::EventSink {
 public:
  void set_lvgl(lvgl::LvglComponent* lvgl) { lvgl_ = lvgl; }
#ifdef USE_TOUCHSCREEN
  void set_touchscreen(touchscreen::Touchscreen* ts) { touchscreen_ = ts; }
#endif
  void set_time(time::RealTimeClock* clock) { clock_ = clock; }
  void set_refresh_interval_ms(uint32_t ms) { refresh_interval_ms_ = ms; }
  void set_min_redraw_interval_ms(uint32_t ms) { min_redraw_interval_ms_ = ms; }
  void set_heat_refresh_interval_ms(uint32_t ms) { heat_refresh_interval_ms_ = ms; }
  void set_blitter_kind(BlitterKind kind) { blitter_kind_ = kind; }
  /// `present: true` with this display: small animated tiles skip LVGL's refresh (D-058).
  void set_present_display(display::Display* display) { present_display_ = display; }
  /// The task watchdog's timeout (esp32: watchdog_timeout), for the stall monitor (D-062).
  void set_watchdog_ms(uint32_t ms) { watchdog_ms_ = ms; }
  /// `pulse_sprites: still | off`: a bisecting aid for the Wi-Fi link fault (D-063).
  void set_pulse_mode(hm::ui::PulseMode mode) { pulse_mode_ = mode; }
  /// `internal_ram_floor`: below it, warn and pause sprite builds (D-064). 0: off.
  void set_internal_ram_floor(uint32_t bytes) { ram_guard_ = InternalRamGuard(bytes); }
  /// `heap_probe`: what the once-a-second memory check reads (heap_watch.h, D-067).
  void set_heap_probe(HeapProbe probe) { heap_probe_ = probe; }
  /// `ui_storage: system`: leave the UI's bulk storage on malloc, as before D-064 (bisecting).
  void set_ui_storage_psram(bool psram) { ui_storage_psram_ = psram; }
  /// `worker: false`: heat rebuilds and sprite frames run inline in loop() slices, as before
  /// D-069 (a bisecting aid). With it (the default) they run on a task on the other core.
  void set_worker_enabled(bool enabled) { worker_enabled_ = enabled; }
  /// `presenter_task: false`: with `present: true`, pulse frames are pushed from loop() by the
  /// same player, as on a single-core chip (a bisecting aid, D-082). With it (the default) they
  /// are pushed from a task on the other core.
  void set_presenter_task_enabled(bool enabled) { presenter_task_enabled_ = enabled; }
  /// `sprite_memory_share`: percent of the PSRAM left past the reserve and the bake (D-082).
  void set_sprite_memory_share(uint32_t percent) { sprite_memory_share_ = percent; }
  /// `theme: dark | light | auto` (D-084). With auto, the theme follows `theme_entity`.
  void set_theme_mode(ThemeMode mode) { theme_follow_ = ThemeFollower(mode); }
  /// `theme_entity` (auto only): a static string, as the API keeps the pointer.
  void set_theme_entity(const char* entity) { theme_entity_ = entity; }
#ifdef HEARTHMAP_FEEDBACK
  /// `feedback: true` (D-086): the entities a committed press is recorded through, created by
  /// the codegen: the event (one type per plant or soil pin id) and the detail text sensor.
  void set_feedback(event::Event* event, text_sensor::TextSensor* detail) {
    feedback_event_ = event;
    feedback_detail_ = detail;
  }
#endif

  /// Every large pixel move goes through this (docs/decisions.md D-054, D-057). Valid after
  /// setup().
  hm::ui::Blitter& blitter() { return *blitter_; }
  /// Pass to hm::ui::show_tile_frame(). A NoPresenter unless `present: true`. Valid after setup().
  hm::ui::Presenter& presenter() { return *presenter_; }

  // After LVGL (PROCESSOR) and the YAML-built widgets (PROCESSOR - 5).
  float get_setup_priority() const override { return setup_priority::PROCESSOR - 10.0f; }
  void setup() override;
  void loop() override;
  void dump_config() override;

  /// ui_lvgl calls this from inside an LVGL event callback: queue, act in loop() (ports.h).
  void on_ui_event(const hm::UiEvent& event) override { pending_.push_back(event); }

 private:
  enum class Phase : uint8_t { Booting, Failed, WaitingForTime, Running };

  void boot_slice_();
  bool start_screen_();
  /// A Screen over the heat image and the present table, with `pulse_budget` for its sprites
  /// (the boot's figure, pulse_budget_, every time).
  std::unique_ptr<hm::ui::Screen> make_screen_(std::size_t pulse_budget);
  /// Once a pass, booting or not: switches to the theme theme_follow_ wants, as theme_policy_
  /// decides (D-084).
  void follow_theme_();
  /// Tears the Screen down and builds it again in `want` (D-084).
  void apply_theme_(hm::ui::theme::ThemeId want);
  void style_status_();
  /// How the new Screen's pulse frames are shown (present_plan.h): starts the player if the
  /// Screen has a table and none runs yet, and sets the Screen's frames deferred or not.
  void attach_present_();
  /// The frame player over the Screen's present table, on its task when it can run (D-082).
  void start_player_();
  void subscribe_();
  void frame_slice_();
  void refresh_view_(uint32_t start_ms, bool connected);
  void show_view_();
  void invalidate_band_();
  void handle_publish_();
  void show_status_(const char* text);
  void hide_status_();
  void hook_perf_();
  void check_sprite_canaries_();
  void check_memory_();
  void log_perf_();
  void start_history_();
  void observe_history_(bool connected);
  void seed_history_step_();
#ifdef HEARTHMAP_HISTORY_SEED
  void send_seed_request_(const HistorySeeder::Step& step);
  void on_seed_reply_(uint32_t call_id, const api::ActionResponse& response);
#endif
#ifdef HEARTHMAP_FEEDBACK
  void feedback_press_(uint32_t now_ms, bool connected);
  void feedback_commit_(const hm::FeedbackCommit& commit, uint32_t now_ms);
  void feedback_follow_(uint32_t now_ms, bool connected);
  std::optional<std::size_t> selected_index_() const;
#endif
  static void on_display_event_(lv_event_t* e);
  static void on_indev_event_(lv_event_t* e);

  lvgl::LvglComponent* lvgl_ = nullptr;
  time::RealTimeClock* clock_ = nullptr;
  uint32_t refresh_interval_ms_ = 30000;
  uint32_t min_redraw_interval_ms_ = 500;
  uint32_t heat_refresh_interval_ms_ = 15000;
  BlitterKind blitter_kind_ = BlitterKind::Software;
  std::unique_ptr<hm::ui::Blitter> blitter_;
  const char* blitter_name_ = "software";
  display::Display* present_display_ = nullptr;
  std::unique_ptr<hm::ui::Presenter> presenter_;
  const char* presenter_name_ = "off";
  DisplayPresenter* display_presenter_ = nullptr;  ///< presenter_ when it is one: its push times
  // The present path (D-082). Declared before screen_, so destroyed after it (the Screen revokes
  // every piece before freeing a set); the task last of them, so it stops before the player and
  // table it uses go. The lock first: everything else takes it.
  std::unique_ptr<hm::ui::BusLock> bus_lock_;
  BusMutex* bus_mutex_ = nullptr;  ///< bus_lock_ when threaded: LVGL's flushes take it too
  std::unique_ptr<hm::ui::PresentTable> present_table_;
  std::unique_ptr<hm::ui::FramePlayer> player_;
  std::unique_ptr<PresenterTask> presenter_task_;
  bool presenter_task_enabled_ = true;
  uint32_t sprite_memory_share_ = 75;  ///< percent; 75 was the fixed share before D-082's option
  std::size_t pulse_budget_ = 0;       ///< the sprites' budget, set at boot, kept across themes
  ThemeFollower theme_follow_;
  ThemeSwitchPolicy theme_policy_;  ///< when loop() switches (theme_switch.h)
  const char* theme_entity_ = "sun.sun";
  PresentGate present_gate_;  ///< closed while LVGL is paused (D-082)
  const char* present_by_ = "main";
  const char* player_by_ = "main";  ///< who pushes for the player, once start_player_() ran
  hm::ui::FramePlayer::Stats last_player_{};
  uint32_t watchdog_ms_ = 5000;
  bool stall_monitor_ = false;
  Crumb crumb_before_refresh_ = Crumb::Elsewhere;
  bool presenting_ = false;  ///< a DisplayPresenter is up: pulse frames are shown from loop()
  hm::ui::PulseMode pulse_mode_ = hm::ui::PulseMode::Animated;

  Phase phase_ = Phase::Booting;
  hearthmap_gen::GeneratedConfigSource source_;  ///< build() feeds the pipeline
  /// Declared before pipeline_ and screen_, so destroyed after them: their destructors poll it
  /// for a job still out (D-069). null: jobs run inline.
  std::unique_ptr<TaskWorker> worker_;
  std::unique_ptr<hearthmap_device::PanelPipeline> pipeline_;
  uint32_t boot_started_ms_ = 0;
  uint32_t stage_started_ms_ = 0;
  uint32_t stage_slices_ = 0;
  uint32_t stage_worst_us_ = 0;

  hm::Readings readings_;
  hm::UiState ui_state_;
  std::vector<hm::UiEvent> pending_;
  bool dirty_ = true;
  bool force_view_ = false;  ///< a new Screen (theme switch) is shown at the next pass
  bool viewed_ = false;      ///< At least one view model has been shown.
  bool connected_ = false;   ///< The API connection state the last view was built with.
  bool first_heat_logged_ = false;
  bool heat_active_ = false;  ///< A heat rebuild is in flight (for the timing log).
  bool dimmed_ = false;       ///< The last Screen update hid the heat image as behind.
  uint32_t heat_started_ms_ = 0;
  uint32_t last_view_ms_ = 0;
  uint32_t last_sprite_frames_ = 0;
  uint32_t last_sprite_dropped_ = 0;
  uint64_t last_sprite_frame_us_ = 0;
  hm::ui::Screen::ShownFrames shown_frames_;
  uint64_t last_sprite_prepare_us_ = 0;
  uint32_t last_sprite_not_ready_ = 0;
  uint32_t logged_rate3_ = 0;  ///< the rate step last logged (0: none yet)
  uint32_t last_canary_check_ms_ = 0;
  uint32_t canary_failures_ = 0;  ///< since boot
  bool canary_logged_ = false;
  bool rebake_requested_ = false;
  bool pressed_ = false;  ///< A press was seen and heat work is held (kHeatHoldAfterPressMs).
  uint32_t last_press_ms_ = 0;

  InternalRamGuard ram_guard_{64U * 1024U};
  HeapProbe heap_probe_ = HeapProbe::Counters;
  bool ui_storage_psram_ = true;
  MemorySample last_memory_;  ///< the latest sample, for the perf mem line
  uint32_t last_memory_check_ms_ = 0;
  uint32_t captures_at_ok_ = 0;  ///< sprite captures at the last sample above the floor
  bool sprites_paused_ = false;

  // Each plant's moisture over the past week (D-081): the samples in one PSRAM block, the rings'
  // bookkeeping (a few words per pin) here.
  hm::History history_;
  hm::HistoryCode* history_storage_ = nullptr;
  std::size_t history_bytes_ = 0;
  uint32_t last_observe_ms_ = 0;
  bool observed_once_ = false;
  struct SeedTarget {
    std::size_t pin = 0;
    hm::Role role = hm::Role::Moisture;
    const char* entity = nullptr;  ///< into the config, which lives as long as the component
  };
  std::vector<SeedTarget> seed_targets_;
  std::unique_ptr<HistorySeeder> seeder_;
  /// Pots' dry verdicts held for their history after boot, under the plateau rule (D-086).
  SeedHold seed_hold_;
  uint32_t seed_ok_ = 0;       ///< this round: plants seeded
  uint32_t seed_buckets_ = 0;  ///< this round: buckets filled
  uint32_t seed_failed_ = 0;
  uint32_t seed_empty_ = 0;  ///< this round: answered, no statistics
  uint32_t seed_started_ms_ =
      0;  ///< this round: when it started   ///< this round: refused, empty or unreadable replies

  hm::Rgb565* heat_pixels_ = nullptr;  ///< rasterizer().pixel_count() pixels, from the port.
  hm::Rgb565* heat_back_ = nullptr;    ///< The second buffer frames render into.
  int32_t band_row_ = 1 << 30;         ///< Next heat-image row to invalidate; past the end: none.
  uint32_t last_band_ms_ = 0;
  lv_image_dsc_t heat_dsc_{};
  hearthmap_device::GeneratedPhotos photos_;
  std::unique_ptr<hm::ui::Screen> screen_;
  lv_obj_t* status_ = nullptr;

  hearthmap_device::PerfStats perf_;  ///< Where the time goes; one DEBUG line per window.

  bool worker_enabled_ = true;
  const char* worker_name_ = "inline";
  hm::ui::Worker::Stats last_worker_{};
  uint32_t last_sets_built_ = 0;
  uint32_t last_sets_kept_ = 0;
  uint32_t last_sets_discarded_ = 0;
  uint32_t last_log_us_ = 0;  ///< the last perf window's own logging time
#ifdef USE_TOUCHSCREEN
  touchscreen::Touchscreen* touchscreen_ = nullptr;
  std::unique_ptr<TouchProbe> touch_probe_;
#endif
#ifdef HEARTHMAP_FEEDBACK
  event::Event* feedback_event_ = nullptr;
  text_sensor::TextSensor* feedback_detail_ = nullptr;
  hm::FeedbackButton feedback_;
  /// The record of the press now Noted, taken when it was pressed (what the panel showed then),
  /// sent if it is committed.
  char feedback_record_[kFeedbackRecordCapacity] = {};
  /// Presses noted since boot (the record's seq), and the boot's random id (its boot).
  uint32_t feedback_seq_ = 0;
  uint32_t boot_id_ = 0;
  std::size_t feedback_pin_ = 0;
  bool feedback_held_ = false;
  /// What the open detail's button shows, as last drawn: a change redraws the view at once.
  std::optional<hm::FeedbackPhase> feedback_shown_;
#endif
};

}  // namespace esphome::hearthmap_panel
