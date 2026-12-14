// soil_rule.h — the "really dry?" pilot rule (docs/decisions.md D-086, issue 48).
//
// Probes in pots that get sun read low in the afternoon, when the topsoil round the probe dries,
// and recover overnight with no water. Judged on the instantaneous reading those pots are called
// thirsty every sunny afternoon. The pilot judges a pot whose reading is on the dry side on the
// higher of its current reading and last night's plateau, P: the median of the buckets from 03:00
// to 06:30 local time, which the panel already holds (history.h); the wet side stays the live
// reading's (judge_on_effective()). An offline study over real history chose the rule and
// recommended its constants; it found far fewer afternoon false-dry flags, at the cost of
// noticing a real dry-out up to a day late.
//
// Pure: no clock, no time zone database, no allocation. Time arrives as `now` plus the morning
// windows as UTC instants (MorningWindows), which the embedder computes with its own time-zone
// rule through morning_windows() (a fixed offset on the host, the panel's time zone on the
// device), so a daylight-saving change is handled where the time zone is known.
//
// Units. History buckets hold the moisture fraction of the pin's calibrated span (1 - thirst,
// clamped to 0..1; history.h), not raw sensor values. The rule works in that fraction. Its
// watering thresholds (10 and 5 points) are in raw sensor points, the unit the calibration's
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

// The constants are the offline study's recommended values (D-086), translated to 30-minute
// buckets: the study measured on hourly means, so none is verified at this resolution, which is
// one of the things the pilot tests. Not the study's: the plateau's minimum of 4 buckets, and the
// watering's contiguity and persistence (the study's hourly statistics had no gaps to guard
// against). Not configurable: the pilot compares one rule, and a per-panel
// knob would make its feedback records incomparable. The plateau window's hours are in
// mornings.h.

/// P needs at least this many non-empty buckets in its window: 2 h of the 3.5 h window. The
/// study's statement of the rule said 3 (of 30-minute buckets), but it measured on hourly means;
/// 3 half-hour buckets is only 1.5 h, so the pilot asks for 4 (review round 1).
inline constexpr std::size_t kPlateauMinBuckets = 4;
/// P older than this (from its window's end) is not used.
inline constexpr Seconds kPlateauMaxAge = 30 * 3600;
/// A watering (shown as "watered today", never an input to E): a bucket at least this many
/// sensor points above the highest of the buckets in the kWateringLookbackSeconds before it (6
/// buckets of 30 minutes), every one of which holds a value...
inline constexpr double kWateringJumpPoints = 10.0;
inline constexpr std::uint32_t kWateringLookbackSeconds = 3 * 3600;
/// ...and whose next bucket, when it holds a value, is still at least this many points above
/// that highest (a spike that falls straight back is not water). Not from the study.
inline constexpr double kWateringPersistPoints = 5.0;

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
  /// A watering detected since local midnight. A display flag only: it does not change E.
  bool watered_today = false;
  /// E, the fraction the pot is judged on: nullopt when `live` is (the reading is stale and
  /// stays stale); `live` when there is no usable P; otherwise max(live, P). A watering raises
  /// the live reading, so max() follows it at once; nothing ever lowers E below a usable P.
  std::optional<double> effective;
  /// E came from P (P > live, and P was usable): the detail shows both.
  bool from_plateau = false;
  /// Set by the view model, not by plateau_rule(): the pot's history is still arriving
  /// (HistorySeries::pending) and its live reading alone would have called it dry (by its band,
  /// as the HUD classifies it, so also with the soil layer disabled), so that verdict is held
  /// (severity Ok, no pulse, no HUD row) until the history arrives or the wait for it ends. The
  /// reading itself is still shown.
  bool held = false;
};

/// The rule over `ring` (the pot's moisture series) at `now`. `live`: the current reading's
/// fraction, or nullopt when it is not Fresh. `span_points`: |wet - dry| of the pin's calibration,
/// the sensor points one whole fraction spans (the unit conversion above); a non-finite or
/// non-positive span detects no watering. A detached ring, or windows.count 0, gives no P.
///
/// "Watered today" is looked for in every bucket since today's local midnight up to the ring's
/// present, the bucket in progress included, and never past the bucket holding `now` (after a
/// clock correction backwards the ring's present can be ahead of it). A bucket's lookback is the
/// buckets in the kWateringLookbackSeconds before it (ring.bucket_seconds() decides how many);
/// buckets outside the window the ring holds count as empty, so a lookback reaching them is not
/// contiguous.
SoilRuleResult plateau_rule(const HistoryRing& ring, std::optional<double> live,
                            const MorningWindows& windows, Timestamp now, double span_points);

/// Re-judges a Moisture assessment on `effective` (a fraction), on the dry side only (D-086):
/// when the live reading (the assessment's value, a thirst) is drier than the band's happy range
/// (value > comfort_max), value becomes 1 - effective, but never wetter than the happy range's
/// wet end (comfort_min) and never drier than the live reading, and severity is re-classified
/// against the band exactly as assess() would (Ok when the soil layer is disabled). Returns
/// whether it changed anything: false for a live reading in or wetter than the happy range
/// (the wet side is the live reading's), and for anything but a Fresh assessment with a band.
/// Freshness, raw and band are kept.
bool judge_on_effective(const Config& config, Assessment& moisture, double effective);

}  // namespace hearthmap
