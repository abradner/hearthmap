// perf_stats.h — where the panel's time goes, counted cheaply and logged every few seconds.
//
// Pure C++17: no ESPHome, no LVGL, no clock. The component feeds it timestamps from LVGL's
// display and input-device events and from its own loop(), and logs one line per window at
// DEBUG (components/hearthmap/README.md, "Measuring"). Everything here is a handful of integer
// operations per event, so it stays on in normal builds: the numbers exist the day someone needs
// them, without a special firmware.
//
// Timestamps are the caller's monotonic clocks (micros() and millis() on the device); both may
// wrap, and every difference is taken in unsigned arithmetic so a wrap costs nothing.
#pragma once

#include <cstddef>
#include <cstdint>

namespace hearthmap_device {

/// The worker's and sprite preparation's share of one window (D-069, D-071): the third line.
struct PerfWork {
  std::uint32_t window_ms = 0;
  const char* worker = "inline";        ///< "core N", or "inline" (and why)
  std::uint32_t worker_busy_us = 0;     ///< inside job steps on the worker's core
  std::uint32_t worker_jobs = 0;        ///< jobs run to their end
  std::uint32_t worker_cancelled = 0;   ///< jobs stopped before their end
  std::uint32_t worker_stack_free = 0;  ///< bytes of its stack never touched, since boot
  std::uint32_t sets_built = 0;         ///< sprite frame sets composed and adopted
  std::uint32_t sets_kept = 0;          ///< recaptures that changed nothing (no set rebuilt)
  std::uint32_t sets_discarded = 0;     ///< sets built for inputs that changed meanwhile
  /// Sets playing on after a refused rebuild, at the window's end: not what would be built (D-085).
  std::uint32_t sets_stale = 0;
  /// How long the previous window's perf lines took to format and log, in the main loop: the
  /// suspected cause of a once-per-window loop gap, measured rather than assumed.
  std::uint32_t log_us = 0;
};

/// Where pulse frames went on their way to the panel in one window: the fourth line. Its own
/// line because the first is already close to ESPHome's 512-byte logger buffer.
struct PerfPresent {
  std::uint32_t window_ms = 0;
  const char* by = "main";           ///< the task that pushed: "main", or "presenter core N"
  std::uint32_t pushes = 0;          ///< Display pushes (one draw_pixels_at each)
  std::uint64_t px = 0;              ///< pixels pushed
  std::uint64_t rotate_us = 0;       ///< undoing LVGL's rotation into the push buffer
  std::uint64_t draw_us = 0;         ///< inside draw_pixels_at
  std::uint32_t max_us = 0;          ///< the longest single push, rotate and draw together
  std::uint32_t checks = 0;          ///< present_check() calls
  std::uint64_t check_us = 0;        ///< in present_check()
  std::uint64_t frames_us = 0;       ///< in Screen::show_due_frames() on the main loop, all of it
  std::uint32_t unaccounted_us = 0;  ///< see PerfStats::unaccounted_us()
  // The frame player (D-082), when present is on: appended after `unaccounted`.
  bool player = false;
  std::uint32_t player_ticks = 0;
  std::uint32_t player_frames = 0;   ///< piece frames pushed
  std::uint32_t player_skipped = 0;  ///< frames the clock passed between two pushes of a piece
  std::uint32_t player_refused = 0;  ///< pushes the presenter refused (0 unless something is wrong)
  std::uint32_t player_restarts = 0;  ///< pushes abandoned for a table change mid-tick
  std::uint32_t admitted = 0;         ///< pieces checked and admitted to the table
  std::uint32_t batches = 0;          ///< batches planned, at the window's end
  std::uint32_t task_stack_free = 0;  ///< the presenter task's stack never used (0: no task)
  /// Frames of pulse pieces frozen under an open detail (D-082, "Covered pieces"): nothing was
  /// pushed, drawn or checked for them. Appended last, after `stack free`.
  std::uint32_t frozen = 0;
};

/// One window's totals. Times in microseconds unless the name says ms.
struct PerfWindow {
  std::uint32_t window_ms = 0;  ///< Length of the window this covers.

