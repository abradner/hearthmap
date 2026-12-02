// history_seed.h — filling each plant's history ring from Home Assistant's recorder at API
// connect (docs/decisions.md D-081), so the sparkline is full right after a flash or power cut.
//
// One `recorder.get_statistics` action per plant, sent one at a time through ESPHome's native
// API with `wants_response` and a `response_template` that shrinks Home Assistant's answer to one
// compact string (kSeedResponseTemplate), each bounded by a timeout. This file is the pure part:
// the request's fields, the reply's parser and the sequencing. It includes no ESPHome header and
// keeps no clock, so it is compiled and tested on a laptop (tests/test_cpp.py); the component
// sends, receives and logs.
//
// What is verified and what is not: the API side (HomeassistantActionRequest's call_id,
// wants_response and response_template, the response callback, the 32 KiB message limit) was read
// in ESPHome 2026.11.0's source; Home Assistant's side (recorder.get_statistics' fields and
// response shape, how the ESPHome integration renders response_template and wraps the result as
// {"response": ...}, that a device without "allow the device to perform Home Assistant actions"
// gets no reply at all) was read in Home Assistant 2026.11.3's source. The exchange itself has
// not been run against a live Home Assistant.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "hearthmap/config.h"

namespace esphome::hearthmap_panel {

/// Home Assistant's long-term statistics are hourly; each row seeds the two 30-minute buckets
/// of its hour with the hour's mean (core's HistoryRing::seed()).
inline constexpr std::uint32_t kSeedPeriodSeconds = 3600;

/// The action and its fixed fields. Values travel as strings (the API's HomeassistantServiceMap);
/// Home Assistant's schema for the action turns a single string into the one-element list
/// statistic_ids and types expect.
inline constexpr const char* kSeedAction = "recorder.get_statistics";
inline constexpr const char* kSeedPeriod = "hour";
inline constexpr const char* kSeedTypes = "mean";

/// Rendered by Home Assistant with the action's response as `response`
/// ({"statistics": {"<id>": [{"start": "<ISO 8601>", "end": ..., "mean": <number>}, ...]}}), in
/// strict mode. Output: "hm1" then " <start epoch>:<mean>" per row that has a mean, in Home
/// Assistant's order (oldest first). About 17 bytes a row, so a week (168 rows) is under 3 KiB;
/// ESPHome's API takes messages up to 32 KiB on the ESP32. The string is not a Python literal,
/// so Home Assistant passes it through as a string, and its integration sends
/// {"response": "<string>"} as the reply's JSON.
inline constexpr const char* kSeedResponseTemplate =
    "hm1{%- for rows in response.statistics.values() -%}"
    "{%- for r in rows -%}"
    "{%- if r.mean is defined and r.mean is not none %} "
    "{{ as_timestamp(r.start) | int }}:{{ r.mean | round(3) }}"
    "{%- endif -%}"
    "{%- endfor -%}"
    "{%- endfor -%}";

/// The request's start: the hour at or before `now` - buckets * bucket_seconds, so the hours it
/// returns cover the ring's whole window.
::hearthmap::Timestamp seed_start(::hearthmap::Timestamp now, std::size_t buckets,
                                  std::uint32_t bucket_seconds);

/// `t` as "YYYY-MM-DDTHH:MM:SS+00:00" (UTC), the form Home Assistant's datetime validator
/// accepts. Writes at most `size` bytes including the terminator; returns false if they do not
/// fit (26 are needed) or the year is outside 1970..9999.
bool format_utc(::hearthmap::Timestamp t, char* out, std::size_t size);

struct SeedRow {
  ::hearthmap::Timestamp start = 0;
  double mean = 0.0;
};

/// The outcome of parse_seed_reply().
struct SeedParse {
  bool ok = false;
  std::size_t rows = 0;         ///< rows delivered (0 when not ok)
  const char* error = nullptr;  ///< when not ok: why, for the log
};

/// Rows a reply may hold: a week of hours with room to spare. More is refused as not ours.
inline constexpr std::size_t kSeedMaxRows = 400;

namespace detail {
enum class SeedToken : std::uint8_t { Row, End, Bad };
/// The reply's "hm1" prefix, consumed from `rest`; false if absent.
bool seed_header(std::string_view& rest);
/// The next " <int>:<number>" from `rest`.
SeedToken next_seed_row(std::string_view& rest, SeedRow& row);
}  // namespace detail

/// Checks the whole of `reply` (kSeedResponseTemplate's output) first; only when every token is
/// well formed (an integer epoch, ':', a finite number, single spaces, at most kSeedMaxRows) is
/// `on_row(const SeedRow&)` called for each row, in order. A malformed reply delivers nothing.
/// No allocation: it reads `reply` in place.
template <typename F>
SeedParse parse_seed_reply(std::string_view reply, F&& on_row) {
  SeedParse result;
  std::string_view rest = reply;
  if (!detail::seed_header(rest)) {
    result.error = "not a hearthmap reply (no hm1 prefix)";
    return result;
  }
  const std::string_view body = rest;
  SeedRow row;
  std::size_t n = 0;
  for (;;) {
    const detail::SeedToken t = detail::next_seed_row(rest, row);
    if (t == detail::SeedToken::End) break;
    if (t == detail::SeedToken::Bad) {
      result.error = "malformed row";
      return result;
    }
    if (++n > kSeedMaxRows) {
      result.error = "too many rows";
      return result;
    }
  }
  rest = body;
  while (detail::next_seed_row(rest, row) == detail::SeedToken::Row) on_row(row);
  result.ok = true;
  result.rows = n;
  return result;
}

/// Sends the requests one at a time and bounds each by a timeout. Driven by the component:
/// set_connected() every loop with the API's state, step() to learn what to do, on_reply() when
/// a reply arrives. Millisecond times may wrap.
///
/// - A round starts `start_delay_ms` after the connection comes up (Home Assistant subscribes to
///   actions shortly after it connects; an action sent before that is dropped), and asks for
///   each target in order, `spacing_ms` apart.
/// - A reply (success or failure) to the request in flight ends it; the next is sent at the
///   next step() after the spacing.
/// - No reply within `timeout_ms`: step() reports TimedOut and the round ends there. Home
///   Assistant answers every action it runs, success or failure, so silence means it is not
///   running them (the device option "allow the device to perform Home Assistant actions" is
///   off, or the connection is not subscribed): asking for the rest would only wait as long
///   again for each.
/// - A reply that arrives after its timeout, or after a disconnect, is not the one in flight:
///   on_reply() returns false and it must be ignored.
/// - The connection dropping ends the round; coming up again starts a new one (it fills the
///   gap the outage left: seeding only fills missing buckets).
/// - ESPHome's API server forgets a reply callback only when its reply arrives, so each timed-out
///   request leaves one registered (a few dozen bytes); ending the round at the first timeout
///   bounds that to one per connection.
class HistorySeeder {
 public:
  struct Timing {
    std::uint32_t start_delay_ms = 15000;
    std::uint32_t timeout_ms = 20000;
    std::uint32_t spacing_ms = 250;
  };
  /// Call ids start here, far from the counters ESPHome's YAML actions use (each starts at 1),
  /// so a reply to one can never be mistaken for a reply to the other.
  static constexpr std::uint32_t kFirstCallId = 0x484D0000U;  // "HM"

