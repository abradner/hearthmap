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

}  // namespace

HistoryCode HistoryEncoding::encode(double value) const {
  if (!std::isfinite(value) || !(step > 0.0)) return kHistoryMissing;
  const double c = std::round((value - origin) / step);
  return static_cast<HistoryCode>(std::min<double>(max_code, std::max(0.0, c)));
}

HistoryEncoding history_encoding(Role role, TemperatureUnit unit) {
  switch (role) {
    case Role::Temperature:
      return unit == TemperatureUnit::Fahrenheit ? HistoryEncoding{-40.0, 0.01, 22500}
                                                 : HistoryEncoding{-40.0, 0.01, 12500};
    case Role::Humidity: return HistoryEncoding{0.0, 0.1, 1000};
    default: return HistoryEncoding{0.0, 0.001, 1000};
  }
}

HistoryCode encode_moisture(double fraction) {
  return history_encoding(Role::Moisture, TemperatureUnit::Celsius).encode(fraction);
}

HistoryRing::HistoryRing(HistoryCode* storage, std::size_t buckets, std::uint32_t bucket_seconds,
                         HistoryEncoding encoding) {
  if (storage == nullptr || buckets == 0 || buckets > 65535 || bucket_seconds == 0) return;
  encoding_ = encoding;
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

void HistoryRing::observe(Timestamp now, double value) {
  advance(now);
  if (!attached() || !std::isfinite(value) || !present_) return;
  if (bucket_of(now, bucket_seconds_) != *present_) return;  // an earlier bucket: ignored
  const double lo = encoding_.origin;
  const double hi = encoding_.decode(encoding_.max_code);
  sum_ += std::min(hi, std::max(lo, value));
  ++count_;
  slot(*present_) = encoding_.encode(sum_ / count_);
}

std::size_t HistoryRing::seed(Timestamp now, Timestamp start, std::uint32_t span_seconds,
                              double value) {
  advance(now);
  if (!attached() || !present_ || span_seconds == 0) return 0;
  const HistoryCode code = encoding_.encode(value);
  if (code == kHistoryMissing) return 0;
  const std::int64_t s = static_cast<std::int64_t>(bucket_seconds_);
  // `start` may come from a reply's text: refuse anything that cannot reach the window before
  // doing arithmetic on it (start + span would overflow at the extremes). Bounds come from the
  // present, which came from the clock.
  const Timestamp window_begin = (*present_ - static_cast<std::int64_t>(buckets_)) * s;
  const Timestamp window_end = (*present_ + 1) * s;  // exclusive
  if (start < window_begin - static_cast<Timestamp>(span_seconds) || start >= window_end) return 0;
  std::int64_t first = bucket_of(start, bucket_seconds_);
  std::int64_t last = first;
  if (span_seconds >= bucket_seconds_) {
    // A span of a bucket or more: the buckets whose start lies in it.
    if (first * s < start) ++first;
    last = bucket_of(start + static_cast<Timestamp>(span_seconds) - 1, bucket_seconds_);
  }
  // A shorter span describes the bucket it starts in, even when it runs into the next.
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

const HistoryRing* History::find(std::size_t pin, Role role) const {
  for (const HistorySeries& s : series) {
    if (s.pin == pin && s.role == role && s.ring.attached()) return &s.ring;
  }
  return nullptr;
}

bool History::pending(std::size_t pin, Role role) const {
  for (const HistorySeries& s : series) {
    if (s.pin == pin && s.role == role) return s.pending;
  }
  return false;
}

HistoryRing* History::find(std::size_t pin, Role role) {
  for (HistorySeries& s : series) {
    if (s.pin == pin && s.role == role && s.ring.attached()) return &s.ring;
  }
  return nullptr;
}

namespace {

bool binds(const Pin& pin, Role role) {
  for (const EntityBinding& b : pin.entities) {
    if (b.role == role) return true;
  }
  return false;
}

// Tenths of the display unit (HistoryView).
int hundredths(Role role, double value) {
  return static_cast<int>(std::lround(value * (role == Role::Moisture ? 10000.0 : 100.0)));
}

// The encoding's range in hundredths of the display unit.
std::pair<int, int> range_hundredths(Role role, TemperatureUnit unit) {
  const HistoryEncoding e = history_encoding(role, unit);
  return {hundredths(role, e.origin), hundredths(role, e.decode(e.max_code))};
}

}  // namespace

std::size_t history_roles(const Pin& pin, std::array<Role, 2>& out) {
  std::size_t n = 0;
  if (primary_role(pin.kind) == Role::Moisture) {
    if (binds(pin, Role::Moisture)) out[n++] = Role::Moisture;
  } else if (pin.kind == PinKind::Temperature || pin.kind == PinKind::Humidity) {
    for (Role r : {Role::Temperature, Role::Humidity}) {
      if (binds(pin, r)) out[n++] = r;
    }
  }
  return n;
}

void history_series(const Config& config, std::vector<HistorySeries>& out) {
  out.clear();
  std::array<Role, 2> roles{};
  // Exactly one record per series: the vector is sized once at boot and kept (internal RAM on
  // the panel, so no growth slack).
  std::size_t total = 0;
  for (const Pin& pin : config.pins) total += history_roles(pin, roles);
  if (out.capacity() != total) std::vector<HistorySeries>().swap(out);
  out.reserve(total);
  for (const bool moisture : {true, false}) {
    for (std::size_t i = 0; i < config.pins.size(); ++i) {
      const std::size_t n = history_roles(config.pins[i], roles);
      for (std::size_t k = 0; k < n; ++k) {
        if ((roles[k] == Role::Moisture) != moisture) continue;
        HistorySeries s;
        s.pin = i;
        s.role = roles[k];
        out.push_back(s);
      }
    }
  }
}

void observe_history(const Config& config, const Readings& readings, Timestamp now,
                     History& history) {
  for (HistorySeries& s : history.series) {
    if (!s.ring.attached() || s.pin >= config.pins.size()) continue;
    const std::optional<Assessment> a = assess(config, config.pins[s.pin], s.role, readings, now);
    if (a && a->freshness == Freshness::Fresh && a->value) {
      s.ring.observe(now, s.role == Role::Moisture ? 1.0 - *a->value : *a->value);
    } else {
      s.ring.advance(now);
    }
  }
}

void advance_history(History& history, Timestamp now) {
  for (HistorySeries& s : history.series) s.ring.advance(now);
}

std::size_t seed_history(const Config& config, std::size_t pin_index, Role role, Timestamp now,
                         Timestamp start, std::uint32_t span_seconds, double raw,
                         History& history) {
  HistoryRing* ring = history.find(pin_index, role);
  if (ring == nullptr || pin_index >= config.pins.size()) return 0;
  double value = raw;
  if (role == Role::Moisture) {
    const Pin& pin = config.pins[pin_index];
    if (!pin.calibration) return 0;
    const std::optional<double> f = moisture_fraction(*pin.calibration, raw);
    if (!f) return 0;
    value = *f;
  }
  return ring->seed(now, start, span_seconds, value);
}

int history_min_span(Role role, TemperatureUnit unit) {
  switch (role) {
    case Role::Temperature: return unit == TemperatureUnit::Fahrenheit ? 720 : 400;
    case Role::Humidity: return 2000;
    default: return 2000;
  }
}

void history_view(const HistoryRing& ring, Timestamp now, const HistoryViewSpec& spec,
                  HistoryView& out) {
  out.columns.clear();
  out.kept = ring.attached();
  out.role = spec.role;
  out.available = false;
  out.samples = 0;
  out.band = spec.band;
  out.day_ticks = 0;
  const auto [range_lo, range_hi] = range_hundredths(spec.role, spec.unit);
  out.scale_min = static_cast<std::int16_t>(range_lo);
  out.scale_max = static_cast<std::int16_t>(range_hi);
  out.low = out.high = out.latest = 0;
  out.low_column = out.high_column = out.latest_column = 0;
  const std::optional<std::int64_t> present = ring.present_bucket();
  if (!ring.attached() || !present || spec.columns == 0) return;
  // Column indices (low_column, day ticks...) are int16: at most kHistoryMaxColumns.
  const std::size_t columns = std::min(spec.columns, kHistoryMaxColumns);
  const std::size_t window = ring.buckets();
  const auto bs = static_cast<std::int64_t>(ring.bucket_seconds());
  // How far `now` has moved past the ring's present: that many more buckets are complete.
  const std::int64_t now_bucket = bucket_of(now, ring.bucket_seconds());
  const std::int64_t shift = std::max<std::int64_t>(0, now_bucket - *present);

  // Day ticks: local midnights strictly inside the window [start, end).
  // From the window the columns read: it ends at `now`'s bucket, or at the ring's present when
  // `now` is before it (shift 0).
  const std::int64_t end_bucket = *present + shift;
  const std::int64_t start_t = (end_bucket - static_cast<std::int64_t>(window)) * bs;
  const std::int64_t span_t = static_cast<std::int64_t>(window) * bs;
  {
    const std::int64_t off = spec.utc_offset_seconds;
    std::int64_t day = bucket_of(start_t + off, 86400) + 1;  // the first local midnight after start
    for (; out.day_ticks < kHistoryMaxDayTicks; ++day) {
      const std::int64_t m = day * 86400 - off;
      if (m >= start_t + span_t) break;
      out.day_tick_columns[out.day_ticks] =
          static_cast<std::int16_t>((m - start_t) * static_cast<std::int64_t>(columns) / span_t);
      out.day_tick_weekdays[out.day_ticks] = static_cast<std::uint8_t>(((day % 7) + 7 + 3) % 7);
      ++out.day_ticks;
    }
  }

  // Index i, oldest first (0 .. window-1), is the bucket (window - i) buckets before `now`'s,
  // which is ring age (window - i) - shift. Age 0 (the ring's present) is reached only once
  // `now` has passed it (shift >= 1); a negative age is a bucket the ring has not reached.
  const HistoryEncoding& enc = ring.encoding();
  auto value_of = [&](std::size_t i) -> std::optional<int> {
    const std::int64_t age = static_cast<std::int64_t>(window - i) - shift;
    if (age < 0) return std::nullopt;
    const HistoryCode code = ring.code_at(static_cast<std::size_t>(age));
    if (code == kHistoryMissing) return std::nullopt;
    return hundredths(spec.role, enc.decode(code));
  };
  auto bucket_range = [&](std::size_t c) {
    if (columns >= window) {
      // The bucket under the centre. 64-bit products: on a 32-bit size_t, (2c + 1) * window
      // wraps for rings and plots of tens of thousands.
      const auto b = static_cast<std::size_t>((2 * std::uint64_t{c} + 1) * window /
                                              (2 * std::uint64_t{columns}));
      return std::make_pair(b, b + 1);
    }
    return std::make_pair(static_cast<std::size_t>(std::uint64_t{c} * window / columns),
                          static_cast<std::size_t>((std::uint64_t{c} + 1) * window / columns));
  };
  std::size_t samples = 0;
  std::size_t low_i = 0;
  std::size_t high_i = 0;
  std::size_t latest_i = 0;
  int low = 0;
  int high = 0;
  for (std::size_t i = 0; i < window; ++i) {
    const std::optional<int> v = value_of(i);
    if (!v) continue;
    if (samples == 0 || *v < low) {
      low = *v;
      low_i = i;
    }
    if (samples == 0 || *v > high) {
      high = *v;
      high_i = i;
    }
    latest_i = i;
    ++samples;
  }
  out.samples = samples;
  if (samples < 2) return;

  out.columns.resize(columns);
  bool low_set = false;
  bool high_set = false;
  bool latest_set = false;
  for (std::size_t c = 0; c < columns; ++c) {
    const auto [first, last] = bucket_range(c);
    int sum = 0;
    int n = 0;
    for (std::size_t i = first; i < last; ++i) {
      const std::optional<int> v = value_of(i);
      if (v) {
        sum += *v;
        ++n;
      }
      // The first column showing each marked bucket.
      if (!low_set && i == low_i) {
        out.low_column = static_cast<std::int16_t>(c);
        low_set = true;
      }
      if (!high_set && i == high_i) {
        out.high_column = static_cast<std::int16_t>(c);
        high_set = true;
      }
      if (!latest_set && i == latest_i) {
        out.latest_column = static_cast<std::int16_t>(c);
        latest_set = true;
      }
    }
    if (n == 0) {
      out.columns[c] = kSparkGap;
      continue;
    }
    // Round half away from zero (temperatures can be negative).
    const int m = sum >= 0 ? (sum + n / 2) / n : -((-sum + n / 2) / n);
    out.columns[c] = static_cast<std::int16_t>(m);
  }
  out.low = static_cast<std::int16_t>(low);
  out.high = static_cast<std::int16_t>(high);
  out.latest = static_cast<std::int16_t>(value_of(latest_i).value_or(0));

  // The samples alone set the scale: the band is shaded where it falls (D-081).
  int lo = low;
  int hi = high;
  const int min_span = history_min_span(spec.role, spec.unit);
  if (hi - lo < min_span) {
    const int mid = (lo + hi) / 2;
    lo = mid - min_span / 2;
    hi = lo + min_span;
    if (lo < range_lo) {
      lo = range_lo;
      hi = range_lo + min_span;
    } else if (hi > range_hi) {
      hi = range_hi;
      lo = range_hi - min_span;
    }
  }
  const int pad = (hi - lo) / 10;
  out.scale_min = static_cast<std::int16_t>(std::max(range_lo, lo - pad));
  out.scale_max = static_cast<std::int16_t>(std::min(range_hi, hi + pad));
  out.available = true;
}

}  // namespace hearthmap
