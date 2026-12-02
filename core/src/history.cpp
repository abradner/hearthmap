#include "hearthmap/history.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "hearthmap/calibration.h"
#include "hearthmap/severity.h"

namespace hearthmap {

namespace {

// floor(t / d) for a signed t: timestamps before 1970 still fall in the right bucket.
std::int64_t bucket_of(Timestamp t, std::uint32_t seconds) {
  const auto d = static_cast<std::int64_t>(seconds);
  std::int64_t q = t / d;
  if (t % d != 0 && t < 0) --q;
  return q;
}

int clamp_permille(int v) {
  return std::min(1000, std::max(0, v));
}

}  // namespace

HistoryCode encode_moisture(double fraction) {
  if (!std::isfinite(fraction)) return kHistoryMissing;
  const double f = std::min(1.0, std::max(0.0, fraction));
  return static_cast<HistoryCode>(std::lround(f * kHistoryFull));
}

HistoryRing::HistoryRing(HistoryCode* storage, std::size_t buckets, std::uint32_t bucket_seconds) {
  if (storage == nullptr || buckets == 0 || buckets > 65535 || bucket_seconds == 0) return;
  storage_ = storage;
  buckets_ = buckets;
  bucket_seconds_ = bucket_seconds;
  std::fill(storage_, storage_ + storage_size(buckets_), kHistoryMissing);
}

HistoryCode& HistoryRing::slot(std::int64_t bucket) const {
  const auto n = static_cast<std::int64_t>(storage_size(buckets_));
  std::int64_t i = bucket % n;
  if (i < 0) i += n;
  return storage_[static_cast<std::size_t>(i)];
}

bool HistoryRing::advance(Timestamp now) {
  if (!attached()) return false;
  const std::int64_t b = bucket_of(now, bucket_seconds_);
  if (!present_) {
    present_ = b;
    return false;
  }
  if (b < *present_ - static_cast<std::int64_t>(buckets_)) {
    // Stepped back past the whole window (a wrong clock corrected): everything held was recorded
    // under the wrong time, and waiting for real time to reach the old present could take
    // months. Start again from `now`.
    std::fill(storage_, storage_ + storage_size(buckets_), kHistoryMissing);
    present_ = b;
    sum_ = 0.0;
    count_ = 0;
    return false;
  }
  if (b <= *present_) return false;
  const std::int64_t gap = b - *present_;
  if (gap > static_cast<std::int64_t>(buckets_)) {
    std::fill(storage_, storage_ + storage_size(buckets_), kHistoryMissing);
  } else {
    for (std::int64_t k = *present_ + 1; k <= b; ++k) slot(k) = kHistoryMissing;
  }
  present_ = b;
  sum_ = 0.0;
  count_ = 0;
  return true;
}

void HistoryRing::observe(Timestamp now, double fraction) {
  advance(now);
  if (!attached() || !std::isfinite(fraction) || !present_) return;
  if (bucket_of(now, bucket_seconds_) != *present_) return;  // an earlier bucket: ignored
  const double f = std::min(1.0, std::max(0.0, fraction));
  sum_ += f;
  ++count_;
  slot(*present_) = encode_moisture(sum_ / count_);
}

std::size_t HistoryRing::seed(Timestamp now, Timestamp start, std::uint32_t span_seconds,
                              double fraction) {
  advance(now);
  if (!attached() || !present_ || span_seconds == 0) return 0;
  const HistoryCode code = encode_moisture(fraction);
  if (code == kHistoryMissing) return 0;
  // Buckets whose start lies in [start, start + span): from the first start at or after
  // `start`; a span shorter than a bucket that holds no bucket start takes start's bucket.
  const std::int64_t s = static_cast<std::int64_t>(bucket_seconds_);
  // `start` may come from a reply's text: refuse anything that cannot reach the window before
  // doing arithmetic on it (start + span would overflow at the extremes). Bounds come from the
  // present, which came from the clock.
  const Timestamp window_begin = (*present_ - static_cast<std::int64_t>(buckets_)) * s;
  const Timestamp window_end = (*present_ + 1) * s;  // exclusive
  if (start < window_begin - static_cast<Timestamp>(span_seconds) || start >= window_end) return 0;
  std::int64_t first = bucket_of(start, bucket_seconds_);
  if (first * s < start) ++first;
  std::int64_t last = bucket_of(start + static_cast<Timestamp>(span_seconds) - 1, bucket_seconds_);
  if (first > last) first = last = bucket_of(start, bucket_seconds_);
  const std::int64_t oldest = *present_ - static_cast<std::int64_t>(buckets_);
  first = std::max(first, oldest);
  last = std::min(last, *present_);
  std::size_t filled = 0;
  for (std::int64_t b = first; b <= last; ++b) {
    HistoryCode& c = slot(b);
    if (c != kHistoryMissing) continue;
    c = code;
    ++filled;
  }
  return filled;
}

HistoryCode HistoryRing::code_at(std::size_t age) const {
  if (!attached() || !present_ || age > buckets_) return kHistoryMissing;
  return slot(*present_ - static_cast<std::int64_t>(age));
}

std::size_t HistoryRing::completed_samples() const {
  std::size_t n = 0;
  for (std::size_t age = 1; age <= buckets_; ++age) n += code_at(age) != kHistoryMissing ? 1U : 0U;
  return n;
}

std::optional<std::int64_t> HistoryRing::present_bucket() const {
  return present_;
}

bool keeps_history(const Pin& pin) {
  return primary_role(pin.kind) == Role::Moisture;
}

void observe_history(const Config& config, const Readings& readings, Timestamp now,
                     History& history) {
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    HistoryRing* ring = history.find(i);
    if (ring == nullptr) continue;
    const Pin& pin = config.pins[i];
    const std::optional<Assessment> a = assess(config, pin, Role::Moisture, readings, now);
    if (a && a->freshness == Freshness::Fresh && a->value) {
      ring->observe(now, 1.0 - *a->value);
    } else {
      ring->advance(now);
    }
  }
}

