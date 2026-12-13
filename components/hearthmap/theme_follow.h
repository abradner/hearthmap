// theme_follow.h — which theme the panel wants (docs/decisions.md D-084). Pure; host-tested.
//
// `theme: dark` and `theme: light` are fixed. `theme: auto` follows a Home Assistant entity,
// `sun.sun` unless `theme_entity` names another with the same states: `above_horizon` is light,
// `below_horizon` is dark. Anything else (`unavailable`, `unknown`, a state this does not know)
// changes nothing, so the last theme stays. Before any state is understood, and so at every boot
// until Home Assistant answers, auto is dark. The last theme is kept in RAM only: a lost
// connection keeps it (nothing arrives), a reboot forgets it (no flash writes).
#pragma once

#include <cstdint>
#include <string_view>

#include "hearthmap/ui/theme.h"

namespace esphome::hearthmap_panel {

enum class ThemeMode : std::uint8_t { Dark, Light, Auto };

class ThemeFollower {
 public:
  using ThemeId = ::hearthmap::ui::theme::ThemeId;

  explicit ThemeFollower(ThemeMode mode = ThemeMode::Dark) : mode_(mode) {}
  ThemeMode mode() const { return mode_; }

  /// A state of the theme entity. True when it was understood (it may still change nothing).
  bool on_state(std::string_view state) {
    if (state == "above_horizon") {
      sun_ = ThemeId::Light;
    } else if (state == "below_horizon") {
      sun_ = ThemeId::Dark;
    } else {
      return false;
    }
    heard_ = true;
    return true;
  }
  /// A state has been understood since boot.
  bool heard() const { return heard_; }
  /// The theme to show now.
  ThemeId wanted() const {
    switch (mode_) {
      case ThemeMode::Dark: return ThemeId::Dark;
      case ThemeMode::Light: return ThemeId::Light;
      case ThemeMode::Auto: return sun_;
    }
    return ThemeId::Dark;
  }

 private:
  ThemeMode mode_;
  ThemeId sun_ = ThemeId::Dark;
  bool heard_ = false;
};

}  // namespace esphome::hearthmap_panel
