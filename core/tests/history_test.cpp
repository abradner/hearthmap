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
  explicit Ring(std::size_t buckets, std::uint32_t seconds = kBucket)
      : storage(HistoryRing::storage_size(buckets), 0), ring(storage.data(), buckets, seconds) {}
};

}  // namespace

TEST_CASE("encode_moisture: clamped, rounded to 1/250, non-finite is missing") {
  CHECK(encode_moisture(0.0) == 0);
  CHECK(encode_moisture(1.0) == kHistoryFull);
  CHECK(encode_moisture(-0.5) == 0);
  CHECK(encode_moisture(7.0) == kHistoryFull);
  CHECK(encode_moisture(0.5) == 125);
  CHECK(encode_moisture(0.501) == 125);  // 125.25 rounds down
  CHECK(encode_moisture(0.503) == 126);  // 125.75 rounds up
  CHECK(encode_moisture(std::numeric_limits<double>::quiet_NaN()) == kHistoryMissing);
  CHECK(encode_moisture(std::numeric_limits<double>::infinity()) == kHistoryMissing);
  CHECK(moisture_permille(0) == 0);
  CHECK(moisture_permille(125) == 500);
  CHECK(moisture_permille(kHistoryFull) == 1000);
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
  History h;
  h.rings.resize(config.pins.size());
  std::vector<std::vector<HistoryCode>> storage(config.pins.size());
  std::size_t kept = 0;
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    if (!keeps_history(config.pins[i])) continue;
    ++kept;
    storage[i].resize(HistoryRing::storage_size(8));
    h.rings[i] = HistoryRing(storage[i].data(), 8, kBucket);
  }
  CHECK(kept >= 2);                            // the example's plants and its soil probe
  CHECK_FALSE(keeps_history(config.pins[0]));  // a climate pin (positive control: not all pins)
  observe_history(config, readings, kFlatNow, h);
  // Basil reads 30 on a 0..55 calibration: moisture 30/55.
  CHECK(h.rings[basil].code_at(0) == encode_moisture(30.0 / 55.0));
  // Unavailable: nothing observed, the bucket stays a gap.
  readings.by_entity["sensor.example_basil_moisture"].state = ReadingState::Unavailable;
  observe_history(config, readings, kFlatNow + kBucket, h);
  CHECK(h.rings[basil].code_at(0) == kHistoryMissing);
  CHECK(h.rings[basil].code_at(1) == encode_moisture(30.0 / 55.0));
}

TEST_CASE("seed_history converts raw values with the pin's calibration") {
  Config config = flat_config();
  const std::size_t basil = pin_index(config, "plant_basil");
  config.pins[basil].calibration->dry = 2800;  // an inverted ADC range: wetter reads lower
  config.pins[basil].calibration->wet = 1200;
  config.pins[basil].calibration->happy_min.reset();
  config.pins[basil].calibration->happy_max.reset();
  History h;
  h.rings.resize(config.pins.size());
  std::vector<HistoryCode> storage(HistoryRing::storage_size(8));
  h.rings[basil] = HistoryRing(storage.data(), 8, kBucket);
  const Timestamp now = kT0 + 8 * kBucket;
  CHECK(seed_history(config, basil, now, kT0 + 2 * kBucket, 2 * kBucket, 2000, h) == 2);
  CHECK(h.rings[basil].code_at(6) == encode_moisture(0.5));
  CHECK(h.rings[basil].code_at(5) == encode_moisture(0.5));
  // A pin with no ring, and a value that does not convert, fill nothing.
  CHECK(seed_history(config, 0, now, kT0, kBucket, 50, h) == 0);
  CHECK(seed_history(config, basil, now, kT0, kBucket, std::nan(""), h) == 0);
}

TEST_CASE("history_view: fewer than two samples is not a sparkline") {
  Ring r(8);
  HistoryView v;
  history_view(r.ring, kT0, 16, std::nullopt, v);
  CHECK_FALSE(v.available);
  r.ring.observe(kT0, 0.5);
  r.ring.advance(kT0 + kBucket);
  history_view(r.ring, kT0 + kBucket, 16, std::nullopt, v);
  CHECK_FALSE(v.available);
  CHECK(v.columns.empty());
  CHECK(v.samples == 1);
  r.ring.observe(kT0 + kBucket, 0.6);
  history_view(r.ring, kT0 + kBucket + 60, 16, std::nullopt, v);
  CHECK_FALSE(v.available);  // the second is in progress: not yet a completed sample
  // Once `now` has passed its bucket it is complete, whether or not the ring was advanced.
  history_view(r.ring, kT0 + 2 * kBucket, 16, std::nullopt, v);
  CHECK(v.available);
  CHECK(v.samples == 2);
  // Far enough on, the older one has left the window (8 buckets).
  history_view(r.ring, kT0 + 9 * kBucket, 16, std::nullopt, v);
  CHECK(v.samples == 1);
  CHECK_FALSE(v.available);
  history_view(r.ring, kT0 + 2 * kBucket, 0, std::nullopt, v);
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
  history_view(r.ring, kT0 + 4 * kBucket, 8, std::nullopt, v);
  REQUIRE(v.available);
  REQUIRE(v.columns.size() == 8);
  const std::vector<std::int16_t> want{0, 0, kSparkGap, kSparkGap, 500, 500, 1000, 1000};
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
  history_view(r.ring, kT0 + 6 * kBucket, 3, std::nullopt, v);
  REQUIRE(v.available);
  const std::vector<std::int16_t> want{300, kSparkGap, 600};
  CHECK(v.columns == want);
}