  explicit HistorySeeder(std::size_t targets) : HistorySeeder(targets, Timing{}) {}
  HistorySeeder(std::size_t targets, Timing timing) : targets_(targets), timing_(timing) {}

  struct Step {
    enum class Kind : std::uint8_t {
      Idle,      ///< nothing to do now
      Send,      ///< send the request for `target` with `call_id`
      TimedOut,  ///< the request for `target` got no reply in time; the round is over
      Done,      ///< every target was asked; the round is over (reported once)
    };
    Kind kind = Kind::Idle;
    std::size_t target = 0;
    std::uint32_t call_id = 0;
  };

  void set_connected(bool connected, std::uint32_t now_ms);
  Step step(std::uint32_t now_ms);
  /// True when `call_id` is the request in flight, which is then finished.
  bool on_reply(std::uint32_t call_id, std::uint32_t now_ms);

  bool in_round() const { return round_; }
  /// Rounds started since boot.
  std::uint32_t rounds() const { return rounds_; }

 private:
  static bool reached(std::uint32_t now, std::uint32_t at) {
    return static_cast<std::int32_t>(now - at) >= 0;
  }

  std::size_t targets_;
  Timing timing_;
  bool connected_ = false;
  bool round_ = false;
  bool in_flight_ = false;
  std::size_t next_ = 0;
  std::size_t flight_target_ = 0;
  std::uint32_t flight_id_ = 0;
  std::uint32_t sent_ms_ = 0;
  std::uint32_t next_at_ms_ = 0;
  std::uint32_t next_id_ = kFirstCallId;
  std::uint32_t rounds_ = 0;
};

}  // namespace esphome::hearthmap_panel
