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

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "hearthmap/config.h"
#include "hearthmap/history.h"
#include "hearthmap/readings.h"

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

/// Rows the template keeps: the newest, so a reply is bounded whatever Home Assistant returns
/// (a week of hours is 168, and the request spans one hour more). The template below spells the
/// same number; test_cpp.py checks they agree.
inline constexpr std::size_t kSeedTemplateRows = 170;

/// Rendered by Home Assistant with the action's response as `response`
/// ({"statistics": {"<id>": [{"start": "<ISO 8601>", "end": ..., "mean": <number>}, ...]}}), in
/// strict mode. Output: "hm1", then " <statistic id>" and " <start epoch>:<mean>" for each of
/// the newest kSeedTemplateRows rows that has a mean, in Home Assistant's order (oldest first);
/// just "hm1" when there are no statistics. Tokens are separated by single spaces. About 17
/// bytes a row, so at most about 3 KiB; ESPHome's API takes messages up to 32 KiB on the ESP32.
/// The string is not a Python literal, so Home Assistant passes it through as a string, and its
/// integration sends {"response": "<string>"} as the reply's JSON.
inline constexpr const char* kSeedResponseTemplate =
    "hm1{%- for id, rows in response.statistics.items() %} {{ id }}"
    "{%- for r in rows[-170:] -%}"
    "{%- if r.mean is defined and r.mean is not none %} "
    "{{ as_timestamp(r.start) | int }}:{{ r.mean | round(3) }}"
    "{%- endif -%}"
    "{%- endfor -%}"
    "{%- endfor -%}";

/// The request's start: the hour at or before `now` - buckets * bucket_seconds, so the hours it
/// returns cover the ring's whole window.
::hearthmap::Timestamp seed_start(::hearthmap::Timestamp now, std::size_t buckets,
                                  std::uint32_t bucket_seconds);

/// Everything one request carries, so a test can pin it (R-005: one constant action, the
/// config's own entity id, constant strings and two times). The component copies it into
/// ESPHome's HomeassistantActionRequest field by field. Values point into this object or at
/// constants: it must outlive the send, and it is not copyable.
struct SeedRequest {
  struct Field {
    const char* key = nullptr;
    const char* value = nullptr;
  };
  SeedRequest() = default;
  SeedRequest(const SeedRequest&) = delete;
  SeedRequest& operator=(const SeedRequest&) = delete;
  const char* action = kSeedAction;
  const char* response_template = kSeedResponseTemplate;
  std::array<Field, 5> fields{};
  char start[32] = {};
  char end[32] = {};
};

/// Fills `out` for `entity` at `now`: statistic_ids, start_time (seed_start() of the default
/// window), end_time (start + the window + one hour, so a wrong clock cannot ask for more),
/// period, types. False when the times cannot be written (a clock outside 1970..9999): then
/// nothing must be sent.
bool build_seed_request(const char* entity, ::hearthmap::Timestamp now, SeedRequest& out);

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
  std::string_view entity;      ///< the statistic id the reply names; empty for "hm1" alone
  const char* error = nullptr;  ///< when not ok: why, for the log
};

/// Rows a reply may hold: the template's bound with room to spare. More is refused.
inline constexpr std::size_t kSeedMaxRows = 400;

namespace detail {
enum class SeedToken : std::uint8_t { Row, Entity, End, Bad };
/// The reply's "hm1" prefix, consumed from `rest`; false if absent or run into a token.
bool seed_header(std::string_view& rest);
/// The next token from `rest`: exactly one space, then either "<int>:<finite number>" (a Row,
/// into `row`) or an entity id ("<domain>.<object>" of [a-z0-9_]; an Entity, into `entity`). Two
/// spaces, a trailing space, or a malformed row: Bad.
SeedToken next_seed_token(std::string_view& rest, SeedRow& row, std::string_view& entity);
}  // namespace detail

/// Checks the whole of `reply` (kSeedResponseTemplate's output) first: "hm1", optionally one
/// statistic id, then rows, single spaces between tokens, at most kSeedMaxRows. Only when all of
/// it is well formed is `on_row(const SeedRow&)` called for each row, in order; a malformed
/// reply delivers nothing. No allocation: it reads `reply` in place (`entity` points into it).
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
  std::string_view entity;
  std::size_t n = 0;
  bool first = true;
  for (;; first = false) {
    const detail::SeedToken t = detail::next_seed_token(rest, row, entity);
    if (t == detail::SeedToken::End) break;
    if (t == detail::SeedToken::Bad || (t == detail::SeedToken::Entity && !first)) {
      result.error = "malformed reply";
      return result;
    }
    if (t == detail::SeedToken::Entity) {
      result.entity = entity;
    } else if (++n > kSeedMaxRows) {
      result.error = "too many rows";
      return result;
    }
  }
  rest = body;
  for (;;) {
    const detail::SeedToken t = detail::next_seed_token(rest, row, entity);
    if (t == detail::SeedToken::End) break;
    if (t == detail::SeedToken::Row) on_row(row);
  }
  result.ok = true;
  result.rows = n;
  return result;
}

/// Live history (D-081): while the Home Assistant connection is up, re-stamp the readings as
/// the screen does (ruling R8) and observe every plant; while it is down, only advance the
/// rings. A reading inside its stale_after keeps looking fresh after a disconnect, so observing
/// it would record the outage as a flat line, and a seed fills only missing buckets: advancing
/// leaves the outage as a gap the next connection's seed fills.
void record_history(const ::hearthmap::Config& config, ::hearthmap::Readings& readings,
                    ::hearthmap::Timestamp now, bool connected, ::hearthmap::History& history);

