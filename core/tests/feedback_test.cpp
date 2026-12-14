// feedback.h: the pilot's feedback button (docs/decisions.md D-086): press, undo, commit,
// debounce, not saved; and its routing and its place in the view model.
#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "flat_fixture.h"
#include "hearthmap/feedback.h"
#include "hearthmap/view_model.h"

using namespace hearthmap;
using namespace hearthmap::test;

namespace {

constexpr std::size_t kBasil = 3;
constexpr std::size_t kFern = 7;
constexpr std::uint32_t kT = 100000;

}  // namespace

TEST_CASE("feedback: a press is Noted, then committed and Saved when the window has passed") {
  FeedbackButton b;
  CHECK(b.phase(kBasil, kT) == FeedbackPhase::Idle);
  CHECK_FALSE(b.press(kBasil, kT, true));
  CHECK(b.phase(kBasil, kT) == FeedbackPhase::Noted);
  CHECK(b.phase(kFern, kT) == FeedbackPhase::Idle);  // only that pin's button
  CHECK_FALSE(b.tick(kT + kFeedbackUndoMs - 1, true));
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs - 1) == FeedbackPhase::Noted);
  const std::optional<FeedbackCommit> c = b.tick(kT + kFeedbackUndoMs, true);  // exactly: due
  REQUIRE(c);
  CHECK(c->pin == kBasil);
  CHECK(c->record);
  CHECK_FALSE(b.tick(kT + kFeedbackUndoMs + 1, true));  // once
  const std::uint32_t at = kT + kFeedbackUndoMs;
  CHECK(b.phase(kBasil, at) == FeedbackPhase::Saved);
  CHECK(b.phase(kBasil, at + kFeedbackResultMs - 1) == FeedbackPhase::Saved);
  CHECK(b.phase(kBasil, at + kFeedbackResultMs) == FeedbackPhase::Idle);
}

TEST_CASE("feedback: a second tap inside the window undoes, and nothing is committed") {
  FeedbackButton b;
  b.press(kBasil, kT, true);
  CHECK_FALSE(b.press(kBasil, kT + 2000, true));
  CHECK(b.phase(kBasil, kT + 2000) == FeedbackPhase::Idle);
  CHECK_FALSE(b.tick(kT + 60000, true));
  // A tap just after the window, before any tick ran, still lands on "Noted": undo too.
  b.press(kBasil, kT + 70000, true);
  CHECK_FALSE(b.press(kBasil, kT + 70000 + kFeedbackUndoMs + 10, true));
  CHECK_FALSE(b.tick(kT + 90000, true));
}

TEST_CASE("feedback: not connected when it would commit: Not saved, nothing recorded") {
  FeedbackButton b;
  b.press(kBasil, kT, true);  // connected at the press does not matter
  const std::optional<FeedbackCommit> c = b.tick(kT + kFeedbackUndoMs, false);
  REQUIRE(c);
  CHECK_FALSE(c->record);
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs) == FeedbackPhase::NotSaved);
  // Nothing was saved, so pressing again is not debounced: it can be tried once connected.
  CHECK_FALSE(b.press(kBasil, kT + kFeedbackUndoMs + 1000, true));
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs + 1000) == FeedbackPhase::Noted);
  const std::optional<FeedbackCommit> again = b.tick(kT + 2 * kFeedbackUndoMs + 1000, true);
  REQUIRE(again);
  CHECK(again->record);
}

TEST_CASE("feedback: a commit the embedder could not send says Not saved, and is not debounced") {
  // Connected, so the commit asks to be recorded, but the record could not be sent (it did not
  // format, or an entity is missing): the embedder says so, and the button must not say Saved.
  FeedbackButton b;
  b.press(kBasil, kT, true);
  const std::optional<FeedbackCommit> c = b.tick(kT + kFeedbackUndoMs, true);
  REQUIRE(c);
  REQUIRE(c->record);
  b.not_recorded(kBasil, kT + kFeedbackUndoMs);
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs) == FeedbackPhase::NotSaved);
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs + kFeedbackResultMs) == FeedbackPhase::Idle);
  // Nothing was sent, so the next press is a real one, not "Saved" again.
  CHECK_FALSE(b.press(kBasil, kT + kFeedbackUndoMs + 1000, true));
  CHECK(b.phase(kBasil, kT + kFeedbackUndoMs + 1000) == FeedbackPhase::Noted);
  // A not_recorded() for another pin, or with nothing shown, changes nothing.
  FeedbackButton other;
  other.press(kFern, kT, true);
  REQUIRE(other.tick(kT + kFeedbackUndoMs, true));
  other.not_recorded(kBasil, kT + kFeedbackUndoMs);
  CHECK(other.phase(kFern, kT + kFeedbackUndoMs) == FeedbackPhase::Saved);
}

