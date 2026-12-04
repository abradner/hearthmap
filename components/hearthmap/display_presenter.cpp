#include "display_presenter.h"

#include "esp_heap_caps.h"
#include "esphome/core/hal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "loop_breadcrumb.h"
#include "panel_rotation.h"

namespace esphome::hearthmap_panel {

namespace ui = ::hearthmap::ui;

DisplayPresenter::~DisplayPresenter() {
  heap_caps_free(buf_);
}

bool DisplayPresenter::begin() {
  task_ = xTaskGetCurrentTaskHandle();
  main_task_ = task_;
  buf_ = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, kMaxTilePx * sizeof(uint16_t),
                                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  return buf_ != nullptr;
}

int DisplayPresenter::quarter_turns() const {
  return rotation_ == display::DISPLAY_ROTATION_90_DEGREES    ? 1
         : rotation_ == display::DISPLAY_ROTATION_270_DEGREES ? 3
                                                              : 0;
}

bool DisplayPresenter::accepts(int x, int y, int w, int h) const {
  const int nw = display_->get_native_width(), nh = display_->get_native_height();
  const bool quarter = rotation_ == display::DISPLAY_ROTATION_90_DEGREES ||
                       rotation_ == display::DISPLAY_ROTATION_270_DEGREES;
  const int sw = quarter ? nh : nw, sh = quarter ? nw : nh;  // screen (LVGL) size
  return buf_ != nullptr && w > 0 && h > 0 && w * h <= kMaxTilePx && x >= 0 && y >= 0 &&
         x + w <= sw && y + h <= sh && rotation_ != display::DISPLAY_ROTATION_180_DEGREES;
}

template <class Fill>
bool DisplayPresenter::push(int x, int y, int w, int h, Fill fill) {
  if (xTaskGetCurrentTaskHandle() != task_ || !accepts(x, y, w, h)) {
    refused_++;
    return false;
  }
  const int nw = display_->get_native_width(), nh = display_->get_native_height();
  const int turns = quarter_turns();
  const NativeBlock b = native_block(x, y, w, h, turns, nw, nh);
  if (b.w <= 0 || b.h <= 0 || b.x < 0 || b.y < 0 || b.x + b.w > nw || b.y + b.h > nh) {
    refused_++;
    return false;
  }
  const uint32_t t0 = micros();
  if (!fill(turns)) {
    refused_++;
    return false;
  }
  const uint32_t t1 = micros();
  if (task_ == main_task_) {
    // The main loop's breadcrumb (D-062) names this wait; the presenter task has none.
    const CrumbScope crumb(Crumb::Present, millis());
    display_->draw_pixels_at(b.x, b.y, b.w, b.h, reinterpret_cast<const uint8_t*>(buf_),
                             display::COLOR_BITNESS_565, false);
  } else {
    display_->draw_pixels_at(b.x, b.y, b.w, b.h, reinterpret_cast<const uint8_t*>(buf_),
                             display::COLOR_BITNESS_565, false);
  }
  const uint32_t t2 = micros();
  presented_++;
  stats_.pushes++;
  stats_.px += static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
  stats_.rotate_us += t1 - t0;
  stats_.draw_us += t2 - t1;
  if (t2 - t0 > stats_.max_us) stats_.max_us = t2 - t0;
  return true;
}

bool DisplayPresenter::present(int x, int y, const ui::View565& tile) {
  if (tile.px == nullptr) {
    refused_++;
    return false;
  }
  const int nw = display_->get_native_width(), nh = display_->get_native_height();
  return this->push(x, y, tile.w, tile.h, [&](int turns) {
    return to_native(buf_, tile.px, tile.stride, x, y, tile.w, tile.h, turns, nw, nh).w > 0;
  });
}

bool DisplayPresenter::present_parts(int x, int y, int w, int h, const ui::PresentPart* parts,
                                     std::size_t n) {
  if (parts == nullptr || n == 0) {
    refused_++;
    return false;
  }
  // The parts tile the block (the caller's contract, D-082): each is rotated into its place.
  std::uint64_t covered = 0;
  for (std::size_t i = 0; i < n; ++i) {
    if (parts[i].src.px == nullptr) {
      refused_++;
      return false;
    }
    covered +=
        static_cast<std::uint64_t>(parts[i].src.w) * static_cast<std::uint64_t>(parts[i].src.h);
  }
  if (covered != static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h)) {
    refused_++;
    return false;
  }
  return this->push(x, y, w, h, [&](int turns) {
    for (std::size_t i = 0; i < n; ++i) {
      const ui::PresentPart& p = parts[i];
      if (!to_native_part(buf_, w, h, p.src.px, p.src.stride, p.x - x, p.y - y, p.src.w, p.src.h,
                          turns)) {
        return false;
      }
    }
    return true;
  });
}

}  // namespace esphome::hearthmap_panel