/// Sends the requests one at a time and bounds each by a timeout. Driven by the component:
/// set_connected() every loop with the API's state, step() to learn what to do, on_reply() when
/// a reply arrives. Millisecond times may wrap.
///
/// - A round starts `start_delay_ms` after the connection comes up (Home Assistant subscribes to
///   actions shortly after it connects; an action sent before that is dropped), and asks for
///   each target in order, `spacing_ms` apart.
/// - A reply (success or failure) to the request in flight ends it; the next is sent at the
///   next step() after the spacing.
/// - No reply within `timeout_ms`: step() reports TimedOut and the round ends there. Silence
///   usually means Home Assistant is not running the panel's actions (the device option "Allow
///   the device to perform Home Assistant actions" is off, or the action went out before it
///   subscribed), or the action failed without a reply: asking for the rest would likely wait as
///   long again for each.
/// - A request that cannot be built is not sent: stop() ends the round at once.
/// - A reply that arrives after its timeout, or after a disconnect, is not the one in flight:
///   on_reply() returns nullopt and it must be ignored.
/// - The connection dropping ends the round; coming up again starts a new one (it fills the
///   gap the outage left: seeding only fills missing buckets).
/// - Every request gets a fresh call id. Home Assistant can still deliver a slow request's reply
///   after a reconnect (its ESPHome client object survives the reconnect and sends on the new
///   connection), so a reused id would let a late reply be taken for a newer request.
/// - ESPHome's API server forgets a reply callback only when a reply with its call id arrives
///   (api_server.cpp, handle_action_response); not on a timeout, a disconnect, or an action it
///   dropped because Home Assistant had not subscribed yet. Every unanswered request therefore
///   leaves one registered. The seeder counts them and never lets more than kMaxOutstanding
///   wait: with that many, a round sends nothing and ends at once (Step::Kind::Exhausted). A late
///   reply frees its registration. Rounds end at their first timeout, so this takes at least
///   kMaxOutstanding connections in which Home Assistant ran none of the panel's actions.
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
  /// Unanswered requests (each a reply callback ESPHome keeps for good) the seeder allows.
  static constexpr std::size_t kMaxOutstanding = 4;

  explicit HistorySeeder(std::size_t targets) : HistorySeeder(targets, Timing{}) {}
  HistorySeeder(std::size_t targets, Timing timing) : targets_(targets), timing_(timing) {}

  struct Step {
    enum class Kind : std::uint8_t {
      Idle,       ///< nothing to do now
      Send,       ///< send the request for `target` with `call_id`
      TimedOut,   ///< the request for `target` got no reply in time; the round is over
      Done,       ///< every target was asked; the round is over (reported once)
      Exhausted,  ///< kMaxOutstanding requests wait unanswered; nothing is sent this round
    };
    Kind kind = Kind::Idle;
    std::size_t target = 0;
    std::uint32_t call_id = 0;  ///< Send: a fresh id; register a reply callback for it first
  };

  void set_connected(bool connected, std::uint32_t now_ms);
  Step step(std::uint32_t now_ms);
  /// A reply arrived for `call_id` (ESPHome has now dropped its callback). The target of the
  /// request in flight when it is that request, which is then finished; else nullopt (late, or
  /// stray): ignore it.
  std::optional<std::size_t> on_reply(std::uint32_t call_id, std::uint32_t now_ms);
  /// The request just stepped could not be built and was not sent: end the round now, without
  /// waiting for a reply that cannot come, and forget a callback registration it asked for.
  void stop();

  bool in_round() const { return round_; }
  /// Requests sent and not answered (their callbacks still registered in ESPHome).
  std::size_t outstanding() const { return outstanding_count_; }
  /// Rounds started since boot.
  std::uint32_t rounds() const { return rounds_; }

 private:
  void forget(std::uint32_t call_id);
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
  std::array<std::uint32_t, kMaxOutstanding> outstanding_{};  ///< registered, not answered
  std::size_t outstanding_count_ = 0;
};

/// The longest a pot's dry verdict waits for its history after boot, counted from the API's
/// first connection (D-086).
inline constexpr std::uint32_t kSeedHoldMs = 3U * 60U * 1000U;

/// Whether pots' dry verdicts are still held for their history after boot (D-086,
/// HistorySeries::pending): held from boot when `holding` (the plateau rule with seeding on),
/// until the first seeding round is over (answered, timed out, exhausted, stopped or cut by a
/// disconnect) or kSeedHoldMs after the API first connected, whichever comes first. A series'
/// own reply ends its hold earlier (the component clears that series' flag). It never holds
/// again: a later reconnect's seed fills gaps, and the pots have been judged meanwhile.
class SeedHold {
 public:
  explicit SeedHold(bool holding = false) : holding_(holding) {}
  /// Every loop: `connected`, the API's state; `round_over`, the first round has ended. True on
  /// the one pass the hold ends.
  bool update(bool connected, bool round_over, std::uint32_t now_ms) {
    if (!holding_) return false;
    if (connected && !started_) {
      started_ = true;
      since_ms_ = now_ms;
    }
    if (round_over || (started_ && static_cast<std::uint32_t>(now_ms - since_ms_) >= kSeedHoldMs)) {
      holding_ = false;
      return true;
    }
    return false;
  }
  bool holding() const { return holding_; }

 private:
  bool holding_;
  bool started_ = false;
  std::uint32_t since_ms_ = 0;
};

}  // namespace esphome::hearthmap_panel
