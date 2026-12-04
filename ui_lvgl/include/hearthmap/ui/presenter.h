// presenter.h — the port that puts opaque RGB565 blocks on the panel outside LVGL's refresh
// (docs/decisions.md D-058, D-082). No LVGL here: a presenter task includes this alone.
#pragma once

#include <cstddef>
#include <cstdint>

#include "hearthmap/ui/blitter.h"

namespace hearthmap::ui {

/// One part of a block: `src` (its size is the part's) with its top-left at screen (x, y).
struct PresentPart {
  int x = 0, y = 0;
  View565 src;
};

/// Puts an opaque RGB565 block on the panel at once, outside LVGL's refresh.
class Presenter {
 public:
  virtual ~Presenter() = default;
  /// `tile` as LVGL draws it (screen orientation, after LVGL's own rotation is undone by the
  /// implementation), top-left at screen pixel (x, y), wholly on screen. True: the panel shows
  /// exactly these pixels now. False: nothing was done, and the caller must invalidate.
  virtual bool present(int x, int y, const View565& tile) = 0;
  /// The w x h block at screen (x, y), made of `parts`, which are disjoint and together cover
  /// every pixel of it (D-082's batches). True: the panel shows the block now. False: nothing
  /// was done, except as the default says. The player plans batches only for a presenter whose
  /// max_block_px() is not 0, which overrides this; the default serves a presenter that does
  /// not batch: it refuses the whole block, before writing anything, unless accepts() takes
  /// every part, then pushes each part alone, and returns whether every push was accepted. A
  /// part refused there after earlier parts were pushed leaves those on the panel (as separate
  /// pushes would); an implementation that batches pushes the block in one.
  virtual bool present_parts(int x, int y, int w, int h, const PresentPart* parts, std::size_t n) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    for (std::size_t i = 0; i < n; ++i) {
      if (!accepts(parts[i].x, parts[i].y, parts[i].src.w, parts[i].src.h)) return false;
    }
    bool all = true;
    for (std::size_t i = 0; i < n; ++i) all = present(parts[i].x, parts[i].y, parts[i].src) && all;
    return all;
  }
  /// The largest block, in pixels, present_parts() makes one push of; batches are planned
  /// within it. 0: it does not batch (every part is pushed alone).
  virtual std::size_t max_block_px() const { return 0; }
  /// Whether present() would take a w x h block at screen (x, y), judged on what does not change
  /// from call to call (size, place, orientation): a piece is admitted to a PresentTable only if
  /// so (D-082), because the player cannot fall back to an invalidation.
  virtual bool accepts(int x, int y, int w, int h) const {
    (void)x;
    (void)y;
    return w > 0 && h > 0;
  }
};

/// Never presents. The host's Presenter, and every target's default.
class NoPresenter final : public Presenter {
 public:
  bool present(int x, int y, const View565& tile) override {
    (void)x;
    (void)y;
    (void)tile;
    return false;
  }
  bool accepts(int x, int y, int w, int h) const override {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    return false;
  }
};

}  // namespace hearthmap::ui
