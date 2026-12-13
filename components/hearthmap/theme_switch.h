// theme_switch.h — the steps of a theme switch on the panel (docs/decisions.md D-084). Portable:
// no ESPHome, no LVGL, no FreeRTOS; host-tested in components/hearthmap/tests/test_cpp.py with
// the real PanelPipeline on a thread worker, a real PresentTable and a FramePlayer on its own
// thread, and a stand-in Screen.
//
// A switch is a teardown and a rebuild, never a restyle (D-084). HearthmapComponent::apply_theme_()
// runs it on the main loop, outside any LVGL callback, and the order is what makes it safe:
//   1. every piece out of the present table, so the presenter task pushes nothing from here on
//      (a push already in flight finishes under the bus lock before revoke_all() returns). The
//      Screen's destructor revokes them too (its pulse layer, and LVGL's invalidations as its
//      tree is deleted); this step does not rely on that, and the test's stand-in Screen does not
//      revoke, so the test sees this step alone;
//   2. the heat rebuild back from the worker (PanelPipeline::quiesce(): cancel, then wait for the
//      unit in flight): its row hook reads the Screen's bake, and the rasteriser reads the theme;
//   3. the Screen destroyed (its sprite job collected, its timers, callbacks, tree and memory
//      gone): one theme's memory at a time;
//   4. the theme selected (refused while any Screen exists, so after 3), the heat colour tables
//      rebuilt from its palette and every kept heat image forgotten (set_palette());
//   5. a new Screen, against the sprite budget set at boot.
#pragma once

#include <cstddef>
#include <memory>
#include <utility>

#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/theme.h"

namespace esphome::hearthmap_panel {

/// Runs steps 1 to 5 above. `pipeline` has quiesce() and set_palette(const Palette&);
/// `make_screen(budget)` returns the new Screen; `select(id)` is hm::ui::theme::select or a
/// stand-in. `table` may be null (no present path). True when `want` was selected; false leaves
/// the old theme current, and the new Screen is built in it.
template <class Pipeline, class Screen, class MakeScreen, class Select>
bool rebuild_in_theme(::hearthmap::ui::theme::ThemeId want, ::hearthmap::ui::PresentTable* table,
                      Pipeline& pipeline, std::unique_ptr<Screen>& screen, std::size_t pulse_budget,
                      MakeScreen&& make_screen, Select&& select) {
  if (table != nullptr) table->revoke_all();  // 1
  pipeline.quiesce();                         // 2
  screen.reset();                             // 3
  const bool selected = select(want);         // 4
  pipeline.set_palette(::hearthmap::ui::theme::current().heat_palette);
  screen = std::forward<MakeScreen>(make_screen)(pulse_budget);  // 5
  return selected;
}

}  // namespace esphome::hearthmap_panel
