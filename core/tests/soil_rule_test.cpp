// soil_rule.h and mornings.h: the "really dry?" pilot rule (docs/decisions.md D-086).
//
// Fixtures are shaped like the study's cases, invented here: a pot in sun that dips every
// afternoon and recovers overnight (stays "ok"), a real dry-down (flagged the next morning), and
// a watering (clears at once). Fractions are of the calibrated span; the pot is calibrated 0..100
// unless a test says otherwise, so a fraction of 0.01 is one sensor point. The soil layer's
// default band warns below 30 % moisture (thirst above 0.7) and is dangerous below 10 %.
#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "flat_fixture.h"
#include "hearthmap/mornings.h"
#include "hearthmap/soil_rule.h"
#include "hearthmap/view_model.h"

using namespace hearthmap;
using namespace hearthmap::test;

namespace {

constexpr std::uint32_t kBucket = kDefaultHistoryBucketSeconds;
constexpr Timestamp kHour = 3600;
/// 2026-01-15T00:00:00Z: local midnight of "day 0" at offset 0. Day d starts kDay + d * 86400.
constexpr Timestamp kDay = 1768435200;
constexpr Timestamp at(int day, double hour) {
  return kDay + static_cast<Timestamp>(day) * 86400 + static_cast<Timestamp>(hour * 3600);
}

using Model = std::function<std::optional<double>(Timestamp)>;

// One pot's moisture ring, filled from a model once per bucket (at each bucket's start, as a
// steady reading observed once a minute would leave it), then the bucket in progress from the
// model at `now`, as the panel's live observation does.
struct Pot {
  std::vector<HistoryCode> storage;
  HistoryRing ring;
  Pot()
      : storage(HistoryRing::storage_size(kDefaultHistoryBuckets)),
        ring(storage.data(), kDefaultHistoryBuckets, kBucket) {}
  void fill(Timestamp from, Timestamp now, const Model& f) {
    const Timestamp present = now - now % kBucket;
    for (Timestamp t = from - from % kBucket; t < present; t += kBucket) {
      if (const std::optional<double> v = f(t)) {
        ring.observe(t, *v);
      } else {
        ring.advance(t);
      }
    }
    if (const std::optional<double> v = f(now)) {
      ring.observe(now, *v);
    } else {
      ring.advance(now);
    }
  }
};

double local_hour(Timestamp t, std::int32_t offset = 0) {
  const Timestamp s = ((t + offset) % 86400 + 86400) % 86400;
  return static_cast<double>(s) / 3600.0;
}
double days_since(Timestamp t, Timestamp from) {
  return static_cast<double>(t - from) / 86400.0;
}

// The afternoon dip of a probe in sun: nothing from 18:00 to 10:00, a sine bump between, at its
// deepest at 14:00.
double dip(Timestamp t, double amplitude) {
  const double h = local_hour(t);
  if (h < 10.0 || h >= 18.0) return 0.0;
  return amplitude * std::sin(3.14159265358979 * (h - 10.0) / 8.0);
}

// A pot that is fine: 45 % every night, down to 20 % at 14:00 in the sun.
std::optional<double> hot_afternoons(Timestamp t) {
  return 0.45 - dip(t, 0.25);
}

// A real dry-down: the overnight level falls 7 points a day from 48 % (day 0's night), with an
// afternoon dip of 15 points on top. Nights: 48, 41, 34, 27 %.
std::optional<double> drying(Timestamp t) {
  return 0.48 - 0.07 * days_since(t, at(0, 0)) - dip(t, 0.15);
}

SoilRuleResult judge(const Pot& pot, Timestamp now, std::optional<double> live, double span = 100.0,
                     std::int32_t offset = 0) {
  return plateau_rule(pot.ring, live, morning_windows_fixed(now, offset), now, span);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// mornings.h
// ---------------------------------------------------------------------------------------------

TEST_CASE("morning windows: the two latest ended nights, newest first, and today's midnight") {
  // 15:00 UTC on day 2, offset 0: today's window (day 2) has ended.
  MorningWindows m = morning_windows_fixed(at(2, 15), 0);
  REQUIRE(m.count == 2);
  CHECK(m.windows[0].start == at(2, 3));
  CHECK(m.windows[0].end == at(2, 6.5));
  CHECK(m.windows[1].start == at(1, 3));
  CHECK(m.windows[1].end == at(1, 6.5));
  CHECK(m.day_start == at(2, 0));
  // 05:00: today's window has not ended, so the newest is yesterday's.
  m = morning_windows_fixed(at(2, 5), 0);
  CHECK(m.windows[0].start == at(1, 3));
  CHECK(m.windows[1].start == at(0, 3));
  CHECK(m.day_start == at(2, 0));
  // Exactly 06:30: the window has ended (P is valid from its end).
  CHECK(morning_windows_fixed(at(2, 6.5), 0).windows[0].start == at(2, 3));
  CHECK(morning_windows_fixed(at(2, 6.5) - 1, 0).windows[0].start == at(1, 3));
}

TEST_CASE("morning windows: a fixed offset moves them to local time, the local day included") {
  // UTC+10: local 03:00 is 17:00 UTC the day before. At 22:00 UTC on day 1 it is 08:00 on day 2.
  const MorningWindows m = morning_windows_fixed(at(1, 22), 10 * 3600);
  REQUIRE(m.count == 2);
  CHECK(m.windows[0].start == at(1, 17));
  CHECK(m.windows[0].end == at(1, 20.5));
  CHECK(m.day_start == at(1, 14));
  // UTC-5: local 03:00 is 08:00 UTC.
  const MorningWindows w = morning_windows_fixed(at(2, 12), -5 * 3600);
  CHECK(w.windows[0].start == at(2, 8));
  CHECK(w.day_start == at(2, 5));
}

TEST_CASE("morning windows: each night uses the offset in force that night (daylight saving)") {
  // A fictional zone: UTC+3 in summer, UTC+2 in winter. Summer ends at 02:00 UTC on day 5 (05:00
  // summer time, inside the 03:00-06:30 window, clocks back to 04:00); it begins again at 00:00
  // UTC on day 9 (02:00 winter time, before the window, clocks forward to 03:00).
  const Timestamp autumn = at(5, 2);
  const Timestamp spring = at(9, 0);
  auto zone = [&](Timestamp t) -> std::int32_t {
    return (t < autumn || t >= spring) ? 3 * 3600 : 2 * 3600;
  };
  // Day 4 (summer): 03:00 +3 = 00:00 UTC; 06:30 +3 = 03:30 UTC.
  MorningWindows m = morning_windows(at(4, 12), zone);
  CHECK(m.windows[0].start == at(4, 0));
  CHECK(m.windows[0].end == at(4, 3.5));
  // Day 5: the change falls inside the window. 03:00 is still summer time (00:00 UTC), 06:30 is
  // winter time (04:30 UTC): an hour longer than the others, every bucket of the night in it.
  m = morning_windows(at(5, 12), zone);
  CHECK(m.windows[0].start == at(5, 0));
  CHECK(m.windows[0].end == at(5, 4.5));
  // ...and the night before keeps its own (summer) offset, not today's.
  CHECK(m.windows[1].start == at(4, 0));
  CHECK(m.windows[1].end == at(4, 3.5));
  // Day 6 (winter): 03:00 +2 = 01:00 UTC.
  m = morning_windows(at(6, 12), zone);
  CHECK(m.windows[0].start == at(6, 1));
  CHECK(m.windows[0].end == at(6, 4.5));
  // Day 9: summer time from 00:00 UTC (02:00 winter -> 03:00 summer), so the window is summer
  // time: 03:00 +3 = 00:00 UTC. Local midnight that day was still winter time (22:00 UTC).
  m = morning_windows(at(9, 12), zone);
  CHECK(m.windows[0].start == at(9, 0));
  CHECK(m.windows[0].end == at(9, 3.5));
  CHECK(m.windows[1].start == at(8, 1));  // the night before: winter
  CHECK(m.day_start == at(8, 22));
}

TEST_CASE("morning windows: a 03:00 skipped by a change resolves to the instant of the jump") {
  // A fictional zone: UTC+2, then UTC+3 from 01:00 UTC on day 4 (03:00 local jumps to 04:00),
  // so day 4's 03:00 does not exist. Its window starts at the jump, 01:00 UTC (04:00 local),
  // never at 00:00 UTC (02:00 local, an hour before the window).
  const Timestamp jump = at(4, 1);
  auto zone = [&](Timestamp t) -> std::int32_t { return t < jump ? 2 * 3600 : 3 * 3600; };
  MorningWindows m = morning_windows(at(4, 12), zone);
  REQUIRE(m.count == 2);
  CHECK(m.windows[0].start == jump);
  CHECK(m.windows[0].end == at(4, 3.5));  // 06:30 at +3
  CHECK(m.windows[1].start == at(3, 1));  // the night before, at +2
  // Every skipped local time resolves to the jump: 03:30 too.
  CHECK(mornings_detail::local_to_utc((kDay + 4 * 86400) + 3 * 3600 + 1800, at(4, 12), zone) ==
        jump);
  // Asked from before the change (now at +2), the same.
  CHECK(mornings_detail::local_to_utc((kDay + 4 * 86400) + 3 * 3600, at(3, 23), zone) == jump);
  // A time either side of the gap is exact.
  CHECK(mornings_detail::local_to_utc((kDay + 4 * 86400) + 2 * 3600 + 1800, at(4, 12), zone) ==
        at(4, 0.5));
  CHECK(mornings_detail::local_to_utc((kDay + 4 * 86400) + 4 * 3600, at(4, 12), zone) == jump);
}

// ---------------------------------------------------------------------------------------------
// The rule's branches
// ---------------------------------------------------------------------------------------------

TEST_CASE("a hot afternoon dip that recovers overnight stays ok: E is last night's plateau") {
  Pot pot;
  const Timestamp now = at(3, 15);
  pot.fill(at(0, 0), now, hot_afternoons);
  const double live = *hot_afternoons(now);
  REQUIRE(live < 0.30);  // the live reading alone would warn
  const SoilRuleResult r = judge(pot, now, live);
  REQUIRE(r.plateau);
  CHECK(*r.plateau == doctest::Approx(0.45));
  CHECK(r.plateau_from == at(3, 6.5));
  CHECK(r.from_plateau);
  CHECK(*r.effective == doctest::Approx(0.45));
  CHECK(*r.live == doctest::Approx(live));
  CHECK_FALSE(r.watered_today);
}

TEST_CASE("a real dry-down is flagged the next morning, not in the afternoon dip before") {
  Pot pot;
  // Day 2, 15:00: last night's plateau is 34 %, above the 30 % line; the dip reads lower.
  Timestamp now = at(2, 15);
  pot.fill(at(0, 0), now, drying);
  SoilRuleResult r = judge(pot, now, *drying(now));
  REQUIRE(r.plateau);
  CHECK(*r.plateau ==
        doctest::Approx(0.48 - 0.07 * days_since(at(2, 4.75), at(0, 0))).epsilon(0.01));
  CHECK(*r.effective > 0.30);
  CHECK(*drying(now) < 0.30);
  // Day 3, 07:00: the night's plateau has fallen to 27 %: E is below the line, flagged.
  now = at(3, 7);
  pot.fill(at(2, 15) + kBucket, now, drying);
  r = judge(pot, now, *drying(now));
  REQUIRE(r.plateau);
  CHECK(r.plateau_from == at(3, 6.5));
  CHECK(*r.effective < 0.30);
}

TEST_CASE("a watering is followed at once, and never lowers E below the plateau afterwards") {
  // Last night 45 %; watered at 08:00 from 40 % to 60 %; by 15:00 the sun has the probe at 25 %.
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t < at(3, 0)) return 0.45 - dip(t, 0.10);
    if (t < at(3, 7)) return 0.45;
    if (t < at(3, 8)) return 0.40;
    if (t < at(3, 12)) return 0.60;
    return 0.25;
  };
  Pot pot;
  Timestamp now = at(3, 8.25);  // the watering bucket is in progress
  pot.fill(at(0, 0), now, model);
  SoilRuleResult r = judge(pot, now, 0.60);
  CHECK(r.watered_today);
  CHECK(*r.effective == doctest::Approx(0.60));  // max(live, P) is the live reading
  CHECK_FALSE(r.from_plateau);
  // 15:00: the watering is still shown, and E is max(25 %, 45 %): a detected watering is a
  // display flag, so a false one can never make the pot read dry.
  now = at(3, 15);
  pot.fill(at(3, 8.5), now, model);
  r = judge(pot, now, 0.25);
  REQUIRE(r.plateau);
  CHECK(r.watered_today);
  CHECK(*r.effective == doctest::Approx(0.45));
  CHECK(r.from_plateau);
}

