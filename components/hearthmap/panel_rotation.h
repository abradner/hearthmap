// panel_rotation.h — undoing LVGL's software rotation for one block, as the lvgl component's
// flush does (esphome/components/lvgl/lvgl_esphome.cpp, draw_buffer_). Pure; host-tested.
#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::hearthmap_panel {

/// Where a screen-space block lands on the native panel, and its native size.
struct NativeBlock {
  int x, y, w, h;
};

/// `quarter_turns`: 0, 1 (LVGL rotation 90) or 3 (270). Writes the w x h block `src` (stride in
/// pixels) into `dst` as the native block (tightly packed) and returns where it goes on a panel
/// `native_w` x `native_h`, for a block at screen (x, y). Other values of quarter_turns are not
/// handled: the result has w == 0.
inline NativeBlock to_native(std::uint16_t* dst, const std::uint16_t* src, int stride, int x, int y,
                             int w, int h, int quarter_turns, int native_w, int native_h) {
  if (quarter_turns == 1) {
    for (int r = 0; r < h; ++r)
      for (int c = 0; c < w; ++c)
        dst[static_cast<std::ptrdiff_t>(c) * h + (h - 1 - r)] = src[r * stride + c];
    return {native_w - y - h, x, h, w};
  }
  if (quarter_turns == 3) {
    for (int r = 0; r < h; ++r)
      for (int c = 0; c < w; ++c)
        dst[static_cast<std::ptrdiff_t>(w - 1 - c) * h + r] = src[r * stride + c];
    return {y, native_h - x - w, h, w};
  }
  if (quarter_turns == 0) {
    for (int r = 0; r < h; ++r)
      for (int c = 0; c < w; ++c) dst[r * w + c] = src[r * stride + c];
    return {x, y, w, h};
  }
  return {0, 0, 0, 0};
}

/// Where to_native() puts a w x h screen block at (x, y), without moving any pixel.
inline NativeBlock native_block(int x, int y, int w, int h, int quarter_turns, int native_w,
                                int native_h) {
  if (quarter_turns == 1) return {native_w - y - h, x, h, w};
  if (quarter_turns == 3) return {y, native_h - x - w, h, w};
  if (quarter_turns == 0) return {x, y, w, h};
  return {0, 0, 0, 0};
}

/// One part of a batch (docs/decisions.md D-082): writes the pw x ph block `src` (stride in
/// pixels), which sits at (ox, oy) inside a bw x bh screen block, into `dst`, the whole block's
/// native buffer (tightly packed, as to_native() lays it out). Parts that tile the block leave
/// `dst` exactly as to_native() of the assembled block would. False for an unhandled rotation or
/// a part outside the block.
inline bool to_native_part(std::uint16_t* dst, int bw, int bh, const std::uint16_t* src, int stride,
                           int ox, int oy, int pw, int ph, int quarter_turns) {
  if (ox < 0 || oy < 0 || pw <= 0 || ph <= 0 || ox + pw > bw || oy + ph > bh) return false;
  if (quarter_turns == 1) {
    for (int r = 0; r < ph; ++r)
      for (int c = 0; c < pw; ++c)
        dst[static_cast<std::ptrdiff_t>(ox + c) * bh + (bh - 1 - (oy + r))] = src[r * stride + c];
    return true;
  }
  if (quarter_turns == 3) {
    for (int r = 0; r < ph; ++r)
      for (int c = 0; c < pw; ++c)
        dst[static_cast<std::ptrdiff_t>(bw - 1 - (ox + c)) * bh + (oy + r)] = src[r * stride + c];
    return true;
  }
  if (quarter_turns == 0) {
    for (int r = 0; r < ph; ++r)
      for (int c = 0; c < pw; ++c)
        dst[static_cast<std::ptrdiff_t>(oy + r) * bw + (ox + c)] = src[r * stride + c];
    return true;
  }
  return false;
}

}  // namespace esphome::hearthmap_panel
