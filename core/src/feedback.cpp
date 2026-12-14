// feedback.cpp — the pilot's feedback button (feedback.h, docs/decisions.md D-086).
#include "hearthmap/feedback.h"

namespace hearthmap {

namespace {

// Milliseconds from `then` to `now` on a wrapping counter.
constexpr std::uint32_t since(std::uint32_t now, std::uint32_t then) {
  return static_cast<std::uint32_t>(now - then);
}

}  // namespace

bool FeedbackButton::saved_recently(std::size_t pin, std::uint32_t now_ms) const {
  for (const Saved& s : saved_) {
    if (s.used && s.pin == pin && since(now_ms, s.at) < kFeedbackDebounceMs) return true;
  }
  return false;
}

FeedbackCommit FeedbackButton::commit(std::size_t pin, std::uint32_t now_ms, bool can_record) {
  shown_ = Shown{pin, can_record ? FeedbackPhase::Saved : FeedbackPhase::NotSaved, now_ms};
  if (can_record) {
    // Remember it for the debounce: this pin's slot, else a free or expired one, else the oldest.
    Saved* slot = nullptr;
    for (Saved& s : saved_) {
      if (s.used && s.pin == pin) slot = &s;
    }
    for (Saved& s : saved_) {
      if (slot != nullptr) break;
      if (!s.used || since(now_ms, s.at) >= kFeedbackDebounceMs) slot = &s;
    }
    if (slot == nullptr) {
      slot = &saved_[0];
      for (Saved& s : saved_) {
        if (since(now_ms, s.at) > since(now_ms, slot->at)) slot = &s;
      }
    }
    *slot = Saved{pin, now_ms, true};
  }
  return FeedbackCommit{pin, can_record};
}

std::optional<FeedbackCommit> FeedbackButton::press(std::size_t pin, std::uint32_t now_ms,
                                                    bool can_record) {
  std::optional<FeedbackCommit> earlier;
  if (pending_) {
    if (pending_->pin == pin) {
      // A second tap inside the window (the window may have passed with no tick yet: the tap
      // still lands on "Noted", which is what the user saw): undo.
      pending_.reset();
      shown_.reset();
      return std::nullopt;
    }
    earlier = commit(pending_->pin, now_ms, can_record);
    pending_.reset();
  }
  if (saved_recently(pin, now_ms)) {
    shown_ = Shown{pin, FeedbackPhase::Saved, now_ms};
    return earlier;
  }
  pending_ = Pending{pin, now_ms};
  if (shown_ && shown_->pin == pin) shown_.reset();
  return earlier;
}

std::optional<FeedbackCommit> FeedbackButton::tick(std::uint32_t now_ms, bool can_record) {
  // Forget what has expired, while its age still reads truly: left in place, an entry's modular
  // age comes round again after 2^32 ms, and a save 49.7 days old would look seconds old.
  for (Saved& s : saved_) {
    if (s.used && since(now_ms, s.at) >= kFeedbackDebounceMs) s.used = false;
  }
  if (shown_ && since(now_ms, shown_->at) >= kFeedbackResultMs) shown_.reset();
  if (!pending_ || since(now_ms, pending_->at) < kFeedbackUndoMs) return std::nullopt;
  const std::size_t pin = pending_->pin;
  pending_.reset();
  return commit(pin, now_ms, can_record);
}

void FeedbackButton::not_recorded(std::size_t pin, std::uint32_t now_ms) {
  for (Saved& s : saved_) {
    if (s.used && s.pin == pin) s.used = false;  // nothing was sent: no debounce
  }
  if (shown_ && shown_->pin == pin && shown_->phase == FeedbackPhase::Saved) {
    shown_ = Shown{pin, FeedbackPhase::NotSaved, now_ms};
  }
}

FeedbackPhase FeedbackButton::phase(std::size_t pin, std::uint32_t now_ms) const {
  if (pending_ && pending_->pin == pin) return FeedbackPhase::Noted;
  if (shown_ && shown_->pin == pin && since(now_ms, shown_->at) < kFeedbackResultMs) {
    return shown_->phase;
  }
  return FeedbackPhase::Idle;
}

}  // namespace hearthmap