namespace {

// The independent review's probes (PR 56, round 1): night 55 %, a 40-point afternoon dip from
// 10:00 to 19:30 (deepest at 14:45), observed once a minute, with an optional gap in history
// [gap_from, gap_to) on day 3 (an HA disconnect, or a reboot before seeding refills it).
std::optional<double> long_dip(Timestamp t) {
  const double h = local_hour(t);
  if (h < 10.0 || h >= 19.5) return 0.55;
  return 0.55 - 0.40 * std::sin(3.14159265358979 * (h - 10.0) / 9.5);
}

SoilRuleResult minute_probe(const Model& f, Timestamp now, double gap_from, double gap_to) {
  Pot pot;
  for (Timestamp t = at(0, 0); t <= now; t += 60) {
    if (t >= at(3, gap_from) && t < at(3, gap_to)) {
      pot.ring.advance(t);
    } else {
      pot.ring.observe(t, *f(t));
    }
  }
  return judge(pot, now, f(now));
}

}  // namespace

TEST_CASE("a gap in history during the afternoon recovery is not a watering: the pot stays ok") {
  struct Case {
    double gap_from, gap_to, now;
  };
  for (const Case c : {Case{0, 0, 17.75}, Case{16.0, 17.0, 17.25}, Case{16.0, 17.0, 17.75},
                       Case{15.5, 17.0, 17.25}}) {
    CAPTURE(c.gap_from);
    CAPTURE(c.now);
    const SoilRuleResult r = minute_probe(long_dip, at(3, c.now), c.gap_from, c.gap_to);
    REQUIRE(r.plateau);
    CHECK(*r.plateau == doctest::Approx(0.55));
    REQUIRE(r.live);
    CHECK(*r.live < 0.35);  // well below last night (under 0.30, a warning, at 17:15)
    CHECK(*r.effective == doctest::Approx(0.55));
    CHECK(r.from_plateau);
    CHECK_FALSE(r.watered_today);  // the lookback across the gap is not contiguous
  }
}

