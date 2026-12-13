// history.h: the per-plant moisture ring, its seeding, and the sparkline the overlay draws.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "flat_fixture.h"
#include "hearthmap/history.h"
#include "hearthmap/view_model.h"

using namespace hearthmap;
using namespace hearthmap::test;

namespace {

constexpr std::uint32_t kBucket = 1800;
// A bucket boundary well inside 2026, so ages are easy to read: bucket n starts at kT0 + n*1800.
constexpr Timestamp kT0 = 1768467600 - 1768467600 % kBucket;

struct Ring {
  std::vector<HistoryCode> storage;
  HistoryRing ring;
  explicit Ring(std::size_t buckets, std::uint32_t seconds = kBucket,
                HistoryEncoding encoding = HistoryEncoding{})
      : storage(HistoryRing::storage_size(buckets), 0),
        ring(storage.data(), buckets, seconds, encoding) {}
};

// Every series of `config` attached to one block, as an embedder does.
struct Kept {
  std::vector<HistoryCode> storage;
  History h;
  Kept(const Config& c, std::size_t buckets) {
    history_series(c, h.series);
    const std::size_t each = HistoryRing::storage_size(buckets);
    storage.assign(h.series.size() * each, 0);
    for (std::size_t i = 0; i < h.series.size(); ++i) {
      h.series[i].ring = HistoryRing(storage.data() + i * each, buckets, kBucket,
                                     history_encoding(h.series[i].role, c.temperature_unit));
    }
  }
  HistoryRing& ring(std::size_t pin, Role role) { return *h.find(pin, role); }
};

HistoryViewSpec spec(std::size_t columns,
                     std::optional<std::pair<std::int16_t, std::int16_t>> band = std::nullopt) {
  HistoryViewSpec s;
  s.columns = columns;
  s.band = band;
  return s;
}

}  // namespace

TEST_CASE("encode_moisture: clamped, rounded to 0.1 %, non-finite is missing") {
  CHECK(encode_moisture(0.0) == 0);
  CHECK(encode_moisture(1.0) == 1000);
  CHECK(encode_moisture(-0.5) == 0);
  CHECK(encode_moisture(7.0) == 1000);
  CHECK(encode_moisture(0.5) == 500);
  CHECK(encode_moisture(0.5004) == 500);  // rounds down
  CHECK(encode_moisture(0.5006) == 501);  // rounds up
  CHECK(encode_moisture(std::numeric_limits<double>::quiet_NaN()) == kHistoryMissing);
  CHECK(encode_moisture(std::numeric_limits<double>::infinity()) == kHistoryMissing);
  CHECK(moisture_permille(0) == 0);
  CHECK(moisture_permille(500) == 500);
  CHECK(moisture_permille(1000) == 1000);
  CHECK(sizeof(HistoryCode) == 2);  // two bytes a bucket (D-081)
  CHECK(kHistoryMissing == 0xFFFF);
}

TEST_CASE("a ring attaches only to usable storage and starts empty") {
  std::vector<HistoryCode> s(HistoryRing::storage_size(4), 7);
  CHECK(HistoryRing(s.data(), 4, kBucket).attached());
  for (HistoryCode c : s) CHECK(c == kHistoryMissing);  // filled on attach
  CHECK_FALSE(HistoryRing(nullptr, 4, kBucket).attached());
  CHECK_FALSE(HistoryRing(s.data(), 0, kBucket).attached());
  CHECK_FALSE(HistoryRing(s.data(), 4, 0).attached());
  HistoryRing detached;
  detached.observe(kT0, 0.5);
  CHECK(detached.code_at(0) == kHistoryMissing);
  CHECK(detached.seed(kT0, kT0, kBucket, 0.5) == 0);
  CHECK(detached.completed_samples() == 0);
  Ring r(4);
  CHECK_FALSE(r.ring.present_bucket().has_value());
  CHECK(r.ring.code_at(0) == kHistoryMissing);
}

TEST_CASE("a bucket is the mean of its observations; completed buckets age by one") {
  Ring r(4);
  r.ring.observe(kT0 + 10, 0.2);
  r.ring.observe(kT0 + 70, 0.4);
  CHECK(r.ring.code_at(0) == encode_moisture(0.3));
  CHECK(r.ring.completed_samples() == 0);  // the present is in progress
  CHECK(r.ring.advance(kT0 + kBucket));    // a bucket completed
  CHECK_FALSE(r.ring.advance(kT0 + kBucket + 5));
  CHECK(r.ring.code_at(1) == encode_moisture(0.3));
  CHECK(r.ring.code_at(0) == kHistoryMissing);
  r.ring.observe(kT0 + kBucket + 20, 0.9);
  CHECK(r.ring.code_at(0) == encode_moisture(0.9));  // a new bucket starts a new mean
  CHECK(*r.ring.present_bucket() == kT0 / kBucket + 1);
}

