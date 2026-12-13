// present_plan.h — how a new Screen's pulse frames reach the panel (docs/decisions.md D-082,
// D-084). Pure; host-tested.
//
// Each Screen sets the present table up itself (Screen::start_table()), and releases it, leaving
// it with no slots, when the memory port refuses. A theme switch builds a new Screen, so the
// answer can change at runtime: the first Screen's table refused and a later one's taken, or the
// reverse. The component asks this after every Screen it makes:
//   - a table with slots: the frame player pushes admitted pieces; it is started now if it has
//     never been (a first Screen whose table was refused started none);
//   - no slots, and the presenter belongs to its task: the main loop cannot present (the
//     presenter refuses any other task), so frames are not deferred and LVGL draws them; the
//     task stays up, ticking an empty table, which pushes nothing (the player's copy holds no
//     slot past the table's end, so nothing of the old Screen's either: FramePlayer::snapshot());
//   - no slots, and the presenter belongs to the main loop: frames are checked and presented one
//     by one from loop(), as before D-082.
#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::hearthmap_panel {

enum class PresentRoute : std::uint8_t {
  Off,       ///< no presenter: LVGL draws every frame
  Table,     ///< the frame player pushes the table's admitted pieces
  OneByOne,  ///< no table: loop() checks and presents each frame
  Lvgl,      ///< no table, and the presenter is its task's: LVGL draws every frame
};

struct PresentPlan {
  bool start_player = false;  ///< make the player (and its task) now
  PresentRoute route = PresentRoute::Off;
  /// Frames go to the presenter path (Screen::set_frames_deferred()).
  bool deferred() const { return route == PresentRoute::Table || route == PresentRoute::OneByOne; }
};

/// `presenting`: a presenter is up; `table_slots`: the present table's slots after the new
/// Screen set it up (0: refused, or no table); `player_up`, `task_up`: what is running already.
inline PresentPlan plan_present(bool presenting, std::size_t table_slots, bool player_up,
                                bool task_up) {
  PresentPlan plan;
  if (!presenting) return plan;
  if (table_slots == 0) {
    plan.route = task_up ? PresentRoute::Lvgl : PresentRoute::OneByOne;
    return plan;
  }
  plan.start_player = !player_up;
  plan.route = PresentRoute::Table;
  return plan;
}

}  // namespace esphome::hearthmap_panel
