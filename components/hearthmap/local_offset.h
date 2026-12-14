// local_offset.h — the panel's time zone as core's soil rule needs it (docs/decisions.md D-086).
//
// Core's morning_windows() takes the time zone as a callable: the offset of local time from UTC
// in force at a UTC instant. ESPHome 2026.11.0 answers "what are the local fields at instant t"
// (ESPTime::from_epoch_local(), which applies the configured POSIX zone, daylight saving
// included); this header turns those fields into the offset. Pure and host-tested
// (tests/test_cpp.py); the component supplies the fields.
#pragma once

#include <cstdint>

namespace esphome::hearthmap_panel {

/// Days from 1970-01-01 to the civil date (proleptic Gregorian), any year.
constexpr std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
  y -= m <= 2 ? 1 : 0;
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const auto yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

/// The offset of local time from UTC at the UTC instant `utc`, given the local date and time
/// there (month 1..12, day 1..31). A field out of range gives 0 (no offset) rather than a guess
/// that would move the plateau window by days.
constexpr std::int32_t utc_offset_from_local_fields(std::int64_t utc, int year, int month, int day,
                                                    int hour, int minute, int second) {
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 ||
      minute > 59 || second < 0 || second > 60) {
    return 0;
  }
  const std::int64_t local =
      days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400 +
      hour * 3600 + minute * 60 + second;
  const std::int64_t offset = local - utc;
  // Real zones lie within -12 h .. +14 h; anything else is a broken conversion.
  if (offset < -16 * 3600 || offset > 16 * 3600) return 0;
  return static_cast<std::int32_t>(offset);
}

}  // namespace esphome::hearthmap_panel