TEST_CASE("gaps stay gaps, and a long silence clears the window") {
  Ring r(4);
  r.ring.observe(kT0, 0.5);
  r.ring.observe(kT0 + 3 * kBucket, 0.6);  // buckets 1 and 2 had no observation
  CHECK(r.ring.code_at(0) == encode_moisture(0.6));
  CHECK(r.ring.code_at(1) == kHistoryMissing);
  CHECK(r.ring.code_at(2) == kHistoryMissing);
  CHECK(r.ring.code_at(3) == encode_moisture(0.5));
  CHECK(r.ring.code_at(5) == kHistoryMissing);  // past the window
  CHECK(r.ring.completed_samples() == 1);
  // Slots are reused: a value written 5 buckets ago must not reappear in the same slot.
  r.ring.advance(kT0 + 5 * kBucket);
  CHECK(r.ring.code_at(0) == kHistoryMissing);
  CHECK(r.ring.code_at(2) == encode_moisture(0.6));
  CHECK(r.ring.code_at(4) == kHistoryMissing);  // bucket 1 (a gap), not bucket 0's 0.5
  r.ring.advance(kT0 + 50 * kBucket);
  for (std::size_t age = 0; age <= 4; ++age) CHECK(r.ring.code_at(age) == kHistoryMissing);
  CHECK(r.ring.completed_samples() == 0);
}

TEST_CASE("a clock that steps back rewrites nothing") {
  Ring r(4);
  r.ring.observe(kT0 + 2 * kBucket, 0.5);
  CHECK_FALSE(r.ring.advance(kT0));
  r.ring.observe(kT0, 0.9);  // an earlier bucket: ignored, the present keeps its mean
  CHECK(r.ring.code_at(0) == encode_moisture(0.5));
  CHECK(*r.ring.present_bucket() == kT0 / kBucket + 2);
}

TEST_CASE("seeding fills missing buckets only; live data wins") {
  Ring r(6);
  const Timestamp now = kT0 + 6 * kBucket + 60;  // present = bucket 6
  r.ring.observe(now - 2 * kBucket, 0.8);        // live: bucket 4
  r.ring.advance(now);
  // An hour (two buckets) per seed, as hourly statistics come.
  CHECK(r.ring.seed(now, kT0 + 4 * kBucket, 2 * kBucket, 0.1) == 1);  // bucket 4 is live: kept
  CHECK(r.ring.code_at(2) == encode_moisture(0.8));
  CHECK(r.ring.code_at(1) == encode_moisture(0.1));  // bucket 5 filled
  CHECK(r.ring.seed(now, kT0, 2 * kBucket, 0.3) == 2);
  CHECK(r.ring.code_at(6) == encode_moisture(0.3));
  CHECK(r.ring.code_at(5) == encode_moisture(0.3));
  // Out of the window (bucket -1) and in the future (bucket 7): nothing.
  CHECK(r.ring.seed(now, kT0 - kBucket, kBucket, 0.5) == 0);
  CHECK(r.ring.seed(now, kT0 + 7 * kBucket, kBucket, 0.5) == 0);
  // A second seed over filled buckets changes nothing.
  CHECK(r.ring.seed(now, kT0, 2 * kBucket, 0.9) == 0);
  CHECK(r.ring.code_at(6) == encode_moisture(0.3));
  // Seeding the present, then a live reading: the live one replaces the seed.
  CHECK(r.ring.seed(now, kT0 + 6 * kBucket, kBucket, 0.2) == 1);
  CHECK(r.ring.code_at(0) == encode_moisture(0.2));
  r.ring.observe(now + 10, 0.6);
  CHECK(r.ring.code_at(0) == encode_moisture(0.6));
  // A span shorter than a bucket fills the bucket it starts in; the first one wins.
  Ring s(4);
  const Timestamp n2 = kT0 + 4 * kBucket;
  CHECK(s.ring.seed(n2, kT0 + kBucket + 300, 300, 0.4) == 1);
  CHECK(s.ring.seed(n2, kT0 + kBucket + 600, 300, 0.9) == 0);
  CHECK(s.ring.code_at(3) == encode_moisture(0.4));
  // Non-finite values and zero spans fill nothing.
  CHECK(s.ring.seed(n2, kT0, kBucket, std::nan("")) == 0);
  CHECK(s.ring.seed(n2, kT0, 0, 0.5) == 0);
  // Seeding establishes the present on an empty ring.
  Ring e(4);
  CHECK(e.ring.seed(n2, kT0 + 2 * kBucket, kBucket, 0.5) == 1);
  CHECK(*e.ring.present_bucket() == n2 / kBucket);
  CHECK(e.ring.code_at(2) == encode_moisture(0.5));
}

