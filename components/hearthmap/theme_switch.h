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
#include <cstdint>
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

/// Before any Screen exists (while booting): select the theme and set the pipeline's palette, so
/// the first Screen is built in it (set_palette() during boot rebuilds only the colour tables
/// already built). Nothing to tear down. True when `want` was selected.
template <class Pipeline, class Select>
bool select_before_screen(::hearthmap::ui::theme::ThemeId want, Pipeline& pipeline,
                          Select&& select) {
  const bool selected = select(want);
  if (selected) pipeline.set_palette(::hearthmap::ui::theme::current().heat_palette);
  return selected;
}

/// At least this long between two rebuilds: a flapping theme_entity cannot keep the panel
/// rebuilding (each rebuild costs about a boot's screen-and-sprites time). A change inside it
/// waits, and the theme wanted when it has passed is the one applied (a change and its reversal
/// inside it rebuild nothing). Selects before the first Screen are not limited.
inline constexpr std::uint32_t kThemeRebuildIntervalMs = 10000;

/// When loop() runs a switch. Pure; the caller passes the wanted and current themes and its
/// millisecond clock (wrapping) each pass.
class ThemeSwitchPolicy {
 public:
  using ThemeId = ::hearthmap::ui::theme::ThemeId;
  enum class Action : std::uint8_t {
    None,     ///< nothing to do this pass
    Select,   ///< no Screen yet: select_before_screen(wanted), then attempted()
    Rebuild,  ///< rebuild_in_theme(wanted), then attempted()
  };

  explicit ThemeSwitchPolicy(std::uint32_t min_rebuild_interval_ms = kThemeRebuildIntervalMs)
      : interval_ms_(min_rebuild_interval_ms) {}

  /// Called once per pass, booting or not. `screen_alive`: the component has a Screen.
  Action decide(ThemeId wanted, ThemeId current, bool screen_alive, std::uint32_t now_ms) {
    // A refusal is retried only once the wanted theme has changed since (a refused select() would
    // otherwise rebuild the Screen, about half a second each, on every pass for ever).
    if (refused_ && wanted != refused_for_) refused_ = false;
    if (wanted == current) return Action::None;
    if (refused_) return Action::None;
    // While booting nothing is built in theme colours but the pipeline's colour tables: the
    // first Screen is then built in the wanted theme, never built dark and rebuilt light.
    if (!screen_alive) return Action::Select;
    if (rebuilt_ && now_ms - last_rebuild_ms_ < interval_ms_) return Action::None;
    return Action::Rebuild;
  }
  /// What the `done` (Select or Rebuild) for `wanted` did at `now_ms`: `selected` is what it
  /// returned. True when it was refused, which happens once per wanted theme (the caller logs it
  /// then). A Rebuild counts towards the interval, refused or not.
  bool attempted(Action done, ThemeId wanted, bool selected, std::uint32_t now_ms) {
    if (done == Action::Rebuild) {
      rebuilt_ = true;
      last_rebuild_ms_ = now_ms;
    }
    if (selected) return false;
    refused_ = true;
    refused_for_ = wanted;
    return true;
  }

 private:
  std::uint32_t interval_ms_;
  bool rebuilt_ = false;
  std::uint32_t last_rebuild_ms_ = 0;
  bool refused_ = false;
  ThemeId refused_for_ = ThemeId::Dark;
};

}  // namespace esphome::hearthmap_panel
