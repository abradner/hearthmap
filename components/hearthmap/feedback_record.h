// feedback_record.h — what one press of the detail's feedback button records (D-086).
//
// The press reaches Home Assistant as two entities the component creates (`feedback: true`): an
// event whose type is the pin id, and just before it a text sensor holding this record, a
// compact line under Home Assistant's 255-character state limit:
//
//   pin=plant_basil;rule=plateau-1;verdict=ok;e=55;now=18;p=55;happy_min=40;soon=30;dry=10;watered=0
//
// - rule: core's kSoilRuleVersion under the plateau rule, "raw" under the raw one.
// - verdict: what the detail said: ok, soon (water soon), now (water now), wet (too wet), stale
//   (no data), unjudged (the soil layer is disabled).
// - e, now, p: moisture in percent of the pin's calibrated span (0 dry .. 100 wet, as the panel
//   shows it): what the pin was judged on, the live reading, last night's plateau; "-" when
//   there is none (a stale reading, no plateau, the raw rule).
// - happy_min, soon, dry: the band's dry-side edges, in the same percent: the happy range's lower
//   end as the detail shows it ("happy 40 to 90%"), and the edges the verdict was taken against,
//   below `soon` "water soon", below `dry` "water now" (with a calibrated happy_min, happy_min
//   and soon are the same); "-" when the band has no such edge.
// - watered: 1 when the rule saw a watering today.
//
// Taken when the button is pressed (what the panel was showing then), sent when the press is
// committed. Pure and host-tested (tests/test_cpp.py); no allocation.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <optional>

#include "hearthmap/config.h"
#include "hearthmap/soil_rule.h"
#include "hearthmap/view_model.h"

namespace esphome::hearthmap_panel {

/// Room for any record: the longest is under 160 characters (a 48-character pin id, the schema's
/// maximum, and every field at its widest), well under Home Assistant's 255.
inline constexpr std::size_t kFeedbackRecordCapacity = 256;

/// The record for pin `pin` from the view model the detail was drawn from. Written into `out`
/// (`cap` bytes, NUL-terminated); returns its length, or 0 when `pin` is not a pot in `config`
/// or `cap` is too small for it (nothing partial is ever returned).
inline std::size_t format_feedback_record(const hearthmap::Config& config,
                                          const hearthmap::ViewModel& vm, std::size_t pin,
                                          char* out, std::size_t cap) {
  using namespace hearthmap;
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (pin >= config.pins.size() || pin >= vm.pins.size()) return 0;
  if (primary_role(config.pins[pin].kind) != Role::Moisture) return 0;
  const PinView& pv = vm.pins[pin];
  const Assessment& a = pv.primary;
  auto pct = [](std::optional<double> fraction, char* buf, std::size_t n) {
    if (!fraction || !std::isfinite(*fraction)) {
      std::snprintf(buf, n, "-");
    } else {
      const double f = *fraction < 0.0 ? 0.0 : (*fraction > 1.0 ? 1.0 : *fraction);
      std::snprintf(buf, n, "%d", static_cast<int>(std::lround(f * 100.0)));
    }
  };
  const char* verdict = "stale";
  if (a.freshness == Freshness::Fresh && a.value) {
    if (!config.layer(Layer::Soil).enabled) {
      verdict = "unjudged";
    } else if (a.severity == Severity::Ok) {
      verdict = "ok";
    } else if (a.band && *a.value < a.band->comfort_min) {
      verdict = "wet";
    } else {
      verdict = a.severity == Severity::Danger ? "now" : "soon";
    }
  }
  std::optional<double> e;
  std::optional<double> live;
  std::optional<double> plateau;
  bool watered = false;
  if (a.freshness == Freshness::Fresh && a.value) e = 1.0 - *a.value;
  if (pv.soil) {
    live = pv.soil->live;
    plateau = pv.soil->plateau;
    watered = pv.soil->watered_today;
  } else {
    live = e;  // the raw rule judges the live reading itself
  }
  std::optional<double> happy_min;
  std::optional<double> soon;
  std::optional<double> dry;
  if (a.band) {
    happy_min = 1.0 - a.band->comfort_max;
    if (a.band->warn_above) soon = 1.0 - *a.band->warn_above;
    if (a.band->danger_above) dry = 1.0 - *a.band->danger_above;
  }
  char e_s[8], now_s[8], p_s[8], happy_s[8], soon_s[8], dry_s[8];
  pct(e, e_s, sizeof e_s);
  pct(live, now_s, sizeof now_s);
  pct(plateau, p_s, sizeof p_s);
  pct(happy_min, happy_s, sizeof happy_s);
  pct(soon, soon_s, sizeof soon_s);
  pct(dry, dry_s, sizeof dry_s);
  const char* rule = config.soil.rule == SoilRule::Plateau ? kSoilRuleVersion : "raw";
  const int n = std::snprintf(out, cap,
                              "pin=%s;rule=%s;verdict=%s;e=%s;now=%s;p=%s;happy_min=%s;soon=%s;"
                              "dry=%s;watered=%d",
                              config.pins[pin].id.c_str(), rule, verdict, e_s, now_s, p_s, happy_s,
                              soon_s, dry_s, watered ? 1 : 0);
  if (n < 0 || static_cast<std::size_t>(n) >= cap) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(n);
}

}  // namespace esphome::hearthmap_panel
