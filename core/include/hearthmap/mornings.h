// mornings.h — the local-time windows of the soil rule's plateau, as UTC instants.
//
// Core has no clock and no time-zone database (AGENTS.md section 4). The pilot soil rule
// (soil_rule.h, docs/decisions.md D-086) needs last night's 03:00 to 06:30 and today's local
// midnight; the embedder computes them here with its own time-zone rule (morning_windows() takes
// it as a callable), and core uses only the resulting instants.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "hearthmap/config.h"

namespace hearthmap {

/// The plateau window, local time (the offline study's, D-086): buckets whose start lies in
/// [03:00, 06:30). P is valid from the window's end.
inline constexpr std::int32_t kPlateauWindowStart = 3 * 3600;
inline constexpr std::int32_t kPlateauWindowEnd = 6 * 3600 + 1800;
/// One night's window as UTC instants: buckets starting in [start, end); P is valid from `end`.
struct MorningWindow {
  Timestamp start = 0;
  Timestamp end = 0;
};

/// The local-time facts the rule needs, as UTC instants. count 0: the time is not known (the
/// panel before its clock is valid), so there is no P and nothing is "today".
struct MorningWindows {
  /// The two most recent windows that have ended by `now`, newest first.
  std::array<MorningWindow, 2> windows{};
  std::size_t count = 0;
  /// Local midnight starting the day `now` falls in: "today" for the watering mark.
  Timestamp day_start = 0;
};

namespace mornings_detail {

constexpr std::int64_t floor_div(std::int64_t a, std::int64_t b) {
  return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0);
}

// Local wall-clock seconds (seconds since 1970 as if local time were UTC) to a UTC instant, by
// fixed-point iteration on the offset: exact away from a change. A repeated local time (fall
// back) maps to one of its two instants. A local time skipped by a change (spring forward) has
// no instant: the iteration then alternates between the two offsets' candidates, and it maps
// to the instant the clocks jumped, found by bisection between them (at most about 20 calls of
// offset_at for a change of up to 24 h, and only on such a day).
template <class OffsetAt>
Timestamp local_to_utc(std::int64_t local, Timestamp now, OffsetAt& offset_at) {
  std::int64_t u = local - static_cast<std::int64_t>(offset_at(now));
  for (int i = 0; i < 2; ++i) u = local - static_cast<std::int64_t>(offset_at(u));
  if (u + static_cast<std::int64_t>(offset_at(u)) == local) return u;
  // Skipped: the two candidates bracket the jump. lo keeps the offset before it, hi the one after.
  const std::int64_t a = local - static_cast<std::int64_t>(offset_at(u));
  const std::int64_t b = local - static_cast<std::int64_t>(offset_at(a));
  std::int64_t lo = a < b ? a : b;
  std::int64_t hi = a < b ? b : a;
  const auto after = offset_at(hi);
  if (offset_at(lo) == after) return u;  // not a single jump between them: keep the estimate
  while (hi - lo > 1) {
    const std::int64_t mid = lo + (hi - lo) / 2;
    if (offset_at(mid) == after) {
      hi = mid;
    } else {
      lo = mid;
    }
  }
  return hi;  // the first instant with the new offset
}

}  // namespace mornings_detail

/// The windows for `now`. `offset_at(t)` is the time zone: the offset of local time from UTC, in
/// seconds, in force at the UTC instant t (the panel: ESPHome's local time; the host: a fixed
/// offset, morning_windows_fixed()). Each night's window is that night's local 03:00 to 06:30
/// converted with the offset in force then, so the day of a daylight-saving change gets its own
/// offset rather than today's: a window the change falls inside is an hour shorter or longer.
template <class OffsetAt>
MorningWindows morning_windows(Timestamp now, OffsetAt offset_at) {
  MorningWindows out;
  const std::int64_t local_now = now + static_cast<std::int64_t>(offset_at(now));
  const std::int64_t day = mornings_detail::floor_div(local_now, 86400);
  out.day_start = mornings_detail::local_to_utc(day * 86400, now, offset_at);
  for (std::int64_t k = 0; k < 4 && out.count < out.windows.size(); ++k) {
    const std::int64_t d = (day - k) * 86400;
    MorningWindow w;
    w.start = mornings_detail::local_to_utc(d + kPlateauWindowStart, now, offset_at);
    w.end = mornings_detail::local_to_utc(d + kPlateauWindowEnd, now, offset_at);
    if (w.end > now || w.end <= w.start) continue;
    out.windows[out.count++] = w;
  }
  return out;
}

/// morning_windows() for a time zone that never changes its offset (the host's fixtures).
inline MorningWindows morning_windows_fixed(Timestamp now, std::int32_t utc_offset_seconds) {
  return morning_windows(now, [utc_offset_seconds](Timestamp) { return utc_offset_seconds; });
}

}  // namespace hearthmap
