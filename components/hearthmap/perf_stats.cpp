#include "perf_stats.h"

#include <cinttypes>
#include <cstdio>

namespace hearthmap_device {

namespace {

std::uint32_t max_u32(std::uint32_t a, std::uint32_t b) {
  return a > b ? a : b;
}

}  // namespace

void PerfStats::loop_start(std::uint32_t now_us) {
  ++w_.loops;
  if (have_loop_) w_.loop_gap_max = max_u32(w_.loop_gap_max, now_us - last_loop_us_);
  have_loop_ = true;
  last_loop_us_ = now_us;
}

void PerfStats::own_work(std::uint32_t view_us, std::uint32_t heat_us) {
  w_.own_view += view_us;
  w_.own_heat += heat_us;
  w_.own_max = max_u32(w_.own_max, view_us + heat_us);
}

void PerfStats::refresh_start(std::uint32_t now_us) {
  in_refresh_ = true;
  refresh_start_us_ = now_us;
  refresh_flushes_ = 0;
}

void PerfStats::flush_start(std::uint32_t now_us) {
  flush_start_us_ = now_us;
}

void PerfStats::flush_finish(std::uint32_t now_us, std::uint32_t px) {
  ++w_.flushes;
  ++refresh_flushes_;
  w_.flush_total += now_us - flush_start_us_;
  w_.flushed_px += px;
}

void PerfStats::refresh_ready(std::uint32_t now_us, std::uint32_t now_ms) {
  if (!in_refresh_) return;
  in_refresh_ = false;
  if (refresh_flushes_ == 0) return;  // nothing was drawn: not a refresh worth counting
  const std::uint32_t took = now_us - refresh_start_us_;
  ++w_.refreshes;
  w_.refresh_total += took;
  w_.refresh_max = max_u32(w_.refresh_max, took);
  std::uint32_t& by_cause =
      cause_tap_ ? w_.refresh_max_tap : (cause_heat_ ? w_.refresh_max_heat : w_.refresh_max_anim);
  by_cause = max_u32(by_cause, took);
  cause_tap_ = false;
  cause_heat_ = false;
  if (ack_pending_) {
    ack_pending_ = false;
    const std::uint32_t latency = now_ms - click_ms_;
    if (latency <= kAckTimeoutMs) {
      ++w_.acks;
      w_.click_to_ack_max_ms = max_u32(w_.click_to_ack_max_ms, latency);
    }
  }
}

void PerfStats::touch_read(std::uint32_t now_ms) {
  ++w_.touch_reads;
  read_pending_ = true;
  read_ms_ = now_ms;
}

void PerfStats::lvgl_pressed(std::uint32_t now_ms) {
  ++w_.presses;
  if (read_pending_) {
    read_pending_ = false;
    w_.read_to_press_max_ms = max_u32(w_.read_to_press_max_ms, now_ms - read_ms_);
  }
}

void PerfStats::lvgl_clicked(std::uint32_t now_ms) {
  ++w_.clicks;
  click_pending_ = true;
  ack_pending_ = false;
  click_ms_ = now_ms;
}

void PerfStats::events_applied(std::uint32_t now_ms, bool changed) {
  if (!click_pending_) return;
  click_pending_ = false;
  if (changed && now_ms - click_ms_ <= kAckTimeoutMs) ack_pending_ = true;
}

bool PerfStats::due(std::uint32_t now_ms) {
  if (!started_) {
    started_ = true;
    window_start_ms_ = now_ms;
    return false;
  }
  return now_ms - window_start_ms_ >= window_ms_;
}

PerfWindow PerfStats::take(std::uint32_t now_ms) {
  PerfWindow out = w_;
  out.window_ms = started_ ? now_ms - window_start_ms_ : 0;
  w_ = PerfWindow{};
  started_ = true;
  window_start_ms_ = now_ms;
  return out;
}

std::size_t PerfStats::format(const PerfWindow& w, char* out, std::size_t size) {
  if (out == nullptr || size == 0) return 0;
  const std::uint32_t secs_x10 = w.window_ms == 0 ? 1 : (w.window_ms + 50) / 100;
  // Per-second rates, from the window's length (one decimal of seconds is plenty).
  auto per_s = [secs_x10](std::uint64_t v) { return (v * 10U + secs_x10 / 2) / secs_x10; };
  // The rate divisor: whole (1, 2, 4, 8), or the 4/3 step as /1.33 (D-053's ladder).
  // Sized for any std::uint32_t the type allows ("4294967295.99" and its NUL: 14), not only the
  // ladder's steps, so no compiler can find a value it would truncate.
  char rate[16];
  const std::uint32_t r3 = w.sprite_rate3 != 0 ? w.sprite_rate3 : w.sprite_divisor * 3U;
  if (r3 % 3U == 0U) {
    std::snprintf(rate, sizeof(rate), "%" PRIu32, r3 / 3U);
  } else {
    std::snprintf(rate, sizeof(rate), "%" PRIu32 ".%02" PRIu32, r3 / 3U, (r3 % 3U) * 100U / 3U);
  }
  const int n = std::snprintf(
      out, size,
      "perf %" PRIu32 " ms: loop %" PRIu64 "/s, gap max %" PRIu32 " ms | lvgl %" PRIu32
      " refr, %" PRIu32 " ms (%" PRIu64 "%%), max %" PRIu32 " ms, flush %" PRIu32 " ms in %" PRIu32
      ", %" PRIu64 " kpx/s flushed, %" PRIu64 " kpx/s invalidated | hm view %" PRIu32
      " ms, heat %" PRIu32 " ms, max %" PRIu32 " ms | touch %" PRIu32 " read, %" PRIu32
      " press, %" PRIu32 " click, read>press max %" PRIu32 " ms, click>drawn max %" PRIu32
      " ms (%" PRIu32 ") | refresh max by cause: anim %" PRIu32 " ms, tap %" PRIu32
      " ms, heat %" PRIu32 " ms | sprites %" PRIu64 " frames/s (rate /%s), %" PRIu32
      " dropped, %" PRIu32 " not ready, %" PRIu32 " canary, %" PRIu32 " KiB, frames %" PRIu32
      " ms, prepare %" PRIu32 " ms | present %" PRIu32 " / fallback %" PRIu32 " (%s)",
      w.window_ms, per_s(w.loops), w.loop_gap_max / 1000U, w.refreshes, w.refresh_total / 1000U,
      w.window_ms == 0 ? 0 : (static_cast<std::uint64_t>(w.refresh_total) / 10U) / w.window_ms,
      w.refresh_max / 1000U, w.flush_total / 1000U, w.flushes, per_s(w.flushed_px) / 1000U,
      per_s(w.invalidated_px) / 1000U, w.own_view / 1000U, w.own_heat / 1000U, w.own_max / 1000U,
      w.touch_reads, w.presses, w.clicks, w.read_to_press_max_ms, w.click_to_ack_max_ms, w.acks,
      w.refresh_max_anim / 1000U, w.refresh_max_tap / 1000U, w.refresh_max_heat / 1000U,
      per_s(w.sprite_frames), rate, w.sprite_dropped, w.sprite_not_ready, w.sprite_canary,
      w.sprite_kib, w.sprite_frame_us / 1000U, w.sprite_prepare_us / 1000U, w.presented,
      w.present_fallbacks, w.present_block != nullptr ? w.present_block : "none");
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(n) < size ? static_cast<std::size_t>(n) : size - 1;
}

std::size_t PerfStats::format_memory(const PerfWindow& w, char* out, std::size_t size) {
  if (out == nullptr || size == 0) return 0;
  char dma[24] = "not probed";
  if (w.dma_largest_probed) std::snprintf(dma, sizeof(dma), "%" PRIu32 " KiB", w.dma_largest_kib);
  const int n = std::snprintf(
      out, size,
      "perf mem: internal %" PRIu32 " KiB (lowest %" PRIu32
      " KiB), largest DMA block %s | ui in psram %" PRIu32 " KiB, refused %" PRIu32
      " | sprite builds %s | heap probe max %" PRIu32 " us | psram free %" PRIu32
      " KiB (lowest %" PRIu32 " KiB)",
      w.internal_free_kib, w.internal_min_kib, dma, w.bulk_kib, w.bulk_refused,
      w.sprites_paused ? "paused" : "on", w.heap_probe_max_us, w.psram_free_kib, w.psram_min_kib);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(n) < size ? static_cast<std::size_t>(n) : size - 1;
}

std::size_t PerfStats::format_work(const PerfWork& w, char* out, std::size_t size) {
  if (out == nullptr || size == 0) return 0;
  const std::uint64_t pct =
      w.window_ms == 0 ? 0 : (static_cast<std::uint64_t>(w.worker_busy_us) / 10U) / w.window_ms;
  const int n = std::snprintf(out, size,
                              "perf work: worker %s, busy %" PRIu32 " ms (%" PRIu64 "%%), %" PRIu32
                              " jobs, %" PRIu32 " cancelled, stack free %" PRIu32
                              " B | sprite sets %" PRIu32 " built, %" PRIu32 " kept, %" PRIu32
                              " discarded, %" PRIu32 " stale | perf log %" PRIu32 " us",
                              w.worker != nullptr ? w.worker : "inline", w.worker_busy_us / 1000U,
                              pct, w.worker_jobs, w.worker_cancelled, w.worker_stack_free,
                              w.sets_built, w.sets_kept, w.sets_discarded, w.sets_stale, w.log_us);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<std::size_t>(n) < size ? static_cast<std::size_t>(n) : size - 1;
}

std::size_t PerfStats::format_present(const PerfPresent& p, char* out, std::size_t size) {
  if (out == nullptr || size == 0) return 0;
  const std::uint64_t push_us = p.rotate_us + p.draw_us;
  const std::uint64_t mean = p.pushes == 0 ? 0 : push_us / p.pushes;
  const int n = std::snprintf(
      out, size,
      "perf present: by %s, %" PRIu32 " pushes, %" PRIu64 " ms, mean %" PRIu64 " us, max %" PRIu32
      " us, %" PRIu64 " kpx, rotate %" PRIu64 " ms, draw %" PRIu64 " ms | checks %" PRIu32
      ", %" PRIu64 " ms | frames on main %" PRIu64 " ms | unaccounted %" PRIu32 " ms",
      p.by != nullptr ? p.by : "main", p.pushes, push_us / 1000U, mean, p.max_us, p.px / 1000U,
      p.rotate_us / 1000U, p.draw_us / 1000U, p.checks, p.check_us / 1000U, p.frames_us / 1000U,
      p.unaccounted_us / 1000U);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  std::size_t len = static_cast<std::size_t>(n) < size ? static_cast<std::size_t>(n) : size - 1;
  if (p.player && len + 1 < size) {
    const int m =
        std::snprintf(out + len, size - len,
                      " | player %" PRIu32 " ticks, %" PRIu32 " frames, %" PRIu32
                      " skipped, %" PRIu32 " refused, %" PRIu32 " restarts | admitted %" PRIu32
                      ", batches %" PRIu32 ", stack free %" PRIu32 " B | frozen %" PRIu32,
                      p.player_ticks, p.player_frames, p.player_skipped, p.player_refused,
                      p.player_restarts, p.admitted, p.batches, p.task_stack_free, p.frozen);
    if (m > 0)
      len +=
          static_cast<std::size_t>(m) < size - len ? static_cast<std::size_t>(m) : size - len - 1;
  }
  return len;
}

std::uint32_t PerfStats::unaccounted_us(const PerfWindow& w, std::uint64_t frames_us,
                                        std::uint32_t log_us) {
  const std::uint64_t window = static_cast<std::uint64_t>(w.window_ms) * 1000U;
  const std::uint64_t accounted = static_cast<std::uint64_t>(w.own_view) + w.own_heat +
                                  w.refresh_total + w.sprite_frame_us + frames_us + log_us;
  return accounted >= window ? 0U : static_cast<std::uint32_t>(window - accounted);
}

}  // namespace hearthmap_device