TEST_CASE("observe_history: fresh moisture is observed as 1 - thirst; stale records nothing") {
  const Config config = flat_config();
  Readings readings = flat_all_ok();
  const std::size_t basil = pin_index(config, "plant_basil");
  REQUIRE(basil < config.pins.size());
  Kept k(config, 8);
  History& h = k.h;
  observe_history(config, readings, kFlatNow, h);
  // Basil reads 30 on a 0..55 calibration: moisture 30/55.
  CHECK(k.ring(basil, Role::Moisture).code_at(0) == encode_moisture(30.0 / 55.0));
  // Unavailable: nothing observed, the bucket stays a gap.
  readings.by_entity["sensor.example_basil_moisture"].state = ReadingState::Unavailable;
  observe_history(config, readings, kFlatNow + kBucket, h);
  CHECK(k.ring(basil, Role::Moisture).code_at(0) == kHistoryMissing);
  CHECK(k.ring(basil, Role::Moisture).code_at(1) == encode_moisture(30.0 / 55.0));
  // Too old: a number, but not confirmed for longer than stale_after. Nothing observed either
  // (PR 37 review: the Unavailable case above returns before the age is ever checked).
  Reading& r = readings.by_entity["sensor.example_basil_moisture"];
  r.state = ReadingState::Value;
  r.value = 50;
  const Timestamp later = kFlatNow + 2 * static_cast<Timestamp>(kBucket);
  r.last_updated = later - config.stale_after - 60;
  observe_history(config, readings, later, h);
  CHECK(k.ring(basil, Role::Moisture).code_at(0) == kHistoryMissing);
  // Positive control: the same number, just confirmed, is observed.
  r.last_updated = later;
  observe_history(config, readings, later, h);
  CHECK(k.ring(basil, Role::Moisture).code_at(0) == encode_moisture(50.0 / 55.0));
}

TEST_CASE("seed_history converts raw values with the pin's calibration") {
  Config config = flat_config();
  const std::size_t basil = pin_index(config, "plant_basil");
  config.pins[basil].calibration->dry = 2800;  // an inverted ADC range: wetter reads lower
  config.pins[basil].calibration->wet = 1200;
  config.pins[basil].calibration->happy_min.reset();
  config.pins[basil].calibration->happy_max.reset();
  Kept k(config, 8);
  History& h = k.h;
  const Timestamp now = kT0 + 8 * kBucket;
  CHECK(seed_history(config, basil, Role::Moisture, now, kT0 + 2 * kBucket, 2 * kBucket, 2000, h) ==
        2);
  CHECK(k.ring(basil, Role::Moisture).code_at(6) == encode_moisture(0.5));
  CHECK(k.ring(basil, Role::Moisture).code_at(5) == encode_moisture(0.5));
  // A series that does not exist, and a value that does not convert, fill nothing.
  const std::size_t air = pin_index(config, "air_living");
  CHECK(seed_history(config, air, Role::Co2, now, kT0, kBucket, 500, h) == 0);
  CHECK(seed_history(config, basil, Role::Temperature, now, kT0, kBucket, 20, h) == 0);
  CHECK(seed_history(config, basil, Role::Moisture, now, kT0, kBucket, std::nan(""), h) == 0);
}

TEST_CASE("history_view: fewer than two samples is not a sparkline") {
  Ring r(8);
  HistoryView v;
  history_view(r.ring, kT0, spec(16), v);
  CHECK_FALSE(v.available);
  r.ring.observe(kT0, 0.5);
  r.ring.advance(kT0 + kBucket);
  history_view(r.ring, kT0 + kBucket, spec(16), v);
  CHECK_FALSE(v.available);
  CHECK(v.columns.empty());
  CHECK(v.samples == 1);
  r.ring.observe(kT0 + kBucket, 0.6);
  history_view(r.ring, kT0 + kBucket + 60, spec(16), v);
  CHECK_FALSE(v.available);  // the second is in progress: not yet a completed sample
  // Once `now` has passed its bucket it is complete, whether or not the ring was advanced.
  history_view(r.ring, kT0 + 2 * kBucket, spec(16), v);
  CHECK(v.available);
  CHECK(v.samples == 2);
  // Far enough on, the older one has left the window (8 buckets).
  history_view(r.ring, kT0 + 9 * kBucket, spec(16), v);
  CHECK(v.samples == 1);
  CHECK_FALSE(v.available);
  history_view(r.ring, kT0 + 2 * kBucket, spec(0), v);
  CHECK_FALSE(v.available);
}

