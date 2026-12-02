#include "history_seed.h"

#include <charconv>
#include <cmath>
#include <cstdio>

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

namespace detail {

bool seed_header(std::string_view& rest) {
  constexpr std::string_view kPrefix = "hm1";
  if (rest.substr(0, kPrefix.size()) != kPrefix) return false;
  rest.remove_prefix(kPrefix.size());
  return rest.empty() || rest.front() == ' ';
}

SeedToken next_seed_row(std::string_view& rest, SeedRow& row) {
  std::size_t i = 0;
  while (i < rest.size() && rest[i] == ' ') ++i;
  if (i == rest.size()) {
    rest = {};
    return SeedToken::End;
  }
  // Tokens are separated by spaces: text straight after a number ("31.25x", "5,6") is refused
  // here, at the start of the next token.
  if (i == 0) return SeedToken::Bad;
  const char* p = rest.data() + i;
  const char* end = rest.data() + rest.size();
  long long start = 0;
  auto r = std::from_chars(p, end, start);
  if (r.ec != std::errc() || r.ptr == end || *r.ptr != ':') return SeedToken::Bad;
  p = r.ptr + 1;
  double mean = 0.0;
  auto v = std::from_chars(p, end, mean);
  if (v.ec != std::errc() || !std::isfinite(mean)) return SeedToken::Bad;
  row.start = static_cast<hm::Timestamp>(start);
  row.mean = mean;
  rest.remove_prefix(static_cast<std::size_t>(v.ptr - rest.data()));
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
  in_flight_ = true;
  flight_target_ = next_++;
  flight_id_ = next_id_++;
  sent_ms_ = now_ms;
  s.kind = Step::Kind::Send;
  s.target = flight_target_;
  s.call_id = flight_id_;
  return s;
}

bool HistorySeeder::on_reply(std::uint32_t call_id, std::uint32_t now_ms) {
  if (!round_ || !in_flight_ || call_id != flight_id_) return false;
  in_flight_ = false;
  next_at_ms_ = now_ms + timing_.spacing_ms;
  return true;
}

}  // namespace esphome::hearthmap_panel
