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

// The median of the completed, non-empty buckets starting in [w.start, w.end), as a fraction;
// nullopt with fewer than kPlateauMinBuckets of them.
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
    // Completed buckets only: the one in progress is not yet the night's value.
    if (k >= *present || (k + 1) * bs > now) continue;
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

  // Waterings, from the older window's start to the present bucket (in progress included).
  const bool can_detect = std::isfinite(span_points) && span_points > 0.0;
  if (can_detect) {
    const double jump = kWateringJumpPoints / span_points;
    const double confirm = kWateringConfirmPoints / span_points;
    const auto bs = static_cast<std::int64_t>(ring.bucket_seconds());
    const std::int64_t lookback =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(kWateringLookbackSeconds) / bs);
    const auto need = static_cast<std::int64_t>(
        std::min<std::int64_t>(static_cast<std::int64_t>(kWateringMinLookback), lookback));
    const MorningWindow& oldest = windows.windows[std::min<std::size_t>(windows.count, 2) - 1];
    const MorningWindow& newest = windows.windows[0];
    const HistoryEncoding& e = ring.encoding();
    for (std::int64_t k = mornings_detail::floor_div(oldest.start, bs); k <= *present; ++k) {
      const HistoryCode c = code_of(ring, k);
      if (c == kHistoryMissing) continue;
      std::int64_t seen = 0;
      HistoryCode highest = 0;
      for (std::int64_t j = k - lookback; j < k; ++j) {
        const HistoryCode b = code_of(ring, j);
        if (b == kHistoryMissing) continue;
        highest = seen == 0 ? b : std::max(highest, b);
        ++seen;
      }
      if (seen < need || e.decode(c) - e.decode(highest) < jump - kEps) continue;
      const Timestamp t = k * bs;
      if (used && t >= windows.windows[*used].start) r.watering_after_plateau = true;
      if (t < windows.day_start) continue;
      // Today's mark: kept unless the next P (the newer window's, when the watering ended
      // before that window began) rejects it against the P before it.
      bool kept = true;
      if (t + bs <= newest.start && p[0] && windows.count > 1 && windows.windows[1].end <= t &&
          p[1]) {
        kept = *p[0] - *p[1] >= confirm - kEps;
      }
      if (kept) r.watered_today = true;
    }
  }

  if (used) {
    r.plateau = p[*used];
    r.plateau_from = windows.windows[*used].end;
  }
  if (r.live && r.plateau && !r.watering_after_plateau && *r.plateau > *r.live) {
    r.effective = *r.plateau;
    r.from_plateau = true;
  }
  return r;
}

void judge_on_effective(const Config& config, Assessment& moisture, double effective) {
  if (moisture.freshness != Freshness::Fresh || !moisture.band || !moisture.value) return;
  moisture.value = 1.0 - std::clamp(effective, 0.0, 1.0);
  // As assess(): a disabled layer is not judged (D-020); moisture has no outdoor exemption.
  moisture.severity =
      config.layer(Layer::Soil).enabled ? classify(*moisture.band, *moisture.value) : Severity::Ok;
}

}  // namespace hearthmap