void advance_history(History& history, Timestamp now) {
  for (HistoryRing& ring : history.rings) ring.advance(now);
}

std::size_t seed_history(const Config& config, std::size_t pin_index, Timestamp now,
                         Timestamp start, std::uint32_t span_seconds, double raw,
                         History& history) {
  HistoryRing* ring = history.find(pin_index);
  if (ring == nullptr || pin_index >= config.pins.size()) return 0;
  const Pin& pin = config.pins[pin_index];
  if (!pin.calibration) return 0;
  const std::optional<double> f = moisture_fraction(*pin.calibration, raw);
  if (!f) return 0;
  return ring->seed(now, start, span_seconds, *f);
}

void history_view(const HistoryRing& ring, Timestamp now, std::size_t columns,
                  std::optional<std::pair<std::int16_t, std::int16_t>> band, HistoryView& out) {
  out.columns.clear();
  out.available = false;
  out.samples = 0;
  out.band = band;
  out.scale_min = 0;
  out.scale_max = 1000;
  const std::optional<std::int64_t> present = ring.present_bucket();
  if (!ring.attached() || !present) return;
  // How far `now` has moved past the ring's present: that many more buckets are complete.
  const std::int64_t now_bucket = bucket_of(now, ring.bucket_seconds());
  const std::int64_t shift = std::max<std::int64_t>(0, now_bucket - *present);
  const std::size_t window = ring.buckets();
  // Index i, oldest first (0 .. window-1), is the bucket (window - i) buckets before `now`'s,
  // which is ring age (window - i) - shift. Age 0 (the ring's present) is reached only once
  // `now` has passed it (shift >= 1); a negative age is a bucket the ring has not reached.
  auto code_of = [&](std::size_t i) -> HistoryCode {
    const std::int64_t age_now = static_cast<std::int64_t>(window - i);
    const std::int64_t age = age_now - shift;
    if (age < 0) return kHistoryMissing;
    return ring.code_at(static_cast<std::size_t>(age));
  };
  std::size_t samples = 0;
  for (std::size_t i = 0; i < window; ++i) samples += code_of(i) != kHistoryMissing ? 1U : 0U;
  out.samples = samples;
  if (samples < 2 || columns == 0) return;

  out.columns.resize(columns);
  int lo = 1000;
  int hi = 0;
  for (std::size_t c = 0; c < columns; ++c) {
    std::size_t first = 0;
    std::size_t last = 0;  // exclusive
    if (columns >= window) {
      first = ((2 * c + 1) * window) / (2 * columns);  // the bucket under the column's centre
      last = first + 1;
    } else {
      first = c * window / columns;
      last = (c + 1) * window / columns;
    }
    int sum = 0;
    int n = 0;
    for (std::size_t i = first; i < last; ++i) {
      const HistoryCode code = code_of(i);
      if (code == kHistoryMissing) continue;
      sum += moisture_permille(code);
      ++n;
    }
    if (n == 0) {
      out.columns[c] = kSparkGap;
      continue;
    }
    const int v = (sum + n / 2) / n;
    out.columns[c] = static_cast<std::int16_t>(v);
    lo = std::min(lo, v);
    hi = std::max(hi, v);
  }
  if (band) {
    lo = std::min(lo, clamp_permille(band->first));
    hi = std::max(hi, clamp_permille(band->second));
  }
  if (hi - lo < kHistoryMinSpan) {
    const int mid = (lo + hi) / 2;
    lo = mid - kHistoryMinSpan / 2;
    hi = lo + kHistoryMinSpan;
    if (lo < 0) {
      lo = 0;
      hi = kHistoryMinSpan;
    } else if (hi > 1000) {
      hi = 1000;
      lo = 1000 - kHistoryMinSpan;
    }
  }
  const int pad = (hi - lo) / 10;
  out.scale_min = static_cast<std::int16_t>(clamp_permille(lo - pad));
  out.scale_max = static_cast<std::int16_t>(clamp_permille(hi + pad));
  out.available = true;
}

}  // namespace hearthmap