  // The main loop, as seen from the component's loop(): one call per pass of ESPHome's loop.
  std::uint32_t loops = 0;         ///< loop() calls.
  std::uint32_t loop_gap_max = 0;  ///< Longest time between two loop() starts.
  std::uint32_t own_view = 0;      ///< In the component: view model and screen updates.
  std::uint32_t own_heat = 0;      ///< In the component: heat-rebuild steps.
  std::uint32_t own_max = 0;       ///< Longest single loop() of the component.

  // LVGL refreshes (render plus flush), from the display's REFR_START to REFR_READY. Only
  // refreshes that flushed something count.
  std::uint32_t refreshes = 0;
  std::uint32_t refresh_total = 0;
  std::uint32_t refresh_max = 0;
  std::uint32_t flushes = 0;         ///< flush_cb calls (one per rendered area or chunk).
  std::uint32_t flush_total = 0;     ///< Inside flush_cb: rotation and the copy to the panel.
  std::uint64_t flushed_px = 0;      ///< Pixels handed to flush_cb.
  std::uint64_t invalidated_px = 0;  ///< Pixels asked for by invalidations (before joining).

  // Touch. A "read" is the touchscreen reporting a new contact (only when the component is
  // given the touchscreen); "pressed"/"clicked" are LVGL's own input events.
  std::uint32_t touch_reads = 0;
  std::uint32_t presses = 0;
  std::uint32_t clicks = 0;
  std::uint32_t read_to_press_max_ms = 0;  ///< Touch read until LVGL saw the press.
  std::uint32_t acks = 0;                  ///< Clicks whose screen update has been drawn.
  std::uint32_t click_to_ack_max_ms = 0;   ///< LVGL click until the refresh showing its effect.

  // The longest refresh by what caused it: a tap's screen update, a new heat image being
  // repainted, or neither (animation: pulse sprites).
  std::uint32_t refresh_max_tap = 0;
  std::uint32_t refresh_max_heat = 0;
  std::uint32_t refresh_max_anim = 0;

  // Pulse sprites (ui_lvgl's Screen::pulse_counters()), set by the caller at the window's end.
  std::uint32_t sprite_frames = 0;    ///< frames shown in the window
  std::uint32_t sprite_dropped = 0;   ///< frames skipped in the window
  std::uint32_t sprite_kib = 0;       ///< memory the sprites hold now
  std::uint32_t sprite_frame_us = 0;  ///< choosing sprite frames (inside LVGL's timer handler)
  /// Capturing sprite backgrounds and composing their frames (prepare steps, inside hm heat).
  std::uint32_t sprite_prepare_us = 0;
  std::uint32_t sprite_divisor = 1;     ///< frames per cycle divided by this to fit memory
  std::uint32_t sprite_rate3 = 0;       ///< the same in thirds (4: 4/3); 0: use sprite_divisor
  std::uint32_t sprite_not_ready = 0;   ///< frames held back in the window (set incomplete)
  std::uint32_t sprite_canary = 0;      ///< frame sets found written out of bounds, since boot
  std::uint32_t presented = 0;          ///< pulse frames put on the panel directly (D-058)
  std::uint32_t present_fallbacks = 0;  ///< pulse frames shown by invalidating instead
  const char* present_block = "none";   ///< the most common reason a present was refused

  // Memory at the window's end (D-064), set by the caller: internal RAM is what the hosted
  // Wi-Fi driver's DMA frames come from; the UI's bulk storage is in PSRAM through the port.
  std::uint32_t internal_free_kib = 0;
  std::uint32_t internal_min_kib = 0;   ///< the lowest since boot
  std::uint32_t dma_largest_kib = 0;    ///< largest DMA-capable block
  bool dma_largest_probed = false;      ///< false: not walked this window (heap_probe, D-067)
  std::uint32_t heap_probe_max_us = 0;  ///< the longest heap sample in the window (D-067)
  std::uint32_t bulk_kib = 0;           ///< the UI's bulk storage held through the port
  std::uint32_t bulk_refused = 0;       ///< port allocations refused, since boot
  bool sprites_paused = false;          ///< the internal-RAM guard has paused sprite builds
  std::uint32_t psram_free_kib = 0;     ///< PSRAM free now (a counter, D-067)
  std::uint32_t psram_min_kib = 0;      ///< the lowest PSRAM free since boot
};

class PerfStats {
 public:
  /// A click whose effect has not been drawn after this long is dropped from the latency
  /// figures (nothing on screen changed, or the panel never refreshed): it is not a latency.
  static constexpr std::uint32_t kAckTimeoutMs = 3000;