TEST_CASE("a two-hour gap before a smooth recovery: the pot stays ok") {
  // 70 % nights, a 40-point sine dip from 10:00 to 18:00; no history from 16:30 to 18:30.
  auto model = [](Timestamp t) -> std::optional<double> { return 0.70 - dip(t, 0.40); };
  const SoilRuleResult r = minute_probe(model, at(3, 18.6), 16.5, 18.5);
  REQUIRE(r.plateau);
  CHECK(*r.effective == doctest::Approx(0.70));
  CHECK_FALSE(r.watered_today);
}

TEST_CASE("a fast recovery after hours at the bottom never lowers E below the plateau") {
  // 70 % nights; 50 % from 11:00, 30 % from 12:00 to 17:00, then 12 points a bucket back up: a
  // rise of 10 points or more in one bucket after 3 h at the bottom, with no water. The jump
  // persists, so the display flag may say "watered"; what matters is that E stays at P.
  auto model = [](Timestamp t) -> std::optional<double> {
    const double h = local_hour(t);
    if (h >= 12 && h < 17) return 0.30;
    if (h >= 17 && h < 20) return std::min(0.70, 0.30 + 0.12 * ((h - 17) * 2 + 1));
    if (h >= 11 && h < 12) return 0.50;
    return 0.70;
  };
  for (const double now : {17.25, 17.75, 18.75}) {
    CAPTURE(now);
    const SoilRuleResult r = minute_probe(model, at(3, now), 0, 0);
    REQUIRE(r.plateau);
    CHECK(*r.effective >= *r.plateau - 1e-9);
    CHECK(*r.effective >= 0.30);
  }
}

TEST_CASE("a real watering after a dry morning clears the flag at once and marks today") {
  // A pot really dry: 20 % every night and morning; watered at 11:00 to 60 %.
  auto model = [](Timestamp t) -> std::optional<double> { return t >= at(3, 11) ? 0.60 : 0.20; };
  Pot pot;
  Timestamp now = at(3, 10.75);
  pot.fill(at(0, 0), now, model);
  SoilRuleResult r = judge(pot, now, 0.20);
  CHECK(*r.effective == doctest::Approx(0.20));  // dry before
  CHECK_FALSE(r.watered_today);
  now = at(3, 11.1);  // the watering's bucket in progress, no bucket after it yet
  pot.fill(at(3, 11), now, model);
  r = judge(pot, now, 0.60);
  CHECK(*r.effective == doctest::Approx(0.60));
  CHECK(r.watered_today);
  CHECK_FALSE(r.from_plateau);
  // Later, with the bucket after it at 60 % too, it is still a watering.
  now = at(3, 12.25);
  pot.fill(at(3, 11.5), now, model);
  CHECK(judge(pot, now, 0.60).watered_today);
}

TEST_CASE("a jump that falls back in the next bucket is not a watering") {
  // 30 % all morning, one bucket at 45 % at 09:00, back to 31 % at 09:30 (a spike, not water).
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t >= at(3, 9) && t < at(3, 9.5)) return 0.45;
    return t >= at(3, 9.5) ? 0.31 : 0.30;
  };
  Pot pot;
  pot.fill(at(0, 0), at(3, 10.25), model);
  CHECK_FALSE(judge(pot, at(3, 10.25), 0.31).watered_today);
  // Positive control: staying 5 points up in the next bucket keeps it.
  auto kept = [](Timestamp t) -> std::optional<double> {
    if (t >= at(3, 9) && t < at(3, 9.5)) return 0.45;
    return t >= at(3, 9.5) ? 0.35 : 0.30;
  };
  Pot pot2;
  pot2.fill(at(0, 0), at(3, 10.25), kept);
  CHECK(judge(pot2, at(3, 10.25), 0.35).watered_today);
}

TEST_CASE("no plateau: no history, or a time that is not known, judge on the live reading") {
  Pot empty;
  SoilRuleResult r = judge(empty, at(3, 15), 0.2);
  CHECK_FALSE(r.plateau);
  CHECK(*r.effective == doctest::Approx(0.2));
  CHECK_FALSE(r.from_plateau);
  // Missing time: the embedder passes no windows. A full history is ignored.
  Pot pot;
  pot.fill(at(0, 0), at(3, 15), hot_afternoons);
  r = plateau_rule(pot.ring, 0.2, MorningWindows{}, at(3, 15), 100.0);
  CHECK_FALSE(r.plateau);
  CHECK_FALSE(r.watered_today);
  CHECK(*r.effective == doctest::Approx(0.2));
  // A detached ring (the pin keeps no series).
  r = judge(Pot{}, at(3, 15), 0.2);
  CHECK(*r.effective == doctest::Approx(0.2));
}

TEST_CASE("a stale reading stays stale: no E whatever the plateau") {
  Pot pot;
  pot.fill(at(0, 0), at(3, 15), hot_afternoons);
  const SoilRuleResult r = judge(pot, at(3, 15), std::nullopt);
  CHECK(r.plateau);  // P is known...
  CHECK_FALSE(r.live);
  CHECK_FALSE(r.effective);  // ...but nothing is judged on it
  CHECK_FALSE(r.from_plateau);
}

TEST_CASE("E is the higher of the two: a live reading above the plateau is used as it is") {
  Pot pot;
  pot.fill(at(0, 0), at(3, 9), hot_afternoons);
  const SoilRuleResult r = judge(pot, at(3, 9), 0.52);
  REQUIRE(r.plateau);
  CHECK(*r.effective == doctest::Approx(0.52));
  CHECK_FALSE(r.from_plateau);
}

TEST_CASE(
    "the plateau needs four buckets (2 h); with fewer the night before stands in, up to 30 h") {
  // Day 3's window (03:00-06:30, 7 buckets) keeps only the buckets listed; the rest are gaps.
  auto with_window = [](std::vector<double> kept_hours) {
    return [kept_hours](Timestamp t) -> std::optional<double> {
      if (t >= at(3, 3) && t < at(3, 6.5)) {
        for (double h : kept_hours) {
          if (t == at(3, h)) return 0.45;  // 5 points over the other nights: no watering
        }
        return std::nullopt;
      }
      return 0.40 - dip(t, 0.25);  // other nights: 40 %
    };
  };
  SUBCASE("exactly four: P from today") {
    Pot pot;
    pot.fill(at(0, 0), at(3, 15), with_window({3.0, 4.0, 4.5, 6.0}));
    const SoilRuleResult r = judge(pot, at(3, 15), 0.2);
    REQUIRE(r.plateau);
    CHECK(*r.plateau == doctest::Approx(0.45));
    CHECK(r.plateau_from == at(3, 6.5));
  }
  SUBCASE("three (1.5 h): yesterday's P, 24.5 h old at 07:00") {
    Pot pot;
    pot.fill(at(0, 0), at(3, 7), with_window({3.0, 4.5, 6.0}));
    const SoilRuleResult r = judge(pot, at(3, 7), 0.2);
    REQUIRE(r.plateau);
    CHECK(*r.plateau == doctest::Approx(0.40));
    CHECK(r.plateau_from == at(2, 6.5));
    CHECK(*r.effective == doctest::Approx(0.40));
  }
  SUBCASE("two, at 12:31: yesterday's P is more than 30 h old, so there is none") {
    Pot pot;
    const Timestamp now = at(3, 12.5) + 60;
    pot.fill(at(0, 0), now, with_window({3.0, 6.0}));
    const SoilRuleResult r = judge(pot, now, 0.2);
    CHECK_FALSE(r.plateau);
    CHECK(*r.effective == doctest::Approx(0.2));
  }
  SUBCASE("exactly 30 h old is still used") {
    Pot pot;
    const Timestamp now = at(3, 12.5);
    pot.fill(at(0, 0), now, with_window({3.0, 6.0}));
    CHECK(judge(pot, now, 0.2).plateau);
  }
}

