// present_gate.h — when the frame player may push (docs/decisions.md D-082). Pure; host-tested.
//
// While ESPHome's LVGL is paused (`lvgl.pause`) it draws nothing, or, with `show_snow`, draws
// snow from its loop() outside any flush, which the bus lock does not cover. hearthmap then
// takes every piece out of the present table (nothing is pushed over a paused screen) and
// admits none until LVGL resumes; resuming invalidates the whole screen, and pieces are
// admitted again from their next frames. A configuration with snow also runs the player on the
// main loop (the build checks it), so this gate is the second guard there, not the only one.
#pragma once

namespace esphome::hearthmap_panel {

class PresentGate {
 public:
  /// Called once per loop() with LVGL's paused state. True exactly on the pass LVGL became
  /// paused: the caller revokes every piece then.
  bool update(bool lvgl_paused) {
    const bool entered = lvgl_paused && !paused_;
    paused_ = lvgl_paused;
    return entered;
  }
  /// Pieces may be admitted and pushed (LVGL is running).
  bool open() const { return !paused_; }

 private:
  bool paused_ = false;
};

}  // namespace esphome::hearthmap_panel
