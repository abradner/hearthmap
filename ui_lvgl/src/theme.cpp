#include "hearthmap/ui/theme.h"

#include <atomic>

namespace hearthmap::ui::theme {

namespace {

// Written by select() on the thread that builds Screens, read everywhere ui_lvgl draws, including
// jobs on a worker. select() is refused while a Screen exists, and a Screen's jobs (and the
// embedder's heat jobs) are only handed to a worker while one does, through the worker's own
// synchronisation; atomics keep the read well defined regardless.
std::atomic<const Theme*> g_current{&kDark};
std::atomic<int> g_screens{0};

}  // namespace

const Theme& current() {
  return *g_current.load(std::memory_order_acquire);
}

bool select(ThemeId id) {
  const Theme* want = &theme_for(id);
  if (g_current.load(std::memory_order_acquire) == want) return true;
  if (g_screens.load(std::memory_order_acquire) != 0) return false;
  g_current.store(want, std::memory_order_release);
  return true;
}

int live_screens() {
  return g_screens.load(std::memory_order_acquire);
}

namespace detail {
void screen_born() {
  g_screens.fetch_add(1, std::memory_order_acq_rel);
}
void screen_died() {
  g_screens.fetch_sub(1, std::memory_order_acq_rel);
}
}  // namespace detail

}  // namespace hearthmap::ui::theme