TEST_CASE("history_view: more columns than buckets take the bucket under their centre") {
  Ring r(4);
  // Completed buckets oldest first: 0.0, gap, 0.5, 1.0.
  r.ring.observe(kT0, 0.0);
  r.ring.observe(kT0 + 2 * kBucket, 0.5);
  r.ring.observe(kT0 + 3 * kBucket, 1.0);
  r.ring.advance(kT0 + 4 * kBucket);
  HistoryView v;
  history_view(r.ring, kT0 + 4 * kBucket, spec(8), v);
  REQUIRE(v.available);
  REQUIRE(v.columns.size() == 8);
  const std::vector<std::int16_t> want{0, 0, kSparkGap, kSparkGap, 5000, 5000, 10000, 10000};
  CHECK(v.columns == want);
  CHECK(v.samples == 3);
}

TEST_CASE("history_view: fewer columns than buckets average the buckets they cover") {
  Ring r(6);
  // Oldest first: 0.2, 0.4 | gap, gap | 0.6, gap.
  r.ring.observe(kT0, 0.2);
  r.ring.observe(kT0 + kBucket, 0.4);
  r.ring.observe(kT0 + 4 * kBucket, 0.6);
  r.ring.advance(kT0 + 6 * kBucket);
  HistoryView v;
  history_view(r.ring, kT0 + 6 * kBucket, spec(3), v);
  REQUIRE(v.available);
  const std::vector<std::int16_t> want{3000, kSparkGap, 6000};
  CHECK(v.columns == want);
}

TEST_CASE("moisture graphs auto-range: the samples, at least 20 %, padded; never the band") {
  Ring r(4);
  r.ring.observe(kT0, 0.40);
  r.ring.observe(kT0 + kBucket, 0.70);
  r.ring.advance(kT0 + 4 * kBucket);
  HistoryView v;
  // Samples 40..70 %: span 30 %, padded by 3 % each side (hundredths of a percent).
  history_view(r.ring, kT0 + 4 * kBucket, spec(4), v);
  CHECK(v.scale_min == 3700);
  CHECK(v.scale_max == 7300);
  CHECK_FALSE(v.band.has_value());
  // A happy band reaching below the samples does not pull the scale down: a plant inside its
  // band still shows its slope at full height. The band is passed through for the UI to clip.
  history_view(r.ring, kT0 + 4 * kBucket,
               spec(4, std::make_pair<std::int16_t, std::int16_t>(2000, 9000)), v);
  CHECK(v.scale_min == 3700);
  CHECK(v.scale_max == 7300);
  REQUIRE(v.band.has_value());
  CHECK(v.band->first == 2000);
  CHECK(v.band->second == 9000);
  // A flat line: widened to 20 % around its middle, then padded by 2 %.
  Ring f(4);
  f.ring.observe(kT0, 0.5);
  f.ring.observe(kT0 + kBucket, 0.5);
  f.ring.advance(kT0 + 2 * kBucket);
  history_view(f.ring, kT0 + 2 * kBucket, spec(4), v);
  CHECK(v.scale_min == 3800);
  CHECK(v.scale_max == 6200);
  // At the edges the range stays inside 0..100 %.
  Ring w(4);
  w.ring.observe(kT0, 1.0);
  w.ring.observe(kT0 + kBucket, 0.98);
  w.ring.advance(kT0 + 2 * kBucket);
  history_view(w.ring, kT0 + 2 * kBucket, spec(4), v);
  CHECK(v.scale_max == 10000);
  CHECK(v.scale_min >= 0);
  CHECK(v.scale_max - v.scale_min >= history_min_span(Role::Moisture, TemperatureUnit::Celsius));
}

