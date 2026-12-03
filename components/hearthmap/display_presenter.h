// display_presenter.h — hm::ui::Presenter on an ESPHome display (docs/decisions.md D-058).
//
// Undoes LVGL's software rotation of the tile on the CPU into a small internal-RAM buffer, then
// hands it to Display::draw_pixels_at(), the call the lvgl component's own flush ends in. On the
// panel this is 0.08 ms for a 32 px tile and 0.17 ms for 64 px, against 0.7-1.2 ms for an LVGL
// refresh of the same area (tools/bench/README.md, "Tiles"). Rotating straight into the DSI
// frame buffer was measured too and is slower (per-row cache maintenance), and needs the panel's
// private handle, so it is not used.
//
// Refuses (returns false, so the caller invalidates instead) when: not called from its owner
// task (the one that ran begin(), ESPHome's main loop, unless set_owner_task() named the
// presenter task, D-082); the tile is larger than the buffer; the rotation is 180 degrees (not
// needed by the panel; a 0, 90 or 270 rotation is handled); or the tile is not wholly on screen.
// present_parts() makes one push of a batch (D-082) within the same buffer: each part is rotated
// into its place in the block, then one draw_pixels_at. Portable: nothing here is specific to
// the ESP32-P4.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "esphome/components/display/display.h"
#include "hearthmap/ui/present.h"

namespace esphome::hearthmap_panel {

class DisplayPresenter final : public ::hearthmap::ui::Presenter {
 public:
  /// Largest tile accepted, in pixels (a 128 x 128 tile; 32 KiB of internal RAM).
  static constexpr int kMaxTilePx = 128 * 128;

  DisplayPresenter(display::Display* display, display::DisplayRotation rotation)
      : display_(display), rotation_(rotation) {}
  ~DisplayPresenter() override;
  DisplayPresenter(const DisplayPresenter&) = delete;
  DisplayPresenter& operator=(const DisplayPresenter&) = delete;

  /// Allocates the rotation buffer and records the calling task as the only one allowed to
  /// present. Call from setup(). False if the buffer cannot be had (then every present fails).
  /// The buffer (kMaxTilePx pixels, 32 KiB) is internal, DMA-capable RAM on purpose, the one
  /// bulk block hearthmap keeps there (docs/decisions.md D-064): taken once here, never resized,
  /// freed only with the presenter.
  bool begin();

  bool present(int x, int y, const ::hearthmap::ui::View565& tile) override;
  bool present_parts(int x, int y, int w, int h, const ::hearthmap::ui::PresentPart* parts,
                     std::size_t n) override;
  std::size_t max_block_px() const override { return buf_ != nullptr ? kMaxTilePx : 0U; }
  /// Size, place and rotation only (not the calling task): what admission may rely on.
  bool accepts(int x, int y, int w, int h) const override;
  /// The only task allowed to present from now on (a TaskHandle_t); call before that task runs.
  void set_owner_task(void* task) { task_ = task; }

  /// Accepted pushes since begin(). Read from another task than the pusher, take the bus lock.
  uint32_t presented() const { return presented_; }
  uint32_t refused() const { return refused_; }

  /// Every accepted push since the last take, timed in its two parts (the perf log's present
  /// line): undoing LVGL's rotation into the buffer, and Display::draw_pixels_at().
  struct PushStats {
    uint32_t pushes = 0;
    uint64_t px = 0;
    uint64_t rotate_us = 0;
    uint64_t draw_us = 0;
    uint32_t max_us = 0;  ///< the longest push, both parts
  };
  /// Written by the pushing task: from another task, take the bus lock around this.
  PushStats take_stats() {
    const PushStats s = stats_;
    stats_ = PushStats{};
    return s;
  }

 private:
  int quarter_turns() const;
  /// Undoes LVGL's rotation of the block into buf_ (`fill` writes it), draws it, and counts.
  template <class Fill>
  bool push(int x, int y, int w, int h, Fill fill);

  display::Display* display_;
  display::DisplayRotation rotation_;
  uint16_t* buf_ = nullptr;
  void* task_ = nullptr;
  void* main_task_ = nullptr;  ///< the task that ran begin(): ESPHome's main loop
  uint32_t presented_ = 0;
  uint32_t refused_ = 0;
  PushStats stats_;
};

}  // namespace esphome::hearthmap_panel