TEST_CASE("feedback: a second saved press for the same plant within 5 minutes is ignored") {
  FeedbackButton b;
  b.press(kBasil, kT, true);
  REQUIRE(b.tick(kT + kFeedbackUndoMs, true));
  const std::uint32_t saved = kT + kFeedbackUndoMs;
  // Within the debounce: shows Saved, never Noted, and no commit follows.
  CHECK_FALSE(b.press(kBasil, saved + 60000, true));
  CHECK(b.phase(kBasil, saved + 60000) == FeedbackPhase::Saved);
  CHECK_FALSE(b.tick(saved + 120000, true));
  // Just inside the debounce: still ignored. At it: a new press.
  CHECK_FALSE(b.press(kBasil, saved + kFeedbackDebounceMs - 1, true));
  CHECK_FALSE(b.tick(saved + kFeedbackDebounceMs + kFeedbackUndoMs, true));
  CHECK_FALSE(b.press(kBasil, saved + kFeedbackDebounceMs, true));
  CHECK(b.phase(kBasil, saved + kFeedbackDebounceMs) == FeedbackPhase::Noted);
  CHECK(b.tick(saved + kFeedbackDebounceMs + kFeedbackUndoMs, true));
  // Another plant is not debounced by basil's press.
  FeedbackButton other;
  other.press(kBasil, kT, true);
  REQUIRE(other.tick(kT + kFeedbackUndoMs, true));
  other.press(kFern, kT + kFeedbackUndoMs + 10, true);
  CHECK(other.phase(kFern, kT + kFeedbackUndoMs + 10) == FeedbackPhase::Noted);
}

TEST_CASE("feedback: a press on another plant commits the pending one at once") {
  FeedbackButton b;
  b.press(kBasil, kT, true);
  const std::optional<FeedbackCommit> c = b.press(kFern, kT + 1000, true);
  REQUIRE(c);
  CHECK(c->pin == kBasil);
  CHECK(c->record);
  CHECK(b.phase(kFern, kT + 1000) == FeedbackPhase::Noted);
  CHECK(b.phase(kBasil, kT + 1000) == FeedbackPhase::Saved);  // basil's own result
  CHECK_FALSE(b.tick(kT + 1000 + kFeedbackUndoMs - 1, true));
  const std::optional<FeedbackCommit> f = b.tick(kT + 1000 + kFeedbackUndoMs, true);
  REQUIRE(f);
  CHECK(f->pin == kFern);
}

TEST_CASE("feedback: the counter wrapping changes nothing") {
  FeedbackButton b;
  const std::uint32_t near_wrap = 0xFFFFFFFFU - 1000U;
  b.press(kBasil, near_wrap, true);
  CHECK_FALSE(b.tick(near_wrap + 4000U, true));  // wrapped: 4 s later
  CHECK(b.tick(near_wrap + kFeedbackUndoMs, true));
  CHECK_FALSE(b.press(kBasil, near_wrap + kFeedbackUndoMs + 1000U, true));  // debounced
  CHECK(b.phase(kBasil, near_wrap + kFeedbackUndoMs + 1000U) == FeedbackPhase::Saved);
}