TEST_CASE("the plateau is the median: the middle of an odd count, the mean of the middle two") {
  // Day 3's window keeps the listed buckets at the listed values; every other night is 40 %.
  auto night = [](std::vector<std::pair<double, double>> kept) {
    return [kept](Timestamp t) -> std::optional<double> {
      if (t >= at(3, 3) && t < at(3, 6.5)) {
        for (const auto& [h, v] : kept) {
          if (t == at(3, h)) return v;
        }
        return std::nullopt;
      }
      return 0.40;
    };
  };
  SUBCASE("odd: 5 buckets, skewed: the middle one, not the mean (0.56)") {
    Pot pot;
    pot.fill(at(0, 0), at(3, 15),
             night({{3.0, 0.30}, {3.5, 0.40}, {4.0, 0.50}, {4.5, 0.90}, {5.0, 0.90}}));
    const SoilRuleResult r = judge(pot, at(3, 15), 0.2);
    REQUIRE(r.plateau);
    CHECK(r.plateau_from == at(3, 6.5));
    CHECK(*r.plateau == doctest::Approx(0.50));
  }
  SUBCASE("even: 6 buckets: the mean of the middle two (0.45), not the upper (0.50) or the mean") {
    Pot pot;
    pot.fill(at(0, 0), at(3, 15),
             night({{3.0, 0.90}, {3.5, 0.30}, {4.0, 0.50}, {4.5, 0.30}, {5.0, 0.90}, {5.5, 0.40}}));
    const SoilRuleResult r = judge(pot, at(3, 15), 0.2);
    REQUIRE(r.plateau);
    CHECK(r.plateau_from == at(3, 6.5));
    CHECK(*r.plateau == doctest::Approx(0.45));
  }
}

TEST_CASE("a window ending inside a bucket counts only completed buckets") {
  // At UTC+5:45 the night's window is 21:15 to 00:45 UTC, so its last bucket (00:30 to 01:00) is
  // still in progress at 00:48. Three completed buckets and that one hold values: no plateau yet.
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t == at(2, 22.5) || t == at(2, 23) || t == at(2, 23.5)) return 0.40;
    if (t >= at(3, 0.5) && t < at(3, 1)) return 0.40;
    return std::nullopt;
  };
  Pot pot;
  const Timestamp now = at(3, 0.8);
  pot.fill(at(1, 0), now, model);
  const MorningWindows m = morning_windows_fixed(now, 5 * 3600 + 45 * 60);
  REQUIRE(m.count > 0);
  CHECK(m.windows[0].start == at(2, 21.25));
  CHECK(m.windows[0].end == at(3, 0.75));
  CHECK_FALSE(plateau_rule(pot.ring, 0.4, m, now, 100.0).plateau);
  // Once that bucket completes, it counts.
  const Timestamp later = at(3, 1) + 60;
  pot.ring.advance(later);
  CHECK(plateau_rule(pot.ring, 0.4, morning_windows_fixed(later, 5 * 3600 + 45 * 60), later, 100.0)
            .plateau);
}

TEST_CASE("buckets left empty by stale readings do not count towards the plateau") {
  // The panel records nothing while a reading is stale (observe_history); a night of stale
  // readings leaves the window empty. Through the real path: the flat's basil, its reading
  // stale (too old) during day 3's window.
  Config c = flat_config();
  const std::size_t basil = pin_index(c, "plant_basil");
  c.pins[basil].calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
  std::vector<HistoryCode> storage(HistoryRing::storage_size(kDefaultHistoryBuckets));
  History h;
  history_series(c, h.series);
  for (HistorySeries& s : h.series) {
    if (s.pin == basil) s.ring = HistoryRing(storage.data(), kDefaultHistoryBuckets, kBucket);
  }
  Readings readings;
  for (Timestamp t = at(1, 0); t <= at(3, 7); t += 60) {
    const bool stale_night = t >= at(3, 2) && t < at(3, 7);
    // Stale: last confirmed long before (more than the 3 h default timeout).
    readings.by_entity["sensor.example_basil_moisture"] =
        value_reading(40.0, stale_night ? at(2, 20) : t, "%");
    observe_history(c, readings, t, h);
  }
  const HistoryRing* ring = h.find(basil, Role::Moisture);
  REQUIRE(ring != nullptr);
  const SoilRuleResult r =
      plateau_rule(*ring, 0.2, morning_windows_fixed(at(3, 7), 0), at(3, 7), 100.0);
  // Today's window was all stale, so P is yesterday's (positive control: that one counts).
  REQUIRE(r.plateau);
  CHECK(r.plateau_from == at(2, 6.5));
}

TEST_CASE("a watering marks today whatever the plateau after it, and yesterday's does not") {
  // A jump at 01:00 on day 3, from 30 % to 42 % (12 points), then a night at 31 %: the study's
  // confirm-or-forget step is gone (the flag is for display only, and E never depended on it).
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t < at(3, 1)) return 0.30;
    if (t < at(3, 3)) return 0.42;
    return 0.31;
  };
  Pot pot;
  pot.fill(at(0, 0), at(3, 9), model);
  CHECK(judge(pot, at(3, 9), 0.31).watered_today);
  auto yesterday = [](Timestamp t) -> std::optional<double> { return t < at(2, 20) ? 0.30 : 0.60; };
  Pot before;
  before.fill(at(0, 0), at(3, 9), yesterday);
  CHECK_FALSE(judge(before, at(3, 9), 0.6).watered_today);
}

TEST_CASE("a watering inside the plateau window: P is the night's median, and today is marked") {
  // 30 % until 05:00, watered to 70 % at 05:00: the window holds 4 buckets at 30 % and 3 at
  // 70 %, so P is 30 % (the median, not the mean 47 %); E is the live 70 %.
  auto model = [](Timestamp t) -> std::optional<double> { return t >= at(3, 5) ? 0.70 : 0.30; };
  Pot pot;
  pot.fill(at(0, 0), at(3, 9), model);
  const SoilRuleResult r = judge(pot, at(3, 9), 0.70);
  REQUIRE(r.plateau);
  CHECK(*r.plateau == doctest::Approx(0.30));
  CHECK(r.watered_today);
  CHECK(*r.effective == doctest::Approx(0.70));
  CHECK_FALSE(r.from_plateau);
}

