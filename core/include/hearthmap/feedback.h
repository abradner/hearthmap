// feedback.h — the detail's one feedback button for the soil-rule pilot (docs/decisions.md
// D-086): "the recommendation for this plant was noticeably wrong".
//
// A press shows "Noted" for kFeedbackUndoMs, during which a second tap undoes it; when the window
// has passed the press is committed: the embedder records it (on the panel, a Home Assistant
// event plus a detail text sensor) if it can, and the button says "Saved", or "Not saved" when it
// cannot (Home Assistant not connected), and never pretends. A press on a plant whose last saved
// press was under kFeedbackDebounceMs ago is not recorded again: the button says "Saved" again.
//
// Pure: time is a millisecond counter the embedder passes in (millis() on the panel), compared
// with unsigned wrap-around arithmetic, so a counter wrapping (every 49.7 days) changes nothing,
// provided tick() runs more often than that: it forgets expired saves and results, whose modular
// age would otherwise come round again.
// No allocation.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace hearthmap {

/// How long "Noted" shows, and a second tap undoes the press.
inline constexpr std::uint32_t kFeedbackUndoMs = 5000;
/// How long "Saved" or "Not saved" shows before the button reads as it did.
inline constexpr std::uint32_t kFeedbackResultMs = 4000;
/// A second saved press for the same plant within this is not recorded.
inline constexpr std::uint32_t kFeedbackDebounceMs = 5U * 60U * 1000U;
/// Plants whose last saved press is remembered for the debounce: past this many different plants
/// saved within kFeedbackDebounceMs, the oldest is forgotten (and could be recorded again).
inline constexpr std::size_t kFeedbackRemembered = 16;

/// What a pin's button shows.
enum class FeedbackPhase : std::uint8_t {
  Idle,      ///< "Wrong?": nothing pending
  Noted,     ///< pressed; a tap now undoes it
  Saved,     ///< committed and recorded (or a repeat within the debounce, not recorded again)
  NotSaved,  ///< committed while the embedder could not record it
};

/// A press whose undo window has passed. `record`: the embedder should record it now (it said
/// it could); false: it could not, and the button says "Not saved".
struct FeedbackCommit {
  std::size_t pin = 0;
  bool record = false;
};

class FeedbackButton {
 public:
  /// A press on `pin`'s button at `now_ms`; `can_record`: whether the embedder could record a
  /// commit right now. A press on the pin already Noted undoes it (Idle, nothing recorded). A
  /// press while another pin is Noted commits that one at once (its window cut short: the
  /// user has moved on), returned here. A press on a pin saved under kFeedbackDebounceMs ago
  /// shows Saved and records nothing. Otherwise `pin` becomes Noted.
  std::optional<FeedbackCommit> press(std::size_t pin, std::uint32_t now_ms, bool can_record);

  /// The commit due at `now_ms`, if the Noted press's undo window has passed (at kFeedbackUndoMs
  /// exactly it has). Call it every pass; it returns each commit once. It also forgets saves
  /// past kFeedbackDebounceMs and results past kFeedbackResultMs (see the file comment).
  std::optional<FeedbackCommit> tick(std::uint32_t now_ms, bool can_record);

  /// The embedder could not send the commit it was asked to record for `pin` (the record did not
  /// format, or its entities are missing): the button says "Not saved" rather than "Saved", and
  /// the press is not remembered for the debounce. The button changes only while `pin`'s
  /// "Saved" is showing.
  void not_recorded(std::size_t pin, std::uint32_t now_ms);

  /// What `pin`'s button shows at `now_ms`.
  FeedbackPhase phase(std::size_t pin, std::uint32_t now_ms) const;

 private:
  FeedbackCommit commit(std::size_t pin, std::uint32_t now_ms, bool can_record);
  bool saved_recently(std::size_t pin, std::uint32_t now_ms) const;

  struct Pending {
    std::size_t pin = 0;
    std::uint32_t at = 0;
  };
  struct Shown {
    std::size_t pin = 0;
    FeedbackPhase phase = FeedbackPhase::Idle;
    std::uint32_t at = 0;
  };
  struct Saved {
    std::size_t pin = 0;
    std::uint32_t at = 0;
    bool used = false;
  };
  std::optional<Pending> pending_;
  std::optional<Shown> shown_;
  std::array<Saved, kFeedbackRemembered> saved_{};
};

}  // namespace hearthmap
