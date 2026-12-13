// history.h — the past week of soil moisture, temperature and humidity, per pin, for the
// overlay's graphs.
//
// Pure: no clock, no I/O, no allocation of its own. A HistoryRing is a view over storage the
// embedder owns (on the panel, PSRAM through the component's memory port; docs/decisions.md
// D-081), so core never decides where the bytes live. Time arrives as an argument.
//
// What is stored: two bytes per bucket of `bucket_seconds` (default 30 minutes): the value in a
// fixed range per quantity (HistoryEncoding: moisture as the fraction of the sensor's calibrated
// span, 1 - thirst; temperature and humidity as read), in steps finer than any sensor reports, or
// kHistoryMissing where nothing was observed. A gap stays a gap: nothing is interpolated or
// carried across it (AGENTS.md principle 1).
//
// Two ways in:
// - observe(): a live reading. A bucket's value is the mean of the observations made while it
//   was the present bucket. The embedder observes at a fixed cadence (the panel: once a minute,
//   from the current readings), so it is the mean of once-a-minute samples: close to, not
//   exactly, the time-weighted mean of the value as it stood. A sensor that holds a steady value
//   (and so sends no new state) still fills its buckets while its reading is fresh. Each sample
//   is converted (moisture through the pin's calibration, clamped to 0..1) before averaging.
// - seed(): a value for a past span from another source (Home Assistant's recorder statistics:
//   the time-weighted mean of the raw states, converted after averaging). It approximates what
//   observe() would have recorded: the two agree while the readings stay inside the calibrated
//   span (the conversion is linear there) and differ when they cross its ends (clamping before
//   averaging is not clamping after). It fills only buckets that are still missing, so it never
//   overwrites what the panel saw.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/mornings.h"
#include "hearthmap/readings.h"

namespace hearthmap {

/// 30-minute buckets, 7 days: the panel's defaults. A smaller board passes smaller numbers to
/// HistoryRing; nothing else in core assumes them.
inline constexpr std::uint32_t kDefaultHistoryBucketSeconds = 1800;
inline constexpr std::size_t kDefaultHistoryBuckets = 336;

/// One stored sample: 0..max_code steps of the series' HistoryEncoding; kHistoryMissing marks a
/// bucket with no data. Two bytes (D-081: one byte drew visible stairs at 192 px).
using HistoryCode = std::uint16_t;
inline constexpr HistoryCode kHistoryMissing = 0xFFFF;

/// How a series' values map to codes: value = origin + code * step, for codes 0..max_code.
/// Values outside the range are clamped to its ends.
struct HistoryEncoding {
  double origin = 0.0;
  double step = 0.001;
  HistoryCode max_code = 1000;
  /// `value` clamped to the range and rounded to the nearest code; non-finite ->
  /// kHistoryMissing.
  HistoryCode encode(double value) const;
  /// The code's value. `code` must not be kHistoryMissing.
  double decode(HistoryCode code) const { return origin + static_cast<double>(code) * step; }
};

/// The fixed range each quantity is stored in (D-081), in steps finer than any sensor reports:
/// - Moisture: the fraction of the calibrated span, 0..1 in steps of 0.001 (0.1 %).
/// - Temperature: -40 to 85 °C in 0.01 °C steps (12,500 codes); with a Fahrenheit config the
///   same physical range in its unit, -40 to 185 °F, in 0.01 °F steps (22,500 codes).
/// - Humidity: 0 to 100 %RH in 0.1 % steps.
/// Any other role: the moisture encoding (no series is kept for it).
HistoryEncoding history_encoding(Role role, TemperatureUnit unit);

/// The moisture encoding's code for `fraction` (history_encoding(Role::Moisture, ...)).
HistoryCode encode_moisture(double fraction);
/// A moisture code in permille (0..1000): the code itself. `code` must not be kHistoryMissing.
inline constexpr int moisture_permille(HistoryCode code) {
  return static_cast<int>(code);
}

/// Timestamps: `now` (from a clock) is assumed to lie within +-2^53 seconds of 1970 (about 285
/// million years); every clock and parser in this repo yields far less (the panel's clock is
/// valid from 2019, fixtures parse years up to 9999). Bucket arithmetic on `now` is not guarded
/// beyond that. A seed's `start`, which may come from a reply's text, is any int64: it is checked
/// against the window before any arithmetic (HistoryRing::seed()).
class HistoryRing {
 public:
  /// Bytes of storage for a ring of `buckets` completed buckets: one more holds the bucket in
  /// progress (the present).
  static constexpr std::size_t storage_size(std::size_t buckets) { return buckets + 1; }

  /// Detached: holds nothing, every query answers "missing", every write is ignored.
  HistoryRing() = default;
  /// Attaches `storage` (storage_size(buckets) bytes, owned by the caller, outliving the ring)
  /// and fills it with kHistoryMissing. Detached instead when `storage` is null, `buckets` is 0
  /// or above 65535, or `bucket_seconds` is 0. Values are stored with `encoding`.
  HistoryRing(HistoryCode* storage, std::size_t buckets, std::uint32_t bucket_seconds,
              HistoryEncoding encoding = HistoryEncoding{});

