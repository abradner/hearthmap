// presenter_task.h — the panel's frame player on its own task, and the display bus lock it
// shares with LVGL's flushes (docs/decisions.md D-082).
//
// Three roles on the panel: the worker (D-069) computes heat images and sprite frame sets; this
// task pushes animation frames, choosing each from the clock (FramePlayer, ui_lvgl's portable
// frame_player.h, tested on the host with a std::thread); the main loop keeps ESPHome, the
// Home Assistant API, touch and LVGL, and never waits on a push. LVGL stays on the main loop:
// it is not thread-safe, and ESPHome runs it there.
//
// The bus lock (BusMutex) is a recursive FreeRTOS mutex. The player takes it per push (one tile or
// one batch, at most a 128 x 128 block: about 0.5 ms on the panel, tools/bench/README.md "Tiles"),
// the component takes it in LVGL's FLUSH_START display event and gives it back in FLUSH_FINISH
// (LVGL 9.6 sends both around each synchronous flush_cb), and every write to the present table
// takes it. So one writer is on the display bus at a time, a flush waits at most one push, and a
// push never runs between a table change and the flush it makes room for.
//
// The task ticks every kTickMs (vTaskDelayUntil), pinned to the core the main loop does not run
// on, at priority 2: above the worker (1), so a heat job never delays a frame by more than the
// scheduler's tick, and below the Wi-Fi co-processor's tasks. Between ticks it sleeps, so that
// core's idle task runs. Its stack (kStackBytes, internal RAM, never PSRAM: flash and OTA writes
// disable the cache) holds a tick's locals and the display driver's call chain, including an
// ESP_LOGE on a failed draw; 8 KiB is about three times what that chain was read to need, not
// measured: `stack free` on the perf present line is the measurement.
#pragma once

#include <cstdint>

#include "hearthmap/ui/frame_player.h"

namespace esphome::hearthmap_panel {

class BusMutex final : public ::hearthmap::ui::BusLock {
 public:
  BusMutex();
  ~BusMutex() override;
  BusMutex(const BusMutex&) = delete;
  BusMutex& operator=(const BusMutex&) = delete;
  /// False when FreeRTOS could not create the mutex (then nothing may run threaded).
  bool ok() const { return mutex_ != nullptr; }
  void lock() override;
  void unlock() override;

 private:
  void* mutex_ = nullptr;  // SemaphoreHandle_t, kept opaque so this header needs no FreeRTOS
};

class PresenterTask {
 public:
  static constexpr std::uint32_t kStackBytes = 8192;
  /// A frame changes every 33 ms at most (rings at 30 frames/s); ticking every 8 ms puts a new
  /// frame on the panel within 8 ms of its time.
  static constexpr std::uint32_t kTickMs = 8;

  explicit PresenterTask(::hearthmap::ui::FramePlayer& player) : player_(&player) {}
  ~PresenterTask();  // never on the panel (the component lives for the firmware's life)
  PresenterTask(const PresenterTask&) = delete;
  PresenterTask& operator=(const PresenterTask&) = delete;

  /// Creates the task on `core`; it waits for go() before its first tick, so its handle can be
  /// made the presenter's owner first. False (nothing created) when FreeRTOS cannot.
  bool start(int core);
  /// Lets the task start ticking.
  void go();
  int core() const { return core_; }
  /// The task's handle (TaskHandle_t), for the presenter's own-task check. nullptr before start().
  void* handle() const { return task_; }
  /// Bytes of its stack never used since it started (FreeRTOS's high-water mark). 0 before
  /// start().
  std::uint32_t stack_free() const;

 private:
  static void body(void* self);

  ::hearthmap::ui::FramePlayer* player_;
  void* task_ = nullptr;
  int core_ = -1;
};

}  // namespace esphome::hearthmap_panel