TEST_CASE("the overlay carries the open plant's history, reduced to the UI's columns") {
  const Config config = flat_config();
  const Readings readings = flat_all_ok();
  const std::size_t basil = pin_index(config, "plant_basil");
  Kept kept(config, kDefaultHistoryBuckets);
  History& h = kept.h;
  const Timestamp start = kFlatNow - 10 * static_cast<Timestamp>(kBucket);
  for (int k = 0; k < 10; ++k)
    kept.ring(basil, Role::Moisture).observe(start + static_cast<Timestamp>(k) * kBucket, 0.1 * k);
  UiState ui{Layer::Soil, std::string("plant_basil")};
  ViewModel vm;
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&h, 592});
  REQUIRE(vm.overlay.has_value());
  const HistoryView& hv = vm.overlay_history[0];
  CHECK(hv.kept);
  CHECK(hv.role == Role::Moisture);
  CHECK_FALSE(vm.overlay_history[1].kept);  // a plant keeps one series
  CHECK(hv.available);
  CHECK(hv.columns.size() == 592);
  CHECK(hv.samples == 10);
  CHECK(hv.columns.front() == kSparkGap);  // a week ago: nothing
  CHECK(hv.columns.back() == 9000);        // the last completed bucket, hundredths of a percent
  // The band is the one the overlay's bar marks happy: 1 - comfort edges of the assessment.
  REQUIRE(hv.band.has_value());
  const auto row =
      std::find_if(vm.overlay->rows.begin(), vm.overlay->rows.end(),
                   [](const OverlayRow& r) { return r.assessment.role == Role::Moisture; });
  REQUIRE(row != vm.overlay->rows.end());
  REQUIRE(row->assessment.band.has_value());
  CHECK(hv.band->first == static_cast<std::int16_t>(
                              std::lround((1.0 - row->assessment.band->comfort_max) * 10000.0)));
  CHECK(hv.band->second == static_cast<std::int16_t>(
                               std::lround((1.0 - row->assessment.band->comfort_min) * 10000.0)));
  // No source, or a pin that keeps no series: no history.
  build_view_model(config, readings, kFlatNow, ui, vm);
  CHECK_FALSE(vm.overlay_history[0].available);
  CHECK_FALSE(vm.overlay_history[0].kept);
  UiState air{Layer::Soil, std::string("air_living")};
  build_view_model(config, readings, kFlatNow, air, vm, HistorySource{&h, 592});
  CHECK_FALSE(vm.overlay_history[0].kept);
  CHECK_FALSE(vm.overlay_history[0].available);
}

TEST_CASE("seeding refuses starts outside the window before any arithmetic on them") {
  // Reply text reaches seed() as a number: the extremes must neither overflow nor fill anything.
  Ring r(8);
  const Timestamp now = kT0 + 8 * kBucket;
  CHECK(r.ring.seed(now, std::numeric_limits<Timestamp>::max(), 3600, 0.5) == 0);
  CHECK(r.ring.seed(now, std::numeric_limits<Timestamp>::min(), 3600, 0.5) == 0);
  CHECK(r.ring.seed(now, std::numeric_limits<Timestamp>::max() - 10, 3600, 0.5) == 0);
  CHECK(r.ring.seed(now, now - 400 * static_cast<Timestamp>(kBucket), 3600, 0.5) == 0);
  CHECK(r.ring.seed(now, now + 2 * 3600, 3600, 0.5) == 0);
  // Positive control: the hour that ends at the window's oldest bucket still lands.
  CHECK(r.ring.seed(now, kT0 - kBucket, 3600, 0.5) == 1);
  CHECK(r.ring.code_at(8) == encode_moisture(0.5));
}

TEST_CASE("a clock stepped back by more than the window resets the ring, so it works again") {
  Ring r(4);
  r.ring.observe(kT0, 0.5);
  r.ring.observe(kT0 + 100 * kBucket, 0.6);  // a wrong clock, far ahead: the window is cleared
  // The clock is corrected. Without the reset the ring would ignore everything for 100 buckets.
  r.ring.observe(kT0 + kBucket, 0.7);
  CHECK(*r.ring.present_bucket() == kT0 / kBucket + 1);
  CHECK(r.ring.code_at(0) == encode_moisture(0.7));
  for (std::size_t age = 1; age <= 4; ++age) CHECK(r.ring.code_at(age) == kHistoryMissing);
  // A step back within the window is still ignored: nothing is rewritten.
  r.ring.observe(kT0 + 3 * kBucket, 0.2);
  r.ring.observe(kT0 + kBucket, 0.9);
  CHECK(*r.ring.present_bucket() == kT0 / kBucket + 3);
  CHECK(r.ring.code_at(0) == encode_moisture(0.2));
}

TEST_CASE("advance_history moves every ring on without observing anything") {
  const Config config = flat_config();
  const std::size_t basil = pin_index(config, "plant_basil");
  Kept k(config, 8);
  observe_history(config, flat_all_ok(), kFlatNow, k.h);
  advance_history(k.h, kFlatNow + 3 * static_cast<Timestamp>(kBucket));
  CHECK(k.ring(basil, Role::Moisture).code_at(0) == kHistoryMissing);
  CHECK(k.ring(basil, Role::Moisture).code_at(1) == kHistoryMissing);
  CHECK(k.ring(basil, Role::Moisture).code_at(3) == encode_moisture(30.0 / 55.0));
}

