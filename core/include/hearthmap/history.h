// history.h — soil moisture over the past week, per plant, for the overlay's sparkline.
//
// Pure: no clock, no I/O, no allocation of its own. A HistoryRing is a view over storage the
// embedder owns (on the panel, PSRAM through the component's memory port; docs/decisions.md
// D-081), so core never decides where the bytes live. Time arrives as an argument.
//
// What is stored: one byte per bucket of `bucket_seconds` (default 30 minutes), the moisture
// fraction (0 = the sensor's calibrated dry, 1 = its wet; 1 - thirst) quantised to
// 0..kHistoryFull, or kHistoryMissing where nothing was observed. A gap stays a gap: nothing is
// interpolated or carried across it (AGENTS.md principle 1).
//
// Two ways in:
// - observe(): a live reading. A bucket's value is the mean of the observations made while it
//   was the present bucket. The embedder observes at a fixed cadence (the panel: once a minute,
//   from the current readings), which makes it the time-weighted mean of the value as it stood,
//   the same quantity Home Assistant's statistics record; a sensor that holds a steady value
//   (and so sends no new state) still fills its buckets while its reading is fresh.
// - seed(): a value for a past span from another source (Home Assistant's recorder statistics).
//   It fills only buckets that are still missing, so it never overwrites what the panel saw.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/readings.h"

namespace hearthmap {

/// 30-minute buckets, 7 days: the panel's defaults. A smaller board passes smaller numbers to
/// HistoryRing; nothing else in core assumes them.
inline constexpr std::uint32_t kDefaultHistoryBucketSeconds = 1800;
inline constexpr std::size_t kDefaultHistoryBuckets = 336;

/// One stored sample. 0..kHistoryFull is the moisture fraction in steps of 1/kHistoryFull
/// (0.4 %); kHistoryMissing marks a bucket with no data.
using HistoryCode = std::uint8_t;
inline constexpr HistoryCode kHistoryFull = 250;
inline constexpr HistoryCode kHistoryMissing = 255;

/// `fraction` clamped to 0..1 and rounded to the nearest code; non-finite -> kHistoryMissing.
HistoryCode encode_moisture(double fraction);
/// The code's moisture in permille (0..1000). `code` must not be kHistoryMissing.
inline constexpr int moisture_permille(HistoryCode code) {
  return static_cast<int>(code) * 1000 / kHistoryFull;
}

class HistoryRing {
 public:
  /// Bytes of storage for a ring of `buckets` completed buckets: one more holds the bucket in
  /// progress (the present).
  static constexpr std::size_t storage_size(std::size_t buckets) { return buckets + 1; }

  /// Detached: holds nothing, every query answers "missing", every write is ignored.
  HistoryRing() = default;
  /// Attaches `storage` (storage_size(buckets) bytes, owned by the caller, outliving the ring)
  /// and fills it with kHistoryMissing. Detached instead when `storage` is null, `buckets` is 0
  /// or above 65535, or `bucket_seconds` is 0.
  HistoryRing(HistoryCode* storage, std::size_t buckets, std::uint32_t bucket_seconds);

  bool attached() const { return storage_ != nullptr; }
  std::size_t buckets() const { return buckets_; }
  std::uint32_t bucket_seconds() const { return bucket_seconds_; }

  /// Makes `now`'s bucket the present one. Buckets passed over get kHistoryMissing (a gap); a
  /// jump of more than buckets() clears everything. A `now` up to buckets() buckets before the
  /// present is ignored (the clock stepped back): nothing is rewritten, and observations wait
  /// until time reaches the present again. Further back than that (a clock that was far ahead,
  /// corrected) clears everything and makes `now`'s bucket the present, so the ring works again
  /// at once. Returns true when the present moved forward, that is when at least one bucket
  /// completed.
  bool advance(Timestamp now);

  /// advance(now), then adds `fraction` (clamped to 0..1) to the present bucket, whose value
  /// becomes the mean of the observations made in it. The first observation in a bucket
  /// replaces whatever seed() put there: live data wins. Non-finite `fraction`: advance only.
  void observe(Timestamp now, double fraction);

  /// advance(now), then, for a span of at least one bucket, writes `fraction` into every bucket
  /// whose start lies in [start, start + span_seconds) and that is inside the window (the present
  /// and the buckets() before it) and still missing. A `start` that cannot reach the window is
  /// refused before any arithmetic on it, so any int64 is safe (it may come from a reply's text). A
  /// span shorter than a bucket fills only the bucket that contains `start`, if missing, even when
  /// the span runs into the next bucket (so the first such seed reaching a bucket wins). Returns
  /// how many buckets it filled. Non-finite `fraction` or span 0: fills nothing.
  std::size_t seed(Timestamp now, Timestamp start, std::uint32_t span_seconds, double fraction);

