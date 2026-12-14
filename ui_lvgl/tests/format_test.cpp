#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "hearthmap/colour_scale.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/theme.h"

using namespace hearthmap;
using namespace hearthmap::ui;

TEST_CASE("severity colours follow the spec") {
  CHECK(severity_colour(Severity::Ok) == 0x30A46C);
  CHECK(severity_colour(Severity::Warn) == 0xF5A524);
  CHECK(severity_colour(Severity::Danger) == 0xE5484D);
  CHECK(severity_colour(Severity::Stale) == 0x6B7280);
}

TEST_CASE("moisture percent is 1 - thirst, rounded and clamped") {
  CHECK(moisture_percent(1.0) == 0);
  CHECK(moisture_percent(0.0) == 100);
  CHECK(moisture_percent(0.955) == 5);  // 4.5 rounds away from zero
  CHECK(moisture_percent(0.646) == 35);
  CHECK(moisture_percent(1.5) == 0);
  CHECK(moisture_percent(-0.2) == 100);
}

TEST_CASE("ring length has a 3% floor and a full-turn ceiling") {
  CHECK(ring_permille(1.0) == 30);
  CHECK(ring_permille(0.99) == 30);
  CHECK(ring_permille(0.96) == 40);
  CHECK(ring_permille(0.0) == 1000);
  CHECK(ring_permille(-1.0) == 1000);
}

TEST_CASE("values carry their units") {
  CHECK(format_value(Role::Temperature, 22.64) == "22.6\xC2\xB0");
  CHECK(format_value(Role::Temperature, -3.0) == "-3.0\xC2\xB0");
  CHECK(format_value(Role::Humidity, 67.6) == "68%");
  CHECK(format_value(Role::Battery, 88.0) == "88%");
  CHECK(format_value(Role::Co2, 620.0) == "620 ppm");
  CHECK(format_value(Role::Pm25, 6.0) == "6 ug/m3");
  CHECK(format_value(Role::Voc, 110.0) == "110");
  CHECK(format_value(Role::Moisture, 0.96) == "4%");
  CHECK(format_value(Role::PredictedDryAt, 1.0).empty());
}

TEST_CASE("role labels say what a probe in a pot measures") {
  CHECK(role_label(Role::Temperature, PinKind::Plant) == "Soil temp");
  CHECK(role_label(Role::Temperature, PinKind::Soil) == "Soil temp");
  CHECK(role_label(Role::Temperature, PinKind::Temperature) == "Temperature");
  CHECK(role_label(Role::Humidity, PinKind::Plant) == "Air humidity");
  CHECK(role_label(Role::Humidity, PinKind::Humidity) == "Humidity");
  CHECK(role_label(Role::Co2, PinKind::AirQuality) == "CO2");
}

TEST_CASE("layer tab labels") {
  CHECK(layer_label(Layer::Temperature) == "Temp");
  CHECK(layer_label(Layer::Humidity) == "Humidity");
  CHECK(layer_label(Layer::Soil) == "Soil");
  CHECK(layer_label(Layer::Air) == "Air");
}

TEST_CASE("seen text steps from minutes to hours to days at its boundaries") {
  CHECK(format_seen(-30) == "seen just now");
  CHECK(format_seen(59) == "seen just now");
  CHECK(format_seen(60) == "seen 1 min ago");
  CHECK(format_seen(119 * 60 + 59) == "seen 119 min ago");
  CHECK(format_seen(120 * 60) == "seen 2 h ago");
  CHECK(format_seen(47 * 3600 + 3599) == "seen 47 h ago");
  CHECK(format_seen(48 * 3600) == "seen 2 d ago");
}

TEST_CASE("thirst verdicts") {
  Band band = default_band(Layer::Soil);  // comfort 0.1..0.6
  Assessment a;
  a.role = Role::Moisture;
  a.freshness = Freshness::Fresh;
  a.band = band;

  a.value = 0.96;
  a.severity = Severity::Danger;
  CHECK(thirst_verdict(a) == "4%  water now");

  a.value = 0.8;
  a.severity = Severity::Warn;
  CHECK(thirst_verdict(a) == "20%  water soon");

  a.value = 0.05;  // below comfort_min: the wet side
  a.severity = Severity::Warn;
  CHECK(thirst_verdict(a) == "95%  too wet");

  a.severity = Severity::Danger;
  CHECK(thirst_verdict(a) == "95%  too wet");

  a.value = 0.4;
  a.severity = Severity::Ok;
  CHECK(thirst_verdict(a) == "60%  happy");

  a.freshness = Freshness::TooOld;
  a.value.reset();
  a.severity = Severity::Stale;
  CHECK(thirst_verdict(a) == "no data");

  // Fresh but somehow Stale severity still reads as no data, never a percentage.
  a.freshness = Freshness::Fresh;
  a.value = 0.4;
  CHECK(thirst_verdict(a) == "no data");
}