TEST_CASE("a span shorter than a bucket fills the bucket containing its start, never the next") {
  // Four 1800 s buckets at now = 7200 (present = bucket 4). [1500, 2100) holds the start of
  // bucket 1 (1800), but a 10-minute value describes the bucket it starts in: bucket 0.
  std::vector<HistoryCode> st(HistoryRing::storage_size(4));
  HistoryRing r(st.data(), 4, 1800);
  CHECK(r.seed(7200, 1500, 600, 0.5) == 1);
  CHECK(r.code_at(4) == encode_moisture(0.5));  // bucket 0
  CHECK(r.code_at(3) == kHistoryMissing);       // bucket 1
  // A span of exactly one bucket, aligned, still fills just that bucket (positive control).
  CHECK(r.seed(7200, 3600, 1800, 0.2) == 1);
  CHECK(r.code_at(2) == encode_moisture(0.2));
  CHECK(r.code_at(3) == kHistoryMissing);
}

// ---- climate series (D-081, round 2) ---------------------------------------------------------

TEST_CASE("each quantity has a fixed range, in steps finer than its sensors report") {
  const HistoryEncoding c = history_encoding(Role::Temperature, TemperatureUnit::Celsius);
  CHECK(c.encode(-40.0) == 0);
  CHECK(c.encode(85.0) == 12500);
  CHECK(c.encode(21.0) == 6100);
  CHECK(c.encode(21.37) == 6137);  // 0.01 °C
  CHECK(c.encode(-60.0) == 0);     // clamped
  CHECK(c.encode(120.0) == 12500);
  CHECK(c.decode(6137) == doctest::Approx(21.37));
  const HistoryEncoding f = history_encoding(Role::Temperature, TemperatureUnit::Fahrenheit);
  CHECK(f.encode(-40.0) == 0);
  CHECK(f.encode(185.0) == 22500);
  CHECK(f.decode(10980) == doctest::Approx(69.8));
  const HistoryEncoding h = history_encoding(Role::Humidity, TemperatureUnit::Celsius);
  CHECK(h.encode(0.0) == 0);
  CHECK(h.encode(100.0) == 1000);
  CHECK(h.encode(52.3) == 523);
  CHECK(h.encode(std::nan("")) == kHistoryMissing);
  CHECK(history_encoding(Role::Moisture, TemperatureUnit::Celsius).encode(0.5) == 500);
  // No code reaches the missing marker.
  CHECK(f.max_code < kHistoryMissing);
}

TEST_CASE("series: plants first, then climate pins' temperature and humidity, in pin order") {
  const Config config = flat_config();
  std::vector<HistorySeries> s;
  history_series(config, s);
  std::size_t moisture = 0;
  for (const Pin& p : config.pins) moisture += primary_role(p.kind) == Role::Moisture ? 1U : 0U;
  REQUIRE(s.size() == moisture + 12);  // the example's 12 climate series
  for (std::size_t i = 0; i < s.size(); ++i) {
    CHECK_FALSE(s[i].ring.attached());
    CHECK((i < moisture) == (s[i].role == Role::Moisture));
  }
  const std::size_t living = pin_index(config, "clim_living");
  const std::size_t kitchen = pin_index(config, "clim_kitchen");
  const std::size_t bathroom = pin_index(config, "hum_bathroom");
  CHECK(s[moisture].pin == living);
  CHECK(s[moisture].role == Role::Temperature);
  CHECK(s[moisture + 1].pin == living);
  CHECK(s[moisture + 1].role == Role::Humidity);
  CHECK(s[moisture + 2].pin == kitchen);  // temperature only
  CHECK(s[moisture + 3].role == Role::Temperature);
  // A humidity pin that binds temperature too: temperature first, whatever the binding order.
  std::array<Role, 2> roles{};
  REQUIRE(history_roles(config.pins[bathroom], roles) == 2);
  CHECK(roles[0] == Role::Temperature);
  CHECK(roles[1] == Role::Humidity);
  CHECK(history_roles(config.pins[pin_index(config, "air_living")], roles) == 0);
}

TEST_CASE("climate series observe and seed their readings as given") {
  const Config config = flat_config();
  const Readings readings = flat_all_ok();
  const std::size_t living = pin_index(config, "clim_living");
  Kept k(config, 8);
  observe_history(config, readings, kFlatNow, k.h);
  const double t = readings.find("sensor.example_living_temperature")->value;
  const double rh = readings.find("sensor.example_living_humidity")->value;
  const HistoryEncoding ct = history_encoding(Role::Temperature, TemperatureUnit::Celsius);
  const HistoryEncoding ch = history_encoding(Role::Humidity, TemperatureUnit::Celsius);
  CHECK(k.ring(living, Role::Temperature).code_at(0) == ct.encode(t));
  CHECK(k.ring(living, Role::Humidity).code_at(0) == ch.encode(rh));
  const Timestamp now = kFlatNow + 4 * static_cast<Timestamp>(kBucket);
  CHECK(seed_history(config, living, Role::Temperature, now, kFlatNow + kBucket, 3600, 19.5, k.h) ==
        2);
  CHECK(k.ring(living, Role::Temperature).code_at(3) == ct.encode(19.5));
}

