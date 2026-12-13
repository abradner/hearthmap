// soil_rule.h — the "really dry?" pilot rule (docs/decisions.md D-086, issue 48).
//
// Probes in pots that get sun read low in the afternoon, when the topsoil round the probe dries,
// and recover overnight with no water. Judged on the instantaneous reading those pots are called
// thirsty every sunny afternoon. The pilot judges a pot on the higher of its current reading and
// last night's plateau, P: the median of the buckets from 03:00 to 06:30 local time, which the
// panel already holds (history.h). An offline study over real history chose the rule and every
// constant below; it found far fewer afternoon false-dry flags, at the cost of noticing a real
// dry-out up to a day late.
//
// Pure: no clock, no time zone database, no allocation. Time arrives as `now` plus the morning
// windows as UTC instants (MorningWindows), which the embedder computes with its own time-zone
// rule through morning_windows() (a fixed offset on the host, the panel's time zone on the
// device), so a daylight-saving change is handled where the time zone is known.
//
// Units. History buckets hold the moisture fraction of the pin's calibrated span (1 - thirst,
// clamped to 0..1; history.h), not raw sensor values. The rule works in that fraction. Its
// thresholds (10 and 3 points) are the study's, in raw sensor points, the unit the calibration's
// dry and wet are written in; they are converted with the pin's span: points / |wet - dry|. So a
// pot calibrated 0..50 needs a 0.2 rise for a watering, one calibrated 0..100 a 0.1 rise. Where a
// reading lies beyond the calibrated span it is clamped before it is stored, so a jump that
// starts below dry or ends above wet counts only its part inside the span.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "hearthmap/config.h"
#include "hearthmap/history.h"
#include "hearthmap/mornings.h"
#include "hearthmap/severity.h"

namespace hearthmap {

/// The rule's version, carried by the feedback record so the pilot's review knows which rule a
/// press judged. Change it whenever any constant or branch below changes.
inline constexpr const char* kSoilRuleVersion = "plateau-1";

// The constants are the offline study's (D-086), except kWateringMinLookback, which is this
// implementation's guard (the study read hourly statistics with no gaps to guard against). Not
// configurable: the pilot compares one rule, and a per-panel knob would make its feedback records
// incomparable. The plateau window's hours are in mornings.h.

/// P needs at least this many non-empty buckets in its window.
inline constexpr std::size_t kPlateauMinBuckets = 3;
/// P older than this (from its window's end) is not used.
inline constexpr Seconds kPlateauMaxAge = 30 * 3600;
/// A watering: a bucket at least this many sensor points above the highest of the buckets in
/// the kWateringLookbackSeconds before it (6 buckets of 30 minutes).
inline constexpr double kWateringJumpPoints = 10.0;
inline constexpr std::uint32_t kWateringLookbackSeconds = 3 * 3600;
/// ...of which at least this many hold a value: a reading returning from a gap is not compared
/// with one or two stray buckets. Not from the study: this implementation's choice.
inline constexpr std::size_t kWateringMinLookback = 3;
/// A watering is confirmed when the next P is at least this many points above the P before it;
/// a watering the next P does not confirm is forgotten.
inline constexpr double kWateringConfirmPoints = 3.0;

/// What the rule found for one pot at `now`. Fractions are of the calibrated span (0 dry, 1 wet).
struct SoilRuleResult {
  /// The current reading's fraction (1 - thirst), when the reading is Fresh.
  std::optional<double> live;
  /// Last night's plateau, when one is usable: from one of the two latest windows (the newer one
  /// unless it has fewer than kPlateauMinBuckets non-empty buckets), no older than
  /// kPlateauMaxAge.
  std::optional<double> plateau;
  /// The end of P's window (P is valid from then); meaningful when `plateau` is.
  Timestamp plateau_from = 0;
  /// A watering was detected at or after the start of P's window (P no longer describes the pot).
  bool watering_after_plateau = false;
  /// A watering detected since local midnight that the next P did not reject.
  bool watered_today = false;
  /// E, the fraction the pot is judged on: nullopt when `live` is (the reading is stale and
  /// stays stale); `live` when there is no usable P or a watering came after it; otherwise
  /// max(live, P).
  std::optional<double> effective;
  /// E came from P (P > live, and P was usable): the detail shows both.
  bool from_plateau = false;
};

/// The rule over `ring` (the pot's moisture series) at `now`. `live`: the current reading's
/// fraction, or nullopt when it is not Fresh. `span_points`: |wet - dry| of the pin's calibration,
/// the sensor points one whole fraction spans (the unit conversion above); a non-finite or
/// non-positive span detects no watering. A detached ring, or windows.count 0, gives no P.
///
/// Waterings are looked for in every bucket from the older window's start to the ring's
/// present, the bucket in progress included (a watering clears E at once). A bucket's
/// lookback is the buckets in the kWateringLookbackSeconds before it (ring.bucket_seconds()
/// decides how many); buckets outside the window the ring holds count as empty.
/// A watering inside the newer window, before its P exists, is unconfirmed and marks today; one
/// before the newer window's start (and so before its P) is confirmed when that P exceeds the
/// older window's P by kWateringConfirmPoints, forgotten when it does not, and kept when the
/// older window has no P to compare with.
SoilRuleResult plateau_rule(const HistoryRing& ring, std::optional<double> live,
                            const MorningWindows& windows, Timestamp now, double span_points);

/// Turns a Moisture assessment into one judged on `effective` (a fraction): value = 1 -
/// effective, and severity re-classified against the assessment's band exactly as assess()
/// would (Ok when the soil layer is disabled). Only a Fresh assessment with a band changes;
/// freshness, raw and band are kept.
void judge_on_effective(const Config& config, Assessment& moisture, double effective);

}  // namespace hearthmap