TEST_CASE("the watering threshold is in sensor points, converted with the calibrated span") {
  // A jump of 0.18 of the span after a steady morning: 18 points on a 0..100 probe (a watering),
  // 9 points on a 0..50 probe (not one).
  auto model = [](Timestamp t) -> std::optional<double> { return t < at(3, 9) ? 0.30 : 0.48; };
  Pot pot;
  pot.fill(at(0, 0), at(3, 10), model);
  CHECK(judge(pot, at(3, 10), 0.48, 100.0).watered_today);
  CHECK_FALSE(judge(pot, at(3, 10), 0.48, 50.0).watered_today);
  // An inverted ADC range spans |wet - dry| points: 1600 counts make 0.18 288 points.
  CHECK(judge(pot, at(3, 10), 0.48, 1600.0).watered_today);
  // Exactly 10 points is a watering; just under is not. From 20 %, whose stored codes decode to
  // a rise a rounding error below 0.1, so "at least" must allow for it.
  auto exact = [](double rise) {
    return [rise](Timestamp t) -> std::optional<double> {
      return t < at(3, 9) ? 0.200 : 0.200 + rise;
    };
  };
  Pot ten;
  ten.fill(at(0, 0), at(3, 10), exact(0.100));
  CHECK(judge(ten, at(3, 10), 0.30, 100.0).watered_today);
  Pot nine;
  nine.fill(at(0, 0), at(3, 10), exact(0.099));
  CHECK_FALSE(judge(nine, at(3, 10), 0.299, 100.0).watered_today);
  // A span the rule cannot use detects nothing.
  CHECK_FALSE(judge(pot, at(3, 10), 0.48, 0.0).watered_today);
  CHECK_FALSE(judge(pot, at(3, 10), 0.48, std::nan("")).watered_today);
}

TEST_CASE("a watering needs a contiguous 3 h lookback: a return from a gap is not one") {
  // An outage from 07:00 to 08:30, then five buckets at 30 % (one short of the 3 h lookback),
  // then a jump to 60 %.
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t >= at(3, 7) && t < at(3, 8.5)) return std::nullopt;
    if (t >= at(3, 8.5) && t < at(3, 11)) return 0.30;
    return t < at(3, 7) ? 0.30 : 0.60;
  };
  Pot pot;
  pot.fill(at(0, 0), at(3, 11.25), model);
  CHECK_FALSE(judge(pot, at(3, 11.25), 0.6).watered_today);
  // Positive control: one more bucket before the jump makes the lookback whole.
  auto whole = [](Timestamp t) -> std::optional<double> {
    if (t >= at(3, 7) && t < at(3, 8.5)) return std::nullopt;
    if (t >= at(3, 8.5) && t < at(3, 11.5)) return 0.30;
    return t < at(3, 7) ? 0.30 : 0.60;
  };
  Pot pot2;
  pot2.fill(at(0, 0), at(3, 11.75), whole);
  CHECK(judge(pot2, at(3, 11.75), 0.6).watered_today);
}

TEST_CASE("daylight saving: the plateau comes from the right local hours on the day of change") {
  // The fictional zone of the morning-window test: summer ends at 02:00 UTC on day 5. The pot reads
  // 50 % from 00:00 to 04:30 UTC on day 5 (local 03:00 to 06:30 across the change) and 20 %
  // everywhere else. Judged with the zone, the window covers exactly the 50 % buckets; with
  // today's (winter) offset for the whole night it would start an hour late and end on 20 %.
  const Timestamp autumn = at(5, 2);
  auto zone = [&](Timestamp t) -> std::int32_t { return t < autumn ? 3 * 3600 : 2 * 3600; };
  auto model = [](Timestamp t) -> std::optional<double> {
    return (t >= at(5, 0) && t < at(5, 4.5)) ? 0.50 : 0.20;
  };
  Pot pot;
  const Timestamp now = at(5, 12);
  pot.fill(at(1, 0), now, model);
  const SoilRuleResult r = plateau_rule(pot.ring, 0.2, morning_windows(now, zone), now, 100.0);
  REQUIRE(r.plateau);
  CHECK(*r.plateau == doctest::Approx(0.50));
  // The same night under a fixed +2 h (no daylight saving known): 01:00-04:30 UTC, still all
  // 50 %; under +3 h: 00:00-03:30. The zone's window is the union: 9 buckets, all 50 %.
  const MorningWindows m = morning_windows(now, zone);
  CHECK(m.windows[0].end - m.windows[0].start == 4 * kHour + 1800);
}

TEST_CASE("judge_on_effective re-judges a fresh, dry moisture assessment, and nothing else") {
  Config c = flat_config();
  const Pin& basil = c.pins[pin_index(c, "plant_basil")];
  Readings r;
  r.by_entity["sensor.example_basil_moisture"] = value_reading(5.5, kFlatNow, "%");  // 10 %
  const Assessment dry = *assess(c, basil, Role::Moisture, r, kFlatNow);
  REQUIRE(dry.severity == Severity::Warn);
  Assessment a = dry;
  CHECK(judge_on_effective(c, a, 0.5));
  CHECK(*a.value == doctest::Approx(0.5));
  CHECK(a.severity == Severity::Ok);
  CHECK(*a.raw == doctest::Approx(5.5));  // the raw reading is kept
  a = dry;
  CHECK(judge_on_effective(c, a, 0.05));  // drier than the live reading: the live reading stands
  CHECK(*a.value == doctest::Approx(*dry.value));
  CHECK(a.severity == Severity::Warn);
  // A disabled soil layer is not judged (D-020), as assess() does.
  c.layers[index_of(Layer::Soil)].enabled = false;
  a = dry;
  judge_on_effective(c, a, 0.5);
  CHECK(a.severity == Severity::Ok);
  c.layers[index_of(Layer::Soil)].enabled = true;
  // A live reading inside the happy range is left as it is (the wet side is the live reading's).
  r.by_entity["sensor.example_basil_moisture"] = value_reading(30.0, kFlatNow, "%");
  Assessment fine = *assess(c, basil, Role::Moisture, r, kFlatNow);
  const Assessment before = fine;
  CHECK_FALSE(judge_on_effective(c, fine, 0.99));
  CHECK(*fine.value == doctest::Approx(*before.value));
  CHECK(fine.severity == before.severity);
  // Stale stays stale.
  Assessment stale = *assess(c, basil, Role::Moisture, Readings{}, kFlatNow);
  CHECK_FALSE(judge_on_effective(c, stale, 0.5));
  CHECK(stale.severity == Severity::Stale);
  CHECK_FALSE(stale.value);
}

// ---------------------------------------------------------------------------------------------
// Through the view model: severity, pins, rooms, the HUD and its order follow E
// ---------------------------------------------------------------------------------------------