TEST_CASE("climate graphs: tenths of the unit, auto-ranged with a minimum span, band clipped") {
  Ring r(4, kBucket, history_encoding(Role::Temperature, TemperatureUnit::Celsius));
  r.ring.observe(kT0, 21.0);
  r.ring.observe(kT0 + kBucket, 21.5);
  HistoryView v;
  HistoryViewSpec sp = spec(4, std::make_pair<std::int16_t, std::int16_t>(2000, 2400));
  sp.role = Role::Temperature;
  history_view(r.ring, kT0 + 2 * kBucket, sp, v);
  REQUIRE(v.available);
  CHECK(v.kept);
  CHECK(v.role == Role::Temperature);
  CHECK(v.columns[2] == 2100);
  CHECK(v.columns[3] == 2150);
  // 21.0..21.5 is widened to 4 degrees around its middle (19.25..23.25), then padded by 0.4.
  CHECK(v.scale_min == 1885);
  CHECK(v.scale_max == 2365);
  // The comfort band is not pulled into the scale; the UI shades what falls inside.
  REQUIRE(v.band.has_value());
  CHECK(v.band->second == 2400);
  CHECK(v.low == 2100);
  CHECK(v.high == 2150);
  CHECK(v.low_column == 2);
  CHECK(v.high_column == 3);
  CHECK(v.latest == 2150);
  CHECK(v.latest_column == 3);
  // Humidity: at least 20 %.
  Ring h(4, kBucket, history_encoding(Role::Humidity, TemperatureUnit::Celsius));
  h.ring.observe(kT0, 50.0);
  h.ring.observe(kT0 + kBucket, 52.0);
  HistoryViewSpec hs = spec(4);
  hs.role = Role::Humidity;
  history_view(h.ring, kT0 + 2 * kBucket, hs, v);
  CHECK(v.scale_max - v.scale_min == 2400);  // 20 % widened, padded by 2 % each side
  CHECK(history_min_span(Role::Temperature, TemperatureUnit::Fahrenheit) == 720);
  CHECK(history_min_span(Role::Moisture, TemperatureUnit::Celsius) == 2000);
}

TEST_CASE("graphs mark the window's extremes and its newest sample") {
  Ring r(6);
  r.ring.observe(kT0, 0.5);
  r.ring.observe(kT0 + kBucket, 0.2);      // low
  r.ring.observe(kT0 + 2 * kBucket, 0.9);  // high
  r.ring.observe(kT0 + 4 * kBucket, 0.6);  // newest; bucket 5 is a gap
  HistoryView v;
  history_view(r.ring, kT0 + 6 * kBucket, spec(12), v);
  REQUIRE(v.available);
  CHECK(v.low == 2000);
  CHECK(v.high == 9000);
  CHECK(v.low_column == 2);  // bucket 1 under columns 2 and 3: the first
  CHECK(v.high_column == 4);
  CHECK(v.latest == 6000);
  CHECK(v.latest_column == 8);
  CHECK(v.columns[10] == kSparkGap);
}

TEST_CASE("day ticks fall on local midnights, with the weekday each starts") {
  Ring r(48);  // one day
  r.ring.observe(kFlatNow - 3600, 0.5);
  r.ring.observe(kFlatNow - 7200, 0.5);
  HistoryView v;
  // kFlatNow is Thursday 2026-01-15 09:00 UTC: the window starts at 09:00 on Wednesday, and
  // midnight is 15 hours (30 buckets) in.
  history_view(r.ring, kFlatNow, spec(48), v);
  REQUIRE(v.day_ticks == 1);
  CHECK(v.day_tick_columns[0] == 30);
  CHECK(v.day_tick_weekdays[0] == 3);  // Thursday
  // Ten hours ahead of UTC: local midnight is 14:00 UTC on Wednesday, 5 hours in.
  HistoryViewSpec sp = spec(96);
  sp.utc_offset_seconds = 10 * 3600;
  history_view(r.ring, kFlatNow, sp, v);
  REQUIRE(v.day_ticks == 1);
  CHECK(v.day_tick_columns[0] == 20);
  CHECK(v.day_tick_weekdays[0] == 3);
  // A week holds seven midnights.
  Ring w(kDefaultHistoryBuckets);
  w.ring.observe(kFlatNow - 3600, 0.5);
  w.ring.observe(kFlatNow - 7200, 0.5);
  history_view(w.ring, kFlatNow, spec(580), v);
  CHECK(v.day_ticks == 7);
}