  /// The bucket `age` buckets before the present (0 = the present, in progress; 1 = the last
  /// completed). kHistoryMissing past the window, when detached, or before the first advance.
  HistoryCode code_at(std::size_t age) const;
  /// Completed buckets (ages 1..buckets()) that hold a value.
  std::size_t completed_samples() const;
  /// The present bucket's number (start time / bucket_seconds); nullopt before the first
  /// advance.
  std::optional<std::int64_t> present_bucket() const;

 private:
  HistoryCode& slot(std::int64_t bucket) const;

  HistoryCode* storage_ = nullptr;
  std::size_t buckets_ = 0;
  std::uint32_t bucket_seconds_ = 0;
  std::optional<std::int64_t> present_;
  double sum_ = 0.0;  ///< of the present bucket's live observations
  std::uint32_t count_ = 0;
};

/// The rings of a config's pins, by pin index. A pin with no ring (index past the end, or a
/// detached ring) has no history. The embedder sizes `rings` to the pin count and attaches the
/// rings of the pins that keep_history().
struct History {
  std::vector<HistoryRing> rings;

  /// The ring for `pin_index` when attached, else nullptr.
  const HistoryRing* find(std::size_t pin_index) const {
    return pin_index < rings.size() && rings[pin_index].attached() ? &rings[pin_index] : nullptr;
  }
  HistoryRing* find(std::size_t pin_index) {
    return pin_index < rings.size() && rings[pin_index].attached() ? &rings[pin_index] : nullptr;
  }
};

/// Pins that keep a history: plant and soil pins (their primary role is Moisture).
bool keeps_history(const Pin& pin);

/// For every pin with a ring: advance it to `now`, and when the pin's moisture assessment is
/// Fresh, observe its moisture (1 - thirst). Stale, missing or unavailable readings record
/// nothing, so the bucket stays a gap unless a fresh observation lands in it.
void observe_history(const Config& config, const Readings& readings, Timestamp now,
                     History& history);

/// Advances every attached ring to `now` and observes nothing: for an embedder whose readings
/// cannot be confirmed right now (the panel while Home Assistant is disconnected), so the time
/// passes as gaps that a later seed can fill.
void advance_history(History& history, Timestamp now);

/// Seeds pin `pin_index`'s ring from a raw sensor value (the reading's own units) for the span
/// [start, start + span_seconds), converted with the pin's calibration (moisture_fraction()).
/// Returns the buckets filled (HistoryRing::seed()); 0 when the pin has no ring, no calibration,
/// or the value does not convert.
std::size_t seed_history(const Config& config, std::size_t pin_index, Timestamp now,
                         Timestamp start, std::uint32_t span_seconds, double raw, History& history);

/// What build_view_model() needs to fill ViewModel::overlay_history: the rings, and how many
/// columns the UI's sparkline has (ui_lvgl's Screen::sparkline_columns()). No rings or 0 columns:
/// the overlay has no history.
struct HistorySource {
  const History* history = nullptr;
  std::size_t columns = 0;
};

/// Sparkline columns where no sample falls.
inline constexpr std::int16_t kSparkGap = -1;

/// The overlay's sparkline, already reduced to the UI's width. Moisture in permille throughout
/// (0 = calibrated dry at the bottom, 1000 = wet at the top), the same direction as the overlay's
/// bar.
struct HistoryView {
  /// At least two completed samples in the window. False: the UI says "No history yet", and
  /// `columns` is empty.
  bool available = false;
  /// One value per column, oldest first, the newest completed bucket last: the mean of the
  /// samples whose buckets fall in the column, or kSparkGap. With more columns than buckets,
  /// each column takes the bucket under its centre.
  std::vector<std::int16_t> columns;
  /// The plot's vertical range, permille: the samples' range and the band, widened to at least
  /// kHistoryMinSpan, padded by a tenth of the span on each side, within 0..1000.
  std::int16_t scale_min = 0;
  std::int16_t scale_max = 1000;
  /// The happy band (lo, hi) in moisture permille, the range the overlay's bar marks "happy"
  /// (from the moisture assessment's band: 1 - comfort_max .. 1 - comfort_min); nullopt when the
  /// assessment carries none.
  std::optional<std::pair<std::int16_t, std::int16_t>> band;
  /// Present completed samples in the window.
  std::size_t samples = 0;
};

/// The smallest vertical range the sparkline is drawn over, permille, so a steady plant does not
/// fill the plot with sensor noise.
inline constexpr int kHistoryMinSpan = 100;

/// Fills `out` for `ring` at `now`, reduced to `columns` columns, with `band` as given (moisture
/// permille). The window is the ring's buckets() buckets completed by `now`: the ones before
/// `now`'s bucket, so a ring last advanced earlier reads as if advanced to `now` (buckets
/// passed since are gaps), and a `now` before the ring's present reads the ring as it stands.
/// Reuses `out.columns`' storage. Fewer than two completed samples, or `columns` 0: available
/// false, columns cleared.
void history_view(const HistoryRing& ring, Timestamp now, std::size_t columns,
                  std::optional<std::pair<std::int16_t, std::int16_t>> band, HistoryView& out);

}  // namespace hearthmap