TEST_CASE("history_view: the scale holds the samples and the band, padded, at least 10 %") {
  Ring r(4);
  r.ring.observe(kT0, 0.40);
  r.ring.observe(kT0 + kBucket, 0.60);
  r.ring.advance(kT0 + 4 * kBucket);
  HistoryView v;
  // Samples 400..600: span 200, padded by 20 each side.
  history_view(r.ring, kT0 + 4 * kBucket, 4, std::nullopt, v);
  CHECK(v.scale_min == 380);
  CHECK(v.scale_max == 620);
  CHECK_FALSE(v.band.has_value());
  // A band below the samples widens the range: 300..600, span 300, pad 30.
  history_view(r.ring, kT0 + 4 * kBucket, 4, std::make_pair<std::int16_t, std::int16_t>(300, 450),
               v);
  CHECK(v.scale_min == 270);
  CHECK(v.scale_max == 630);
  REQUIRE(v.band.has_value());
  CHECK(v.band->first == 300);
  CHECK(v.band->second == 450);
  // A flat line: widened to 100 around its middle, then padded by 10.
  Ring f(4);
  f.ring.observe(kT0, 0.5);
  f.ring.observe(kT0 + kBucket, 0.5);
  f.ring.advance(kT0 + 2 * kBucket);
  history_view(f.ring, kT0 + 2 * kBucket, 4, std::nullopt, v);
  CHECK(v.scale_min == 440);
  CHECK(v.scale_max == 560);
  // At the edges the range stays inside 0..1000.
  Ring w(4);
  w.ring.observe(kT0, 1.0);
  w.ring.observe(kT0 + kBucket, 0.98);
  w.ring.advance(kT0 + 2 * kBucket);
  history_view(w.ring, kT0 + 2 * kBucket, 4, std::nullopt, v);
  CHECK(v.scale_max == 1000);
  CHECK(v.scale_min >= 0);
  CHECK(v.scale_max - v.scale_min >= kHistoryMinSpan);
}

TEST_CASE("the overlay carries the open plant's history, reduced to the UI's columns") {
  const Config config = flat_config();
  const Readings readings = flat_all_ok();
  const std::size_t basil = pin_index(config, "plant_basil");
  History h;
  h.rings.resize(config.pins.size());
  std::vector<HistoryCode> storage(HistoryRing::storage_size(kDefaultHistoryBuckets));
  h.rings[basil] = HistoryRing(storage.data(), kDefaultHistoryBuckets, kBucket);
  const Timestamp start = kFlatNow - 10 * static_cast<Timestamp>(kBucket);
  for (int k = 0; k < 10; ++k)
    h.rings[basil].observe(start + static_cast<Timestamp>(k) * kBucket, 0.1 * k);
  UiState ui{Layer::Soil, std::string("plant_basil")};
  ViewModel vm;
  build_view_model(config, readings, kFlatNow, ui, vm, HistorySource{&h, 592});
  REQUIRE(vm.overlay.has_value());
  const HistoryView& hv = vm.overlay_history;
  CHECK(hv.available);
  CHECK(hv.columns.size() == 592);
  CHECK(hv.samples == 10);
  CHECK(hv.columns.front() == kSparkGap);  // a week ago: nothing
  CHECK(hv.columns.back() == 900);         // the last completed bucket
  // The band is the one the overlay's bar marks happy: 1 - comfort edges of the assessment.
  REQUIRE(hv.band.has_value());
  const auto row =
      std::find_if(vm.overlay->rows.begin(), vm.overlay->rows.end(),
                   [](const OverlayRow& r) { return r.assessment.role == Role::Moisture; });
  REQUIRE(row != vm.overlay->rows.end());
  REQUIRE(row->assessment.band.has_value());
  CHECK(hv.band->first ==
        static_cast<std::int16_t>(std::lround((1.0 - row->assessment.band->comfort_max) * 1000.0)));
  CHECK(hv.band->second ==
        static_cast<std::int16_t>(std::lround((1.0 - row->assessment.band->comfort_min) * 1000.0)));
  // No source, or a pin with no ring: no history.
  build_view_model(config, readings, kFlatNow, ui, vm);
  CHECK_FALSE(vm.overlay_history.available);
  UiState climate{Layer::Soil, config.pins[0].id};
  build_view_model(config, readings, kFlatNow, climate, vm, HistorySource{&h, 592});
  CHECK_FALSE(vm.overlay_history.available);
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
  History h;
  h.rings.resize(config.pins.size());
  std::vector<HistoryCode> storage(HistoryRing::storage_size(8));
  h.rings[basil] = HistoryRing(storage.data(), 8, kBucket);
  observe_history(config, flat_all_ok(), kFlatNow, h);
  advance_history(h, kFlatNow + 3 * static_cast<Timestamp>(kBucket));
  CHECK(h.rings[basil].code_at(0) == kHistoryMissing);
  CHECK(h.rings[basil].code_at(1) == kHistoryMissing);
  CHECK(h.rings[basil].code_at(3) == encode_moisture(30.0 / 55.0));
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