TEST_CASE("a climate overlay's first graph follows the active layer; the second is the other") {
  const Config config = flat_config();
  const Readings readings = flat_all_ok();
  Kept k(config, kDefaultHistoryBuckets);
  observe_history(config, readings, kFlatNow - 3600, k.h);
  observe_history(config, readings, kFlatNow - 1800, k.h);
  ViewModel vm;
  UiState ui{Layer::Humidity, std::string("clim_living")};
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  CHECK(vm.overlay_history[0].role == Role::Humidity);
  CHECK(vm.overlay_history[1].role == Role::Temperature);
  CHECK(vm.overlay_history[0].available);
  CHECK(vm.overlay_history[1].available);
  ui.active_layer = Layer::Temperature;
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  CHECK(vm.overlay_history[0].role == Role::Temperature);
  CHECK(vm.overlay_history[1].role == Role::Humidity);
  // On a layer the pin does not feed, its primary role leads.
  ui.active_layer = Layer::Soil;
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  CHECK(vm.overlay_history[0].role == Role::Temperature);
  // Temperature only: no second graph.
  ui.selected_pin = std::string("clim_kitchen");
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  CHECK(vm.overlay_history[0].kept);
  CHECK_FALSE(vm.overlay_history[1].kept);
  // An outdoor pin's graph has no comfort band; an indoor one has the layer's.
  ui = UiState{Layer::Temperature, std::string("clim_balcony")};
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  CHECK_FALSE(vm.overlay_history[0].band.has_value());
  ui.selected_pin = std::string("clim_living");
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&k.h, 580});
  REQUIRE(vm.overlay_history[0].band.has_value());
  const Band& b = config.layer(Layer::Temperature).band;
  CHECK(vm.overlay_history[0].band->first ==
        static_cast<std::int16_t>(std::lround(b.comfort_min * 100)));
  CHECK(vm.overlay_history[0].band->second ==
        static_cast<std::int16_t>(std::lround(b.comfort_max * 100)));
}

TEST_CASE("day ticks follow the window the columns read, also when now is before the present") {
  // PR 37 review: with `now` two buckets before the ring's present the columns read the window
  // ending at the present, and the ticks must come from that same window.
  Ring r(48);
  r.ring.observe(kFlatNow - 3600, 0.5);
  r.ring.observe(kFlatNow - 7200, 0.5);
  r.ring.advance(kFlatNow + 2 * kBucket);  // the present is two buckets after kFlatNow
  HistoryView v;
  history_view(r.ring, kFlatNow, spec(48), v);
  // The window ends at kFlatNow + 1 h: it starts at 10:00 UTC Wednesday, so midnight is 14 hours
  // (28 buckets) in.
  REQUIRE(v.day_ticks == 1);
  CHECK(v.day_tick_columns[0] == 28);
}

TEST_CASE("column-to-bucket mapping holds at the largest ring and plot") {
  // PR 37 review: on a 32-bit size_t, (2c + 1) * window wrapped for a 65,535-bucket ring drawn
  // into 65,535 columns. The products are 64-bit now, and columns are clamped to the int16 range
  // the view's column indices use (kHistoryMaxColumns), so that case cannot arise.
  const std::size_t n = 65535;
  std::vector<HistoryCode> st(HistoryRing::storage_size(n));
  HistoryRing ring(st.data(), n, 1);
  const Timestamp t0 = 1'000'000'000;
  ring.observe(t0, 0.25);                                  // the oldest bucket in the window
  ring.observe(t0 + 32768, 0.5);                           // the middle
  ring.observe(t0 + static_cast<Timestamp>(n) - 1, 0.75);  // the newest
  HistoryView v;
  history_view(ring, t0 + static_cast<Timestamp>(n), spec(n), v);
  REQUIRE(v.available);
  REQUIRE(v.columns.size() == kHistoryMaxColumns);
  CHECK(v.columns.front() == 2500);
  CHECK(v.columns[16384] == 5000);  // buckets 32768..32769 (about), the middle one present
  CHECK(v.columns.back() == 7500);
  CHECK(v.latest_column == static_cast<std::int16_t>(kHistoryMaxColumns - 1));
  // Fewer columns: the mean branch.
  history_view(ring, t0 + static_cast<Timestamp>(n), spec(3), v);
  CHECK(v.columns[0] == 2500);
  CHECK(v.columns[1] == 5000);
  CHECK(v.columns[2] == 7500);
}