TEST_CASE("feedback: a save a whole counter period ago is forgotten, not seen as recent") {
  // Saved at 5000; the embedder ticks every pass (here every 10 minutes) for 49.7 days; a press
  // at 2^32 + 6000 has a modular age of 1000 ms against that save, which must not debounce it.
  FeedbackButton b;
  b.press(kBasil, 0, true);
  REQUIRE(b.tick(kFeedbackUndoMs, true));
  const std::uint64_t period = std::uint64_t{1} << 32U;
  for (std::uint64_t t = kFeedbackUndoMs; t < period; t += 10U * 60U * 1000U) {
    b.tick(static_cast<std::uint32_t>(t), true);
  }
  const auto wrapped = [&](std::uint32_t ms) { return static_cast<std::uint32_t>(period + ms); };
  // The old "Saved" does not reappear either.
  CHECK(b.phase(kBasil, wrapped(kFeedbackUndoMs + 1000U)) == FeedbackPhase::Idle);
  CHECK_FALSE(b.press(kBasil, wrapped(kFeedbackUndoMs + 1000U), true));
  CHECK(b.phase(kBasil, wrapped(kFeedbackUndoMs + 1000U)) == FeedbackPhase::Noted);
  CHECK(b.tick(wrapped(2U * kFeedbackUndoMs + 1000U), true));  // recorded
}

TEST_CASE("feedback: the debounce remembers the last 16 plants saved") {
  FeedbackButton b;
  std::uint32_t t = kT;
  for (std::size_t pin = 0; pin < kFeedbackRemembered + 1; ++pin) {
    b.press(pin, t, true);
    REQUIRE(b.tick(t + kFeedbackUndoMs, true));
    t += kFeedbackUndoMs + 100;
  }
  // Pin 0, the oldest, was pushed out by the 17th: a press records again. Pin 1 is remembered.
  b.press(1, t, true);
  CHECK(b.phase(1, t) == FeedbackPhase::Saved);
  b.press(0, t, true);
  CHECK(b.phase(0, t) == FeedbackPhase::Noted);
}

TEST_CASE("feedback: routed while the detail is open, in either placement; apply() ignores it") {
  for (const DetailPlacement p : {DetailPlacement::Sidebar, DetailPlacement::Takeover}) {
    const std::optional<UiEvent> e = route_touch(p, true, Touch::detail_feedback());
    REQUIRE(e);
    CHECK(e->type == UiEvent::Type::Feedback);
    CHECK_FALSE(route_touch(p, false, Touch::detail_feedback()));
  }
  const Config c = flat_config();
  UiState s = initial_ui_state(c);
  s.selected_pin = "plant_basil";
  const UiState next = apply(c, s, UiEvent::feedback());
  CHECK(next.selected_pin == s.selected_pin);
  CHECK(next.active_layer == s.active_layer);
}

TEST_CASE("feedback: the view model offers the button on pots only, and a build clears it") {
  const Config c = flat_config();
  FeedbackButton b;
  ViewModel vm;
  UiState s = initial_ui_state(c);
  s.selected_pin = "plant_basil";
  build_view_model(c, flat_all_ok(), kFlatNow, s, vm);
  CHECK_FALSE(vm.detail_feedback);  // not offered
  show_feedback(c, b, kT, vm);
  REQUIRE(vm.detail_feedback);
  CHECK(*vm.detail_feedback == FeedbackPhase::Idle);
  b.press(pin_index(c, "plant_basil"), kT, true);
  show_feedback(c, b, kT, vm);
  CHECK(*vm.detail_feedback == FeedbackPhase::Noted);
  build_view_model(c, flat_all_ok(), kFlatNow, s, vm);
  CHECK_FALSE(vm.detail_feedback);  // a build clears what the embedder offered
  // A soil pin has a verdict too: offered. A climate pin: never.
  s.selected_pin = "soil_planter";
  build_view_model(c, flat_all_ok(), kFlatNow, s, vm);
  show_feedback(c, b, kT, vm);
  CHECK(vm.detail_feedback);
  s.selected_pin = "clim_living";
  build_view_model(c, flat_all_ok(), kFlatNow, s, vm);
  show_feedback(c, b, kT, vm);
  CHECK_FALSE(vm.detail_feedback);
  s.selected_pin.reset();
  build_view_model(c, flat_all_ok(), kFlatNow, s, vm);
  show_feedback(c, b, kT, vm);
  CHECK_FALSE(vm.detail_feedback);
}