  explicit PerfStats(std::uint32_t window_ms = 5000) : window_ms_(window_ms) {}

  /// The component's loop() started (`now_us`) and, separately, how long its two kinds of work
  /// took in that call.
  void loop_start(std::uint32_t now_us);
  void own_work(std::uint32_t view_us, std::uint32_t heat_us);

  /// LVGL display events.
  void invalidated(std::uint32_t px) { w_.invalidated_px += px; }
  void refresh_start(std::uint32_t now_us);
  void flush_start(std::uint32_t now_us);
  void flush_finish(std::uint32_t now_us, std::uint32_t px);
  void refresh_ready(std::uint32_t now_us, std::uint32_t now_ms);

  /// Touch and taps. touch_read() is one new contact: it starts that contact's timing, replacing
  /// any earlier contact LVGL never saw pressed.
  void touch_read(std::uint32_t now_ms);
  void lvgl_pressed(std::uint32_t now_ms);
  void lvgl_clicked(std::uint32_t now_ms);
  /// What the next refresh draws: a tap's update, a heat repaint (otherwise: animation).
  void cause_tap() { cause_tap_ = true; }
  void cause_heat() { cause_heat_ = true; }

  /// The component applied the queued UI events and updated the screen; `changed` says whether
  /// that update changed anything on screen (a tap on empty map or on the shown tab does not,
  /// and is then not timed: the next refresh would be some pulse, not its answer).
  void events_applied(std::uint32_t now_ms, bool changed);

  /// True once `window_ms` has passed since the window started (the first call starts it).
  bool due(std::uint32_t now_ms);
  /// The finished window; starts the next one at `now_ms`.
  PerfWindow take(std::uint32_t now_ms);

  /// One log line for `w`, into `out` (always NUL-terminated); returns the length written.
  static std::size_t format(const PerfWindow& w, char* out, std::size_t size);
  /// The window's memory figures as a second line (D-064), kept apart so neither line passes
  /// ESPHome's logger buffer (512 bytes by default).
  static std::size_t format_memory(const PerfWindow& w, char* out, std::size_t size);
  /// The worker line: `perf work: worker core 1, busy 812 ms (16%), 40 jobs, 2 cancelled, stack
  /// free 5120 B | sprite sets 12 built, 60 kept, 1 discarded | perf log 950 us`.
  static std::size_t format_work(const PerfWork& w, char* out, std::size_t size);
  /// The present line: `perf present: by main, 2736 pushes, 465 ms, mean 170 us, max 912 us,
  /// 11204 kpx, rotate 257 ms, draw 208 ms | checks 2736, 3900 ms | frames on main 4400 ms |
  /// unaccounted 120 ms`, then with the player: `| player 625 ticks, 2900 frames, 12 skipped,
  /// 0 refused, 1 restarts | admitted 40, batches 9, stack free 5120 B | frozen 450`.
  static std::size_t format_present(const PerfPresent& p, char* out, std::size_t size);
  /// The main loop's time in the window that none of the lines accounts for: the window less
  /// the component's own work (view, heat), LVGL's refreshes, choosing sprite frames, showing
  /// them (`frames_us`) and the previous window's logging (`log_us`). What is left is other
  /// components, ESPHome's own loop and its idle wait; 0 if the parts add up to more.
  static std::uint32_t unaccounted_us(const PerfWindow& w, std::uint64_t frames_us,
                                      std::uint32_t log_us);

 private:
  std::uint32_t window_ms_;
  PerfWindow w_;
  bool started_ = false;
  std::uint32_t window_start_ms_ = 0;

  bool have_loop_ = false;
  std::uint32_t last_loop_us_ = 0;

  bool in_refresh_ = false;
  std::uint32_t refresh_start_us_ = 0;
  std::uint32_t refresh_flushes_ = 0;
  std::uint32_t flush_start_us_ = 0;

  bool cause_tap_ = false;
  bool cause_heat_ = false;
  bool read_pending_ = false;
  std::uint32_t read_ms_ = 0;
  bool click_pending_ = false;  ///< A click waits for the component to apply it.
  bool ack_pending_ = false;    ///< Applied; waits for the next refresh to draw it.
  std::uint32_t click_ms_ = 0;
};

}  // namespace hearthmap_device
