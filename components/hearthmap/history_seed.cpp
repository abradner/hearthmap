#include "history_seed.h"

#include <charconv>
#include <cmath>
#include <cstdio>

#include "readings_ingest.h"

namespace esphome::hearthmap_panel {

namespace hm = ::hearthmap;

hm::Timestamp seed_start(hm::Timestamp now, std::size_t buckets, std::uint32_t bucket_seconds) {
  const hm::Timestamp t =
      now - static_cast<hm::Timestamp>(buckets) * static_cast<hm::Timestamp>(bucket_seconds);
  const auto hour = static_cast<hm::Timestamp>(kSeedPeriodSeconds);
  const hm::Timestamp m = ((t % hour) + hour) % hour;
  return t - m;
}

bool format_utc(hm::Timestamp t, char* out, std::size_t size) {
  if (out == nullptr || size < 26 || t < 0) return false;
  // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm, proleptic Gregorian).
  const hm::Timestamp days = t / 86400;
  const hm::Timestamp secs = t % 86400;
  const hm::Timestamp z = days + 719468;
  const hm::Timestamp era = z / 146097;
  const hm::Timestamp doe = z - era * 146097;
  const hm::Timestamp yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const hm::Timestamp doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const hm::Timestamp mp = (5 * doy + 2) / 153;
  const hm::Timestamp d = doy - (153 * mp + 2) / 5 + 1;
  const hm::Timestamp m = mp < 10 ? mp + 3 : mp - 9;
  const hm::Timestamp y = yoe + era * 400 + (m <= 2 ? 1 : 0);
  if (y > 9999) return false;
  const int n =
      std::snprintf(out, size, "%04d-%02d-%02dT%02d:%02d:%02d+00:00", static_cast<int>(y),
                    static_cast<int>(m), static_cast<int>(d), static_cast<int>(secs / 3600),
                    static_cast<int>(secs % 3600 / 60), static_cast<int>(secs % 60));
  return n == 25;
}

bool build_seed_request(const char* entity, hm::Timestamp now, SeedRequest& out) {
  const hm::Timestamp start =
      seed_start(now, hm::kDefaultHistoryBuckets, hm::kDefaultHistoryBucketSeconds);
  const hm::Timestamp end = start +
                            static_cast<hm::Timestamp>(hm::kDefaultHistoryBuckets) *
                                static_cast<hm::Timestamp>(hm::kDefaultHistoryBucketSeconds) +
                            static_cast<hm::Timestamp>(kSeedPeriodSeconds);
  if (entity == nullptr || !format_utc(start, out.start, sizeof(out.start)) ||
      !format_utc(end, out.end, sizeof(out.end))) {
    return false;
  }
  out.fields = {SeedRequest::Field{"statistic_ids", entity},
                SeedRequest::Field{"start_time", out.start},
                SeedRequest::Field{"end_time", out.end}, SeedRequest::Field{"period", kSeedPeriod},
                SeedRequest::Field{"types", kSeedTypes}};
  return true;
}

void record_history(const hm::Config& config, hm::Readings& readings, hm::Timestamp now,
                    bool connected, hm::History& history) {
  if (!connected) {
    hm::advance_history(history, now);
    return;
  }
  hearthmap_device::restamp(readings, true, now);
  hm::observe_history(config, readings, now, history);
}

namespace detail {

bool seed_header(std::string_view& rest) {
  constexpr std::string_view kPrefix = "hm1";
  if (rest.substr(0, kPrefix.size()) != kPrefix) return false;
  rest.remove_prefix(kPrefix.size());
  return rest.empty() || rest.front() == ' ';
}

SeedToken next_seed_token(std::string_view& rest, SeedRow& row, std::string_view& entity) {
  if (rest.empty()) return SeedToken::End;
  if (rest.front() != ' ') return SeedToken::Bad;  // straight after a number: "31.25x", "5,6"
  rest.remove_prefix(1);
  const std::size_t len = rest.find(' ');
  const std::string_view token = rest.substr(0, len);
  if (token.empty()) return SeedToken::Bad;  // two spaces, or a trailing one
  rest.remove_prefix(token.size());
  const std::size_t colon = token.find(':');
  if (colon == std::string_view::npos) {
    // A statistic id here is an entity id: "<domain>.<object>", lower-case letters, digits and
    // underscores.
    bool dot = false;
    for (const char c : token) {
      const bool word = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      if (c == '.' && !dot) {
        dot = true;
      } else if (!word) {
        return SeedToken::Bad;
      }
    }
    if (!dot || token.front() == '.' || token.back() == '.') return SeedToken::Bad;
    entity = token;
    return SeedToken::Entity;
  }
  const char* p = token.data();
  const char* end = token.data() + token.size();
  long long start = 0;
  auto r = std::from_chars(p, end, start);
  if (r.ec != std::errc() || r.ptr != token.data() + colon) return SeedToken::Bad;
  double mean = 0.0;
  auto v = std::from_chars(r.ptr + 1, end, mean);
  if (v.ec != std::errc() || v.ptr != end || !std::isfinite(mean)) return SeedToken::Bad;
  row.start = static_cast<hm::Timestamp>(start);
  row.mean = mean;
  return SeedToken::Row;
}

}  // namespace detail

void HistorySeeder::set_connected(bool connected, std::uint32_t now_ms) {
  if (connected && !connected_) {
    round_ = true;
    in_flight_ = false;
    next_ = 0;
    next_at_ms_ = now_ms + timing_.start_delay_ms;
    ++rounds_;
  } else if (!connected && connected_) {
    round_ = false;
    in_flight_ = false;
  }
  connected_ = connected;
}

HistorySeeder::Step HistorySeeder::step(std::uint32_t now_ms) {
  Step s;
  if (!round_) return s;
  if (in_flight_) {
    if (reached(now_ms, sent_ms_ + timing_.timeout_ms)) {
      in_flight_ = false;
      round_ = false;
      s.kind = Step::Kind::TimedOut;
      s.target = flight_target_;
      s.call_id = flight_id_;
    }
    return s;
  }
  if (!reached(now_ms, next_at_ms_)) return s;
  if (next_ >= targets_) {
    round_ = false;
    s.kind = Step::Kind::Done;
    return s;
  }
  if (outstanding_count_ >= kMaxOutstanding) {
    round_ = false;
    s.kind = Step::Kind::Exhausted;
    return s;
  }
  in_flight_ = true;
  flight_target_ = next_++;
  flight_id_ = next_id_++;
  outstanding_[outstanding_count_++] = flight_id_;
  sent_ms_ = now_ms;
  s.kind = Step::Kind::Send;
  s.target = flight_target_;
  s.call_id = flight_id_;
  return s;
}

void HistorySeeder::forget(std::uint32_t call_id) {
  for (std::size_t i = 0; i < outstanding_count_; ++i) {
    if (outstanding_[i] != call_id) continue;
    outstanding_[i] = outstanding_[--outstanding_count_];
    return;
  }
}

std::optional<std::size_t> HistorySeeder::on_reply(std::uint32_t call_id, std::uint32_t now_ms) {
  forget(call_id);  // ESPHome dropped its callback
  if (!round_ || !in_flight_ || call_id != flight_id_) return std::nullopt;
  in_flight_ = false;
  next_at_ms_ = now_ms + timing_.spacing_ms;
  return flight_target_;
}

void HistorySeeder::stop() {
  if (in_flight_) forget(flight_id_);  // it was never registered
  in_flight_ = false;
  round_ = false;
}

}  // namespace esphome::hearthmap_panel