  bool attached() const { return storage_ != nullptr; }
  std::size_t buckets() const { return buckets_; }
  std::uint32_t bucket_seconds() const { return bucket_seconds_; }
  const HistoryEncoding& encoding() const { return encoding_; }

  /// Makes `now`'s bucket the present one. Buckets passed over get kHistoryMissing (a gap); a
  /// jump of more than buckets() clears everything. A `now` up to buckets() buckets before the
  /// present is ignored (the clock stepped back): nothing is rewritten, and observations wait
  /// until time reaches the present again. Further back than that (a clock that was far ahead,
  /// corrected) clears everything and makes `now`'s bucket the present, so the ring works again
  /// at once. Returns true when the present moved forward, that is when at least one bucket
  /// completed.
  bool advance(Timestamp now);

  /// advance(now), then adds `value` (clamped to the encoding's range) to the present bucket,
  /// whose value becomes the mean of the observations made in it. The first observation in a
  /// bucket replaces whatever seed() put there: live data wins. Non-finite `value`: advance only.
  void observe(Timestamp now, double value);

  /// advance(now), then, for a span of at least one bucket, writes `value` into every bucket
  /// whose start lies in [start, start + span_seconds) and that is inside the window (the
  /// present and the buckets() before it) and still missing. A `start` that cannot reach the
  /// window is refused before any arithmetic on it, so any int64 is safe (it may come from a
  /// reply's text). A span shorter than a bucket fills only the bucket that contains `start`, if
  /// missing, even when the span runs into the next bucket (so the first such seed reaching a
  /// bucket wins). Returns how many buckets it filled. Non-finite `value` or span 0: fills
  /// nothing.
  std::size_t seed(Timestamp now, Timestamp start, std::uint32_t span_seconds, double value);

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
  HistoryEncoding encoding_{};
  std::optional<std::int64_t> present_;
  double sum_ = 0.0;  ///< of the present bucket's live observations
  std::uint32_t count_ = 0;
};

/// One kept series: a pin's role and its ring.
struct HistorySeries {
  std::size_t pin = 0;  ///< into Config::pins
  Role role = Role::Moisture;
  HistoryRing ring;
  /// Its past is still on its way (the panel: from boot until this series' seed has answered,
  /// the first seeding round has ended, or the wait for it has timed out; D-086). The soil rule
  /// then holds a dry-side verdict reached on the live reading alone. False where nothing seeds.
  bool pending = false;
};

/// Every series of a config, in history_series() order. The embedder fills `series` with
/// history_series() and attaches each ring (history_encoding(role, unit)).
struct History {
  std::vector<HistorySeries> series;