namespace {

// The flat with two plants calibrated 0..100 and a history for each: basil in a sunny window
// (45 % every night, 15 % live at 15:00), lavender really dry (24 % live, 20 % last night).
struct Flat {
  Config c = flat_config();
  std::size_t basil = pin_index(c, "plant_basil");
  std::size_t lavender = pin_index(c, "plant_lavender");
  std::vector<HistoryCode> storage;
  History h;
  Readings readings = flat_all_ok();
  Timestamp now = at(3, 15);
  explicit Flat(double basil_night = 0.45, double basil_dip = 0.30, double basil_live = 0.15) {
    c.pins[basil].calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
    c.pins[lavender].calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
    history_series(c, h.series);
    storage.assign(h.series.size() * HistoryRing::storage_size(kDefaultHistoryBuckets),
                   kHistoryMissing);
    for (std::size_t i = 0; i < h.series.size(); ++i) {
      h.series[i].ring =
          HistoryRing(storage.data() + i * HistoryRing::storage_size(kDefaultHistoryBuckets),
                      kDefaultHistoryBuckets, kBucket);
    }
    for (HistorySeries& s : h.series) {
      if (s.pin != basil && s.pin != lavender) continue;
      const bool sunny = s.pin == basil;
      for (Timestamp t = at(0, 0); t < now - now % kBucket; t += kBucket) {
        s.ring.observe(t, sunny ? basil_night - dip(t, basil_dip) : 0.20);
      }
      s.ring.observe(now, sunny ? basil_live : 0.24);
    }
    // Every reading fresh at `now`; lavender 24.
    for (auto& entry : readings.by_entity) entry.second.last_updated = now;
    readings.by_entity["sensor.example_basil_moisture"] =
        value_reading(basil_live * 100.0, now, "%");
    readings.by_entity["sensor.example_lavender_moisture"] = value_reading(24.0, now, "%");
  }
  HistorySource source() const {
    HistorySource s;
    s.history = &h;
    s.columns = 100;
    s.mornings = morning_windows_fixed(now, 0);
    return s;
  }
  ViewModel build(SoilRule rule, std::optional<std::string> selected = std::nullopt) {
    c.soil.rule = rule;
    ViewModel vm;
    UiState ui{Layer::Soil, std::move(selected)};
    build_view_model(c, readings, now, ui, vm, source());
    return vm;
  }
};

}  // namespace

TEST_CASE("with the rule off nothing changes, and the view model carries no soil result") {
  Flat f;
  const ViewModel raw = f.build(SoilRule::Raw);
  CHECK_FALSE(raw.pins[f.basil].soil);
  CHECK(*raw.pins[f.basil].primary.value == doctest::Approx(0.85));
  CHECK(raw.pins[f.basil].primary.severity == Severity::Warn);
  // The HUD under the raw rule: basil (thirst 0.85) before lavender (0.76).
  REQUIRE(raw.hud.items.size() >= 2);
  CHECK(raw.hud.items[0].pin_index == f.basil);
  CHECK(raw.hud.items[1].pin_index == f.lavender);
}

TEST_CASE("with the plateau rule, severity, pin, room pulse and the HUD follow E") {
  Flat f;
  const ViewModel vm = f.build(SoilRule::Plateau);
  const PinView& basil = vm.pins[f.basil];
  REQUIRE(basil.soil);
  CHECK(basil.soil->from_plateau);
  CHECK(*basil.primary.value == doctest::Approx(0.55));  // E = 45 % from last night
  CHECK(basil.primary.severity == Severity::Ok);
  CHECK(basil.active_severity == Severity::Ok);
  CHECK(*basil.primary.raw == doctest::Approx(15.0));  // the reading itself is unchanged
  // Lavender: live 24 % above its 20 % plateau, so E is the live reading and it still warns.
  const PinView& lavender = vm.pins[f.lavender];
  REQUIRE(lavender.soil);
  CHECK_FALSE(lavender.soil->from_plateau);
  CHECK(lavender.primary.severity == Severity::Warn);
  // The HUD: basil is no longer thirsty; lavender is listed first.
  bool basil_listed = false;
  for (const HudItem& item : vm.hud.items) basil_listed |= item.pin_index == f.basil;
  CHECK_FALSE(basil_listed);
  REQUIRE_FALSE(vm.hud.items.empty());
  CHECK(vm.hud.items[0].pin_index == f.lavender);
  // The kitchen (basil's room) no longer pulses on the soil layer.
  const std::size_t kitchen = room_index(f.c, "kitchen");
  CHECK(vm.rooms[kitchen].pulse == Severity::Ok);
  const ViewModel raw = f.build(SoilRule::Raw);
  CHECK(raw.rooms[kitchen].pulse == Severity::Warn);  // positive control
}

TEST_CASE("the HUD order follows E: a pot judged on its plateau sorts by that thirst") {
  // Basil's afternoon reads 2 % (danger by itself), its nights 25 % (warn, thirst 0.75); lavender
  // is 24 % live (thirst 0.76). The raw rule lists basil first, at danger; the plateau rule
  // lists lavender first and basil second, at warn, by its plateau's thirst.
  Flat f(0.25, 0.20, 0.02);
  const ViewModel raw = f.build(SoilRule::Raw);
  REQUIRE(raw.hud.items.size() >= 2);
  CHECK(raw.hud.items[0].pin_index == f.basil);
  CHECK(raw.hud.items[0].severity == Severity::Danger);
  const ViewModel vm = f.build(SoilRule::Plateau);
  REQUIRE(vm.hud.items.size() >= 2);
  CHECK(vm.hud.items[0].pin_index == f.lavender);
  CHECK(vm.hud.items[1].pin_index == f.basil);
  CHECK(vm.hud.items[1].severity == Severity::Warn);
  CHECK(vm.hud.items[1].thirst == doctest::Approx(0.75));
}

TEST_CASE("the detail's moisture row and the room's soil colour follow E too") {
  Flat f;
  const ViewModel vm = f.build(SoilRule::Plateau, std::string("plant_basil"));
  REQUIRE(vm.overlay);
  const OverlayRow* moisture = nullptr;
  for (const OverlayRow& row : vm.overlay->rows) {
    if (row.assessment.role == Role::Moisture) moisture = &row;
  }
  REQUIRE(moisture != nullptr);
  CHECK(*moisture->assessment.value == doctest::Approx(0.55));
  CHECK(moisture->assessment.severity == Severity::Ok);
  // Heat samples: basil's soil sample is E's thirst with the rule on, the live one without.
  f.c.soil.rule = SoilRule::Plateau;
  auto basil_sample = [&](const std::vector<HeatSample>& samples) {
    const Pin& pin = f.c.pins[f.basil];
    for (const HeatSample& s : samples) {
      if (s.position.x == static_cast<float>(pin.position.x) &&
          s.position.y == static_cast<float>(pin.position.y)) {
        return std::optional<float>(s.value);
      }
    }
    return std::optional<float>();
  };
  const auto on = basil_sample(heat_samples(f.c, f.readings, f.now, Layer::Soil, f.source()));
  REQUIRE(on);
  CHECK(*on == doctest::Approx(0.55));
  f.c.soil.rule = SoilRule::Raw;
  const auto off = basil_sample(heat_samples(f.c, f.readings, f.now, Layer::Soil, f.source()));
  REQUIRE(off);
  CHECK(*off == doctest::Approx(0.85));
}

TEST_CASE("the rule leaves stale pins stale, and non-pot pins have no soil result") {
  Flat f;
  f.readings.by_entity["sensor.example_basil_moisture"].state = ReadingState::Unavailable;
  const ViewModel vm = f.build(SoilRule::Plateau);
  CHECK(vm.pins[f.basil].primary.severity == Severity::Stale);
  REQUIRE(vm.pins[f.basil].soil);
  CHECK_FALSE(vm.pins[f.basil].soil->effective);
  const std::size_t climate = pin_index(f.c, "clim_living");
  CHECK_FALSE(vm.pins[climate].soil);
}

