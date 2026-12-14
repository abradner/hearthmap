// feedback_record.h — what one press of the detail's feedback button records (D-086).
//
// The press reaches Home Assistant as two entities the component creates (`feedback: true`): an
// event whose type is the pin id, and a text sensor holding this record, a compact line under
// Home Assistant's 255-character state limit:
//
//   pin=plant_basil;seq=3;at=2026-12-14T15:04:05;boot=5e1f02a7;rule=plateau-1;verdict=ok;e=55;
//   now=18;p=55;happy_min=40;soon=30;dry=10;watered=0           (one line, no break)
//
// The component publishes the record, then triggers the event, in the same loop pass, but they do
// not reach Home Assistant in that order: in ESPHome 2026.11.0 the API sends an EventResponse at
// once (api_connection.h, should_send_immediately_()) while a text sensor's state waits in the
// deferred batch (batch_delay, 100 ms by default), so the event usually arrives about 100 ms
// before the record (when the event cannot be written at once it joins the batch behind the
// record instead). Nothing cheap forces the order, so the record is built to be paired, not
// ordered: every record is unique (seq), and a review pairs an event with the text row of the
// same pin that arrives within a few seconds either side of it. Unique matters on its own:
// Home Assistant records a text state only when it changes, so a repeat press with unchanged
// readings would otherwise leave an event with no new row.
//
// - seq: the number of the press since boot (1, 2, ...), counted for every press that reached
//   "Noted". A press that never produces a record has still used its number (the next record
//   skips it): one that is undone, one whose 5 s ended with Home Assistant disconnected, and one
//   whose record could not be formed. The undo tap itself and a press the debounce swallowed take
//   none. So a gap in seq is not always an undo: it is a press that sent nothing, for any of those
//   reasons.
// - at: the panel's local time of the press, to the second, "-" while its clock is not valid.
// - boot: a random 32-bit id drawn at boot, in hex, so seqs from different boots cannot be
//   confused.
// - rule: core's kSoilRuleVersion under the plateau rule, "raw" under the raw one.
// - verdict: what the detail said: ok, soon (water soon), now (water now), wet (too wet), stale
//   (no data), unjudged (the soil layer is disabled), held (a dry verdict on the live reading
//   held while the pot's history was still arriving after a reboot: e is then the live reading).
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
#include <cstdint>
#include <cstdio>
#include <optional>

#include "hearthmap/config.h"
#include "hearthmap/soil_rule.h"
#include "hearthmap/view_model.h"

namespace esphome::hearthmap_panel {

/// Room for any record: the longest is under 220 characters (a 48-character pin id, the schema's
/// maximum, and every field at its widest), under Home Assistant's 255.
inline constexpr std::size_t kFeedbackRecordCapacity = 256;

/// What makes each press's record unique (see above).
struct FeedbackStamp {
  std::uint32_t seq = 0;
  /// Local time as "YYYY-MM-DDTHH:MM:SS"; null or empty when the clock is not valid. At most its
  /// first 19 characters are written.
  const char* at = nullptr;
  std::uint32_t boot = 0;
};

/// The record for pin `pin` from the view model the detail was drawn from. Written into `out`
/// (`cap` bytes, NUL-terminated); returns its length, or 0 when `pin` is not a pot in `config`
/// or `cap` is too small for it (nothing partial is ever returned).
inline std::size_t format_feedback_record(const hearthmap::Config& config,
                                          const hearthmap::ViewModel& vm, std::size_t pin,
                                          const FeedbackStamp& stamp, char* out, std::size_t cap) {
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
    } else if (pv.soil && pv.soil->held) {
      verdict = "held";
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
  const char* at = (stamp.at != nullptr && stamp.at[0] != '\0') ? stamp.at : "-";
  const int n = std::snprintf(
      out, cap,
      "pin=%s;seq=%lu;at=%.19s;boot=%08lx;rule=%s;verdict=%s;e=%s;now=%s;p=%s;happy_min=%s;"
      "soon=%s;dry=%s;watered=%d",
      config.pins[pin].id.c_str(), static_cast<unsigned long>(stamp.seq), at,
      static_cast<unsigned long>(stamp.boot), rule, verdict, e_s, now_s, p_s, happy_s, soon_s,
      dry_s, watered ? 1 : 0);
  if (n < 0 || static_cast<std::size_t>(n) >= cap) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(n);
}

}  // namespace esphome::hearthmap_panel
