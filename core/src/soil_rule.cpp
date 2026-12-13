// soil_rule.cpp — the "really dry?" pilot rule (soil_rule.h, docs/decisions.md D-086).
#include "hearthmap/soil_rule.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace hearthmap {

namespace {

// Floating comparisons "at least N points": a rise computed from codes may land a rounding error
// below an exact threshold.
constexpr double kEps = 1e-9;

// The most buckets one window's median is taken over. The panel's 30-minute buckets put 7 in a
// window; a ring with buckets so short that more fall in one gets no plateau (rather than a
// median of part of the night).
constexpr std::size_t kMaxWindowBuckets = 64;

// The code of the bucket numbered `k` (start time / bucket_seconds), or kHistoryMissing when the
// ring does not hold it (ahead of its present, or before its window).
HistoryCode code_of(const HistoryRing& ring, std::int64_t k) {
  const std::optional<std::int64_t> present = ring.present_bucket();
  if (!present || k > *present) return kHistoryMissing;
  const std::int64_t age = *present - k;
  if (age > static_cast<std::int64_t>(ring.buckets())) return kHistoryMissing;
  return ring.code_at(static_cast<std::size_t>(age));
}

// The median of the non-empty buckets starting in [w.start, w.end) that have ended by `now`, as
// a fraction; nullopt with fewer than kPlateauMinBuckets of them.
std::optional<double> window_plateau(const HistoryRing& ring, const MorningWindow& w,
                                     Timestamp now) {
  const auto bs = static_cast<std::int64_t>(ring.bucket_seconds());
  const std::optional<std::int64_t> present = ring.present_bucket();
  if (!present || bs <= 0) return std::nullopt;
  const std::int64_t first =
      mornings_detail::floor_div(w.start - 1, bs) + 1;                  // first start >= w.start
  const std::int64_t last = mornings_detail::floor_div(w.end - 1, bs);  // last start < w.end
  if (last < first || static_cast<std::uint64_t>(last - first) >= kMaxWindowBuckets) {
    return std::nullopt;
  }
  std::array<HistoryCode, kMaxWindowBuckets> codes{};
  std::size_t n = 0;
  for (std::int64_t k = first; k <= last; ++k) {
    // Buckets that have ended by `now` only: one still in progress is not yet the night's value.
    // Judged by `now`, not by the ring's present, which the embedder may advance a moment later
    // (the panel refreshes before the minute's observation): so P does not change between two
    // refreshes a second apart at 06:30.
    if ((k + 1) * bs > now) continue;
    const HistoryCode c = code_of(ring, k);
    if (c == kHistoryMissing) continue;
    codes[n++] = c;
  }
  if (n < kPlateauMinBuckets) return std::nullopt;
  std::sort(codes.begin(), codes.begin() + static_cast<std::ptrdiff_t>(n));
  const HistoryEncoding& e = ring.encoding();
  if (n % 2 == 1) return e.decode(codes[n / 2]);
  return (e.decode(codes[n / 2 - 1]) + e.decode(codes[n / 2])) / 2.0;
}

}  // namespace

SoilRuleResult plateau_rule(const HistoryRing& ring, std::optional<double> live,
                            const MorningWindows& windows, Timestamp now, double span_points) {
  SoilRuleResult r;
  if (live) r.live = std::clamp(*live, 0.0, 1.0);
  r.effective = r.live;
  const std::optional<std::int64_t> present = ring.present_bucket();
  if (!ring.attached() || !present || windows.count == 0) return r;

  // The plateaus of the two latest windows; P is the newer one unless it is unusable.
  std::array<std::optional<double>, 2> p{};
  for (std::size_t i = 0; i < windows.count && i < p.size(); ++i) {
    p[i] = window_plateau(ring, windows.windows[i], now);
  }
  std::optional<std::size_t> used;
  for (std::size_t i = 0; i < windows.count && i < p.size(); ++i) {
    if (p[i] && now - windows.windows[i].end <= kPlateauMaxAge) {
      used = i;
      break;
    }
  }

  // Today's waterings, up to the present bucket (in progress included): a
  // display flag only ("watered today"), never an input to E.
  const bool can_detect = std::isfinite(span_points) && span_points > 0.0;
  if (can_detect) {
    const double jump = kWateringJumpPoints / span_points;
    const double persist = kWateringPersistPoints / span_points;
    const auto bs = static_cast<std::int64_t>(ring.bucket_seconds());
    const std::int64_t lookback =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(kWateringLookbackSeconds) / bs);
    const HistoryEncoding& e = ring.encoding();
    // Up to the bucket holding `now`: after the clock steps back the ring keeps its later present
    // (HistoryRing::advance()), and buckets ahead of now have not happened yet.
    const std::int64_t last = std::min(*present, mornings_detail::floor_div(now, bs));
    // Today's buckets only: the first starting at or after local midnight.
    for (std::int64_t k = mornings_detail::floor_div(windows.day_start - 1, bs) + 1; k <= last;
         ++k) {
      const HistoryCode c = code_of(ring, k);
      if (c == kHistoryMissing) continue;
      // The whole lookback must hold values: a reading returning from a gap is not compared
      // with what happened to survive before it.
      bool contiguous = true;
      HistoryCode highest = 0;
      for (std::int64_t j = k - lookback; j < k; ++j) {
        const HistoryCode b = code_of(ring, j);
        if (b == kHistoryMissing) {
          contiguous = false;
          break;
        }
        highest = std::max(highest, b);
      }
      if (!contiguous || e.decode(c) - e.decode(highest) < jump - kEps) continue;
      // The jump must persist: the bucket after it, when there is one, stays kWateringPersist
      // points above the lookback's highest.
      if (k < last) {
        const HistoryCode after = code_of(ring, k + 1);
        if (after != kHistoryMissing && e.decode(after) - e.decode(highest) < persist - kEps) {
          continue;
        }
      }
      r.watered_today = true;
      break;
    }
  }

  if (used) {
    r.plateau = p[*used];
    r.plateau_from = windows.windows[*used].end;
  }
  if (r.live && r.plateau && *r.plateau > *r.live) {
    r.effective = *r.plateau;
    r.from_plateau = true;
  }
  return r;
}

bool judge_on_effective(const Config& config, Assessment& moisture, double effective) {
  if (moisture.freshness != Freshness::Fresh || !moisture.band || !moisture.value) return false;
  const Band& band = *moisture.band;
  const double live_thirst = *moisture.value;
  // The dry side only: a live reading inside or wetter than the happy range is judged as it is.
  if (!(live_thirst > band.comfort_max)) return false;
  // Lifted towards E, but never past the happy range's wet end (and never below the live
  // reading): the plateau cannot make a pot read too wet.
  const double e = std::clamp(effective, 0.0, 1.0);
  const double thirst = std::clamp(1.0 - e, band.comfort_min, live_thirst);
  moisture.value = thirst;
  // As assess(): a disabled layer is not judged (D-020); moisture has no outdoor exemption.
  moisture.severity = config.layer(Layer::Soil).enabled ? classify(band, thirst) : Severity::Ok;
  return true;
}

}  // namespace hearthmap