TEST_CASE("after the clock steps back, buckets ahead of now are not looked at") {
  // The ring has run to 16:00 with a watering at 15:00; the clock is then corrected to 14:00.
  // HistoryRing keeps its later present (history.h), so the 15:00 bucket is still in it, but at
  // 14:00 it has not happened yet.
  auto model = [](Timestamp t) -> std::optional<double> { return t >= at(3, 15) ? 0.60 : 0.20; };
  Pot pot;
  pot.fill(at(0, 0), at(3, 16), model);
  REQUIRE(judge(pot, at(3, 16), 0.60).watered_today);  // positive control
  pot.ring.advance(at(3, 14));
  REQUIRE(*pot.ring.present_bucket() == at(3, 16) / kBucket);
  CHECK_FALSE(judge(pot, at(3, 14), 0.20).watered_today);
}

TEST_CASE("the rule is about the dry side: a wet night never makes a pot in range read too wet") {
  // Basil (happy up to 90 %): 95 % every night (too wet), 80 % live at 15:00 (in range).
  Flat f(0.95, 0.15, 0.80);
  f.c.pins[f.basil].calibration->happy_max = 90.0;
  REQUIRE(f.build(SoilRule::Raw, std::string("plant_basil")).pins[f.basil].primary.band);
  const ViewModel raw = f.build(SoilRule::Raw);
  REQUIRE(raw.pins[f.basil].primary.severity == Severity::Ok);  // the live reading is fine
  const ViewModel vm = f.build(SoilRule::Plateau);
  const PinView& basil = vm.pins[f.basil];
  REQUIRE(basil.soil);
  CHECK(basil.primary.severity == Severity::Ok);
  CHECK(*basil.primary.value == doctest::Approx(0.20));  // judged and shown on the live 80 %
  CHECK_FALSE(basil.soil->from_plateau);
  CHECK(*basil.soil->effective == doctest::Approx(0.80));
  const std::size_t kitchen = room_index(f.c, "kitchen");
  CHECK(vm.rooms[kitchen].pulse == Severity::Ok);
}

TEST_CASE("the rule is about the dry side: a live reading too wet is judged as it is") {
  // Basil (happy up to 90 %): 50 % every night, 97 % live (just watered, too wet): judged wet.
  Flat f(0.50, 0.0, 0.97);
  f.c.pins[f.basil].calibration->happy_max = 90.0;
  const ViewModel raw = f.build(SoilRule::Raw);
  const Severity wet = raw.pins[f.basil].primary.severity;
  REQUIRE(wet != Severity::Ok);  // positive control: the band calls 97 % too wet
  const ViewModel vm = f.build(SoilRule::Plateau);
  CHECK(vm.pins[f.basil].primary.severity == wet);
  CHECK(*vm.pins[f.basil].primary.value == doctest::Approx(0.03));
}

TEST_CASE("the rule is about the dry side: a dry live reading after a too-wet night reads ok") {
  // Basil: 95 % every night, 10 % live: the plateau lifts the dry verdict, but only to the top of
  // the happy range (90 %), never into "too wet".
  Flat f(0.95, 0.15, 0.10);
  f.c.pins[f.basil].calibration->happy_max = 90.0;
  const ViewModel raw = f.build(SoilRule::Raw);
  REQUIRE(raw.pins[f.basil].primary.severity != Severity::Ok);  // dry on the live reading
  const ViewModel vm = f.build(SoilRule::Plateau);
  const PinView& basil = vm.pins[f.basil];
  CHECK(basil.primary.severity == Severity::Ok);
  REQUIRE(basil.primary.band);
  CHECK(*basil.primary.value == doctest::Approx(basil.primary.band->comfort_min));
  CHECK(basil.soil->from_plateau);
}

TEST_CASE("after a reboot, a pot whose history is still arriving raises no dry flag on its own") {
  // A reboot at 15:00: basil's ring holds only the live 15 % (its week comes from the seed). The
  // embedder marks the series pending until its seed has answered or the wait has timed out.
  Flat f;
  HistorySeries* series = nullptr;
  for (HistorySeries& s : f.h.series) {
    if (s.pin == f.basil && s.role == Role::Moisture) series = &s;
  }
  REQUIRE(series != nullptr);
  std::vector<HistoryCode> fresh(HistoryRing::storage_size(kDefaultHistoryBuckets));
  series->ring = HistoryRing(fresh.data(), kDefaultHistoryBuckets, kBucket);
  series->ring.observe(f.now, 0.15);
  series->pending = true;
  const std::size_t kitchen = room_index(f.c, "kitchen");
  auto listed = [&](const ViewModel& vm) {
    for (const HudItem& item : vm.hud.items) {
      if (item.pin_index == f.basil) return true;
    }
    return false;
  };
  SUBCASE("before seeding: shown, not flagged") {
    const ViewModel vm = f.build(SoilRule::Plateau);
    const PinView& basil = vm.pins[f.basil];
    REQUIRE(basil.soil);
    CHECK(basil.soil->held);
    CHECK(basil.primary.severity == Severity::Ok);
    CHECK(*basil.primary.value == doctest::Approx(0.85));  // the reading is still shown
    CHECK_FALSE(listed(vm));
    CHECK(vm.rooms[kitchen].pulse == Severity::Ok);
    // Lavender, whose history is complete, still warns: only the pending series is held.
    CHECK(vm.pins[f.lavender].primary.severity == Severity::Warn);
    // The raw rule holds nothing (positive control for the flag itself).
    const ViewModel raw = f.build(SoilRule::Raw);
    CHECK(raw.pins[f.basil].primary.severity == Severity::Warn);
  }
  SUBCASE("seeded: judged on the plateau it brought") {
    for (Timestamp t = at(0, 0); t < f.now - f.now % kBucket; t += kBucket) {
      series->ring.seed(f.now, t, kBucket, 0.45 - dip(t, 0.30));
    }
    series->pending = false;
    const ViewModel vm = f.build(SoilRule::Plateau);
    CHECK_FALSE(vm.pins[f.basil].soil->held);
    CHECK(vm.pins[f.basil].soil->from_plateau);
    CHECK(vm.pins[f.basil].primary.severity == Severity::Ok);
  }
  SUBCASE("timed out with no seed: the live reading is judged") {
    series->pending = false;
    const ViewModel vm = f.build(SoilRule::Plateau);
    CHECK_FALSE(vm.pins[f.basil].soil->held);
    CHECK(vm.pins[f.basil].primary.severity == Severity::Warn);
    CHECK(listed(vm));
    CHECK(vm.rooms[kitchen].pulse == Severity::Warn);
  }
  SUBCASE("soil layer disabled: still held, since the HUD lists plants whatever the layer") {
    // assess() judges nothing on a disabled layer (severity Ok), but the HUD classifies thirst
    // from the band itself (hud_candidate()), so the hold must not hang from that severity.
    f.c.layers[index_of(Layer::Soil)].enabled = false;
    const ViewModel vm = f.build(SoilRule::Plateau);
    REQUIRE(vm.pins[f.basil].soil);
    CHECK(vm.pins[f.basil].soil->held);
    CHECK_FALSE(listed(vm));
    // Positive control: once the hold ends, the disabled layer's HUD lists basil.
    series->pending = false;
    CHECK(listed(f.build(SoilRule::Plateau)));
  }
  SUBCASE("pending but too wet: the wet side is never held") {
    f.c.pins[f.basil].calibration->happy_max = 90.0;
    f.readings.by_entity["sensor.example_basil_moisture"] = value_reading(97.0, f.now, "%");
    const ViewModel vm = f.build(SoilRule::Plateau);
    CHECK_FALSE(vm.pins[f.basil].soil->held);
    CHECK(vm.pins[f.basil].primary.severity != Severity::Ok);
  }
}