  /// The attached ring for (pin, role), else nullptr.
  const HistoryRing* find(std::size_t pin, Role role) const;
  /// Whether the (pin, role) series is pending (HistorySeries::pending); false when there is none.
  bool pending(std::size_t pin, Role role) const;
  HistoryRing* find(std::size_t pin, Role role);
};

/// The roles `pin` keeps a history for, written into `out`, how many returned: Moisture on
/// plant and soil pins; Temperature, then Humidity, on temperature and humidity pins, each where
/// the pin binds it. Nothing for other kinds.
std::size_t history_roles(const Pin& pin, std::array<Role, 2>& out);

/// `out` (cleared first) gets one detached series per kept (pin, role): every moisture series
/// first, in pin order, then every climate series, in pin order, temperature before humidity.
/// Its capacity is exactly the series count (one allocation, no growth slack).
/// The panel stores and seeds them in this order, so plants come first.
void history_series(const Config& config, std::vector<HistorySeries>& out);

/// For every attached series: advance it to `now`, and when its role's assessment is Fresh,
/// observe its value (moisture: 1 - thirst; temperature and humidity: as assessed). Stale,
/// missing or unavailable readings record nothing, so the bucket stays a gap unless a fresh
/// observation lands in it.
void observe_history(const Config& config, const Readings& readings, Timestamp now,
                     History& history);

/// Advances every attached ring to `now` and observes nothing: for an embedder whose readings
/// cannot be confirmed right now (the panel while Home Assistant is disconnected), so the time
/// passes as gaps that a later seed can fill.
void advance_history(History& history, Timestamp now);

/// Seeds the (pin_index, role) series from a raw sensor value (the reading's own units) for the
/// span [start, start + span_seconds): moisture converted with the pin's calibration
/// (moisture_fraction()), temperature and humidity as given. Returns the buckets filled
/// (HistoryRing::seed()); 0 when there is no such series, a moisture pin has no calibration, or
/// the value does not convert.
std::size_t seed_history(const Config& config, std::size_t pin_index, Role role, Timestamp now,
                         Timestamp start, std::uint32_t span_seconds, double raw, History& history);

/// What build_view_model() needs to fill ViewModel::overlay_history: the series, how many
/// columns the UI's graphs have (ui_lvgl's Screen::history_columns()), and the offset of local
/// time from UTC, for the day ticks. No series or 0 columns: the overlay has no history.
/// `mornings`: last night's plateau windows for the soil rule (soil_rule.h, D-086), computed by
/// the embedder with its time zone (morning_windows()); count 0 (the default, and on the panel
/// before its clock is valid) gives the rule no plateau, so it judges on the live reading.
struct HistorySource {
  const History* history = nullptr;
  std::size_t columns = 0;
  std::int32_t utc_offset_seconds = 0;
  MorningWindows mornings{};
};

/// Graph columns where no sample falls: below every quantity's range (temperature reaches
/// negative values, so a gap cannot be -1).
inline constexpr std::int16_t kSparkGap = -32768;
/// The most columns a graph has: its column indices are int16. history_view() clamps to it.
inline constexpr std::size_t kHistoryMaxColumns = 32767;
/// The most day boundaries a week's window can hold.
inline constexpr std::size_t kHistoryMaxDayTicks = 8;

/// One overlay graph, already reduced to the UI's width. Every value is in hundredths of the
/// quantity's display unit: moisture in hundredths of a percent of the calibrated span
/// (0 = dry at the bottom, 10000 = wet at the top, the overlay bar's direction), temperature in
/// hundredths of a degree in the config's unit, humidity in hundredths of a percent.
struct HistoryView {
  /// The pin keeps this series (an attached ring). False: the UI shows no graph for it.
  bool kept = false;
  Role role = Role::Moisture;
  /// At least two completed samples in the window. False: the UI says "No history yet", and
  /// `columns` is empty.
  bool available = false;
  /// One value per column, oldest first, the newest completed bucket last: the mean of the
  /// samples whose buckets fall in the column, or kSparkGap. With more columns than buckets,
  /// each column takes the bucket under its centre.
  std::vector<std::int16_t> columns;
  /// The plot's vertical range: the samples' range, widened to the role's minimum span
  /// (moisture 20 %, temperature 4 °C or 7.2 °F, humidity 20 %), padded by a tenth of the span on
  /// each side, within the role's encoding range. The band never stretches it, so a plant inside
  /// its happy band still shows its drying slope and watering jumps at full height.
  std::int16_t scale_min = 0;
  std::int16_t scale_max = 10000;
  /// The comfort band (lo, hi): for moisture the plant's happy band (1 - comfort_max ..
  /// 1 - comfort_min of the moisture assessment, the range the overlay's bar marks "happy");
  /// for temperature and humidity the layer's comfort band, absent for a pin in an outdoor room
  /// (never judged against indoor comfort, D-006). It may lie partly or wholly outside the
  /// scale; the UI shades what falls inside. nullopt when there is none.
  std::optional<std::pair<std::int16_t, std::int16_t>> band;
  /// Present completed samples in the window.
  std::size_t samples = 0;
  /// The window's lowest and highest samples and the columns they fall in (the first of equal
  /// ones), and its newest sample and its column. Meaningful when available.
  std::int16_t low = 0;
  std::int16_t high = 0;
  std::int16_t low_column = 0;
  std::int16_t high_column = 0;
  std::int16_t latest = 0;
  std::int16_t latest_column = 0;
  /// Local midnights inside the window, oldest first: the column each falls in and the weekday
  /// of the day it starts (0 = Monday .. 6 = Sunday). Filled whenever columns > 0.
  std::array<std::int16_t, kHistoryMaxDayTicks> day_tick_columns{};
  std::array<std::uint8_t, kHistoryMaxDayTicks> day_tick_weekdays{};
  std::size_t day_ticks = 0;
};

/// The smallest vertical range a graph is drawn over, in hundredths of the display unit, so a
/// steady reading does not fill the plot with sensor noise.
int history_min_span(Role role, TemperatureUnit unit);

/// What history_view() draws for one series.
struct HistoryViewSpec {
  Role role = Role::Moisture;
  TemperatureUnit unit = TemperatureUnit::Celsius;
  std::size_t columns = 0;
  std::int32_t utc_offset_seconds = 0;
  std::optional<std::pair<std::int16_t, std::int16_t>> band;  ///< hundredths, as HistoryView::band
};

/// Fills `out` for `ring` at `now` (kept = ring attached). The window is the ring's buckets()
/// buckets completed by `now`: the ones before `now`'s bucket, so a ring last advanced earlier
/// reads as if advanced to `now` (buckets passed since are gaps), and a `now` before the ring's
/// present reads the ring as it stands. Reuses `out.columns`' storage. Fewer than two completed
/// samples, or 0 columns: available false, columns cleared.
void history_view(const HistoryRing& ring, Timestamp now, const HistoryViewSpec& spec,
                  HistoryView& out);

}  // namespace hearthmap