TEST_CASE("summary text words core's HouseSummary, leaving out empty parts") {
  CHECK(summary_text(HouseSummary{21.0, 50.75, 6.0}) == "House 21.0\xC2\xB0   51% RH   PM2.5 6");
  CHECK(summary_text(HouseSummary{std::nullopt, 52.0, std::nullopt}) == "House 52% RH");
  CHECK(summary_text(HouseSummary{std::nullopt, std::nullopt, 12.0}) == "House PM2.5 12");
  CHECK(summary_text(HouseSummary{}) == "House: no data");
}

namespace {

// Every colour a theme holds as 0xRRGGBB, plus the heat palette's three.
std::vector<Rgb888> theme_colours(const theme::Theme& t) {
  const std::uint32_t packed[] = {
      t.background, t.card,         t.track,     t.wall,       t.card_stroke,  t.tab_inactive,
      t.plant_disc, t.outdoor_fill, t.no_data_a, t.no_data_b,  t.text_primary, t.text_secondary,
      t.text_muted, t.danger,       t.warn,      t.ok,         t.stale,        t.leaf,
      t.leaf_stale, t.keyline,      t.on_accent, t.badge_mark, t.pill_backing};
  std::vector<Rgb888> out;
  for (const std::uint32_t v : packed) {
    out.push_back(Rgb888{static_cast<std::uint8_t>(v >> 16U), static_cast<std::uint8_t>(v >> 8U),
                         static_cast<std::uint8_t>(v)});
  }
  out.push_back(t.heat_palette.neutral);
  out.push_back(t.heat_palette.cold);
  out.push_back(t.heat_palette.hot);
  return out;
}

// A grey (R = G = B) must come back from the panel's RGB565 as a grey: R5 and B5 expand to
// within one level of G6's. Otherwise it tints (0xDBDBDB became 222,219,222: magenta).
bool neutral_after_rgb565(Rgb888 c) {
  const Rgb888 e = from_rgb565(to_rgb565(c));
  const int hi = std::max({static_cast<int>(e.r), static_cast<int>(e.g), static_cast<int>(e.b)});
  const int lo = std::min({static_cast<int>(e.r), static_cast<int>(e.g), static_cast<int>(e.b)});
  return hi - lo <= 1;
}

int greys_in(const theme::Theme& t, bool* all_neutral) {
  int greys = 0;
  *all_neutral = true;
  for (const Rgb888 c : theme_colours(t)) {
    if (c.r == c.g && c.g == c.b) {
      ++greys;
      if (!neutral_after_rgb565(c)) *all_neutral = false;
    }
  }
  return greys;
}

}  // namespace

TEST_CASE("every grey in the light theme stays neutral on the RGB565 panel") {
  // Positive control: the check can fail, on the grey the light set used to carry.
  CHECK_FALSE(neutral_after_rgb565(Rgb888{0xDB, 0xDB, 0xDB}));
  bool neutral = false;
  CHECK(greys_in(theme::kLight, &neutral) >= 8);  // a probe that finds nothing proves nothing
  CHECK(neutral);
}

TEST_CASE("the dark theme holds no pure grey, so none is left unchecked") {
  // Dark goldens are frozen; had a dark grey drifted, it would be listed here by name, not
  // fixed. There is none: every dark surface is a tinted blue-grey, not R = G = B.
  bool neutral = false;
  CHECK(greys_in(theme::kDark, &neutral) == 0);
}

TEST_CASE("the soil rule's note: live and last night when E came from the plateau (D-086)") {
  auto note = [](const SoilRuleResult& x) { return std::string(soil_note(x).data()); };
  SoilRuleResult r;
  CHECK(note(r).empty());  // stale: nothing
  r.live = 0.14;
  r.effective = 0.14;
  CHECK(note(r).empty());  // judged on the live reading: nothing to add
  r.plateau = 0.31;
  r.effective = 0.31;
  r.from_plateau = true;
  CHECK(note(r) == "now 14%, last night 31%");
  r.watered_today = true;
  CHECK(note(r) == "now 14%, night 31%, watered");
  r.from_plateau = false;
  r.effective = 0.14;
  CHECK(note(r) == "watered today");
  r.live = 1.0;  // the widest: 100% and 100%, watered
  r.plateau = 1.0;
  r.from_plateau = true;
  CHECK(note(r) == "now 100%, night 100%, watered");
  r.from_plateau = false;
  r.live = 0.14;
  r.plateau = 0.31;
  r.watered_today = false;
  r.held = true;  // history still arriving after a reboot: the dry verdict is held
  CHECK(note(r) == "history loading");
  r.held = false;
  r.live.reset();
  r.effective.reset();
  CHECK(note(r).empty());  // stale, even with a watering
}

TEST_CASE("the feedback button's words and colours (D-086)") {
  CHECK(std::string(feedback_label(FeedbackPhase::Idle)) == "Wrong?");
  CHECK(std::string(feedback_label(FeedbackPhase::Noted)) == "Noted, undo");
  CHECK(std::string(feedback_label(FeedbackPhase::Saved)) == "Saved");
  CHECK(std::string(feedback_label(FeedbackPhase::NotSaved)) == "Not saved");
  CHECK(feedback_colour(FeedbackPhase::NotSaved) == theme::current().danger);
  CHECK(feedback_colour(FeedbackPhase::Saved) == theme::current().ok);
}