TEST_CASE("a pending pot judged with a valid plateau is not held; one with no plateau is") {
  // Last night's plateau is 10 %, below the live 15 %, so E = live and `from_plateau` is false:
  // the exemption is "a usable P exists", not "E came from P". A pot already dry at dawn must
  // show dry straight after a reboot.
  Flat f(0.10, 0.0, 0.15);
  HistorySeries* series = nullptr;
  for (HistorySeries& s : f.h.series) {
    if (s.pin == f.basil && s.role == Role::Moisture) series = &s;
  }
  REQUIRE(series != nullptr);
  series->pending = true;
  std::vector<HistoryCode> fresh(HistoryRing::storage_size(kDefaultHistoryBuckets));
  SUBCASE("a valid dry plateau below the live reading: not held, shows dry") {
    const ViewModel vm = f.build(SoilRule::Plateau);
    const PinView& basil = vm.pins[f.basil];
    REQUIRE(basil.soil);
    REQUIRE(basil.soil->plateau);
    CHECK_FALSE(basil.soil->from_plateau);
    CHECK_FALSE(basil.soil->held);
    CHECK(basil.primary.severity == Severity::Warn);
    bool listed = false;
    for (const HudItem& item : vm.hud.items) listed |= item.pin_index == f.basil;
    CHECK(listed);
  }
  SUBCASE("no plateau at all: held (positive control)") {
    series->ring = HistoryRing(fresh.data(), kDefaultHistoryBuckets, kBucket);
    series->ring.observe(f.now, 0.15);
    const ViewModel vm = f.build(SoilRule::Plateau);
    REQUIRE(vm.pins[f.basil].soil);
    CHECK_FALSE(vm.pins[f.basil].soil->plateau);
    CHECK(vm.pins[f.basil].soil->held);
    CHECK(vm.pins[f.basil].primary.severity == Severity::Ok);
  }
}

TEST_CASE("a held pot does not colour its room dry") {
  Flat f;
  HistorySeries* series = nullptr;
  for (HistorySeries& s : f.h.series) {
    if (s.pin == f.basil && s.role == Role::Moisture) series = &s;
  }
  REQUIRE(series != nullptr);
  std::vector<HistoryCode> fresh(HistoryRing::storage_size(kDefaultHistoryBuckets));
  series->ring = HistoryRing(fresh.data(), kDefaultHistoryBuckets, kBucket);
  series->ring.observe(f.now, 0.15);
  series->pending = true;
  f.c.soil.rule = SoilRule::Plateau;
  ViewModel vm;
  build_view_model(f.c, f.readings, f.now, UiState{Layer::Soil, std::nullopt}, vm, f.source());
  REQUIRE(vm.pins[f.basil].soil);
  REQUIRE(vm.pins[f.basil].soil->held);
  const std::size_t basil_room = room_index(f.c, "kitchen");  // as in the pulse test above
  // basil's live thirst is 0.85, past its comfort band: a sample that high colours the room dry.
  auto dry_sample_of_basil = [&](const std::vector<HeatSample>& samples) {
    for (const HeatSample& s : samples) {
      if (s.room_index == static_cast<std::int16_t>(basil_room) &&
          static_cast<double>(s.value) > 0.8) {
        return true;
      }
    }
    return false;
  };
  std::vector<HeatSample> reused;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, reused, f.source(), &vm);
  CHECK_FALSE(dry_sample_of_basil(reused));
  std::vector<HeatSample> judged_here;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, judged_here, f.source());
  CHECK_FALSE(dry_sample_of_basil(judged_here));
  // Positive control: once the hold ends the room reads dry again on the live reading.
  series->pending = false;
  std::vector<HeatSample> after;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, after, f.source());
  CHECK(dry_sample_of_basil(after));
}

TEST_CASE("heat samples reuse the view model's soil judgement: the rule runs once per refresh") {
  Flat f;
  f.c.soil.rule = SoilRule::Plateau;
  ViewModel vm;
  build_view_model(f.c, f.readings, f.now, UiState{Layer::Soil, std::nullopt}, vm, f.source());
  REQUIRE(vm.pins[f.basil].soil);
  std::vector<HeatSample> with_history;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, with_history, f.source());
  // Given the view model just built, the samples come from its judgement: the same values, even
  // with no history passed (so the rule cannot have run again).
  std::vector<HeatSample> reused;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, reused, HistorySource{}, &vm);
  REQUIRE(reused.size() == with_history.size());
  for (std::size_t i = 0; i < reused.size(); ++i) {
    // An explicit cast: with libstdc++, doctest has only Approx(double), and the implicit
    // float -> double trips -Wdouble-promotion (CI's Linux clang; libc++ takes a template).
    CHECK(static_cast<double>(reused[i].value) ==
          doctest::Approx(static_cast<double>(with_history[i].value)));
  }
  // Positive control: with no history and no view model, basil's sample is its live thirst.
  std::vector<HeatSample> bare;
  heat_samples(f.c, f.readings, f.now, Layer::Soil, bare, HistorySource{});
  bool differs = false;
  for (std::size_t i = 0; i < bare.size(); ++i) differs |= bare[i].value != reused[i].value;
  CHECK(differs);
}

TEST_CASE("at 06:30 the window's last bucket counts before the ring has advanced past it") {
  // The panel's refresh can come before the minute's observation advances the rings: at 06:30
  // the ring's present is still the 06:00 bucket. That bucket has ended, so P must count it, or
  // P would change between two refreshes a second apart.
  auto model = [](Timestamp t) -> std::optional<double> {
    if (t >= at(3, 3) && t < at(3, 6.5)) {
      return t >= at(3, 4.5) ? std::optional<double>(0.50) : std::nullopt;  // 04:30 to 06:30
    }
    return 0.40;
  };
  Pot pot;
  pot.fill(at(0, 0), at(3, 6.5) - 60, model);  // last observed 06:29
  REQUIRE(*pot.ring.present_bucket() == at(3, 6) / kBucket);
  const SoilRuleResult before = judge(pot, at(3, 6.5), 0.2);  // refreshed at 06:30, not advanced
  REQUIRE(before.plateau);
  CHECK(before.plateau_from == at(3, 6.5));
  CHECK(*before.plateau == doctest::Approx(0.50));
  pot.ring.advance(at(3, 6.5));
  const SoilRuleResult after = judge(pot, at(3, 6.5), 0.2);
  REQUIRE(after.plateau);
  CHECK(*after.plateau == doctest::Approx(*before.plateau));
}
