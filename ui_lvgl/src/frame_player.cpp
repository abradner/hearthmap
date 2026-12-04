#include "hearthmap/ui/frame_player.h"

#include <algorithm>

namespace hearthmap::ui {

namespace {

std::uint64_t area(const PlanRect& r) {
  return static_cast<std::uint64_t>(r.w) * static_cast<std::uint64_t>(r.h);
}

PlanRect join(const PlanRect& a, const PlanRect& b) {
  const std::int32_t x1 = std::min(a.x, b.x), y1 = std::min(a.y, b.y);
  const std::int32_t x2 = std::max(a.x + a.w, b.x + b.w), y2 = std::max(a.y + a.h, b.y + b.h);
  return PlanRect{x1, y1, x2 - x1, y2 - y1};
}

bool meets(const PlanRect& a, const PlanRect& b) {
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

// Pixels between two rectangles along the axis they are apart on (0 when they touch or overlap).
// The zero is typed: std::int32_t is `long` on the panel's toolchain, and the list must agree.
std::int32_t gap(const PlanRect& a, const PlanRect& b) {
  constexpr std::int32_t kZero = 0;
  const std::int32_t gx = std::max({kZero, b.x - (a.x + a.w), a.x - (b.x + b.w)});
  const std::int32_t gy = std::max({kZero, b.y - (a.y + a.h), a.y - (b.y + b.h)});
  return std::max(gx, gy);
}

// `r` less `b`, into `out` (up to four rectangles).
std::size_t subtract(const PlanRect& r, const PlanRect& b, PlanRect* out) {
  if (!meets(r, b)) {
    out[0] = r;
    return 1;
  }
  const std::int32_t ix1 = std::max(r.x, b.x), iy1 = std::max(r.y, b.y);
  const std::int32_t ix2 = std::min(r.x + r.w, b.x + b.w), iy2 = std::min(r.y + r.h, b.y + b.h);
  std::size_t n = 0;
  if (r.y < iy1) out[n++] = PlanRect{r.x, r.y, r.w, iy1 - r.y};
  if (iy2 < r.y + r.h) out[n++] = PlanRect{r.x, iy2, r.w, r.y + r.h - iy2};
  if (r.x < ix1) out[n++] = PlanRect{r.x, iy1, ix1 - r.x, iy2 - iy1};
  if (ix2 < r.x + r.w) out[n++] = PlanRect{ix2, iy1, r.x + r.w - ix2, iy2 - iy1};
  return n;
}

// The holes of `box` less `members`; false when they would be more than kMaxBatchHoles.
bool holes_of(const PlanRect& box, const PlanRect* rects, const std::uint32_t* members,
              std::size_t count, PlannedBatch& out) {
  constexpr std::size_t kWork = 4 * kMaxBatchHoles + 4;
  PlanRect cur[kWork], next[kWork], part[4];
  std::size_t n = 1;
  cur[0] = box;
  for (std::size_t m = 0; m < count; ++m) {
    std::size_t k = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t p = subtract(cur[i], rects[members[m]], part);
      if (k + p > kWork) return false;
      for (std::size_t q = 0; q < p; ++q) next[k++] = part[q];
    }
    std::copy(next, next + k, cur);
    n = k;
  }
  if (n > kMaxBatchHoles) return false;
  std::copy(cur, cur + n, out.holes);
  out.hole_count = n;
  return true;
}

// Whether `b` can take rectangle `r` (index `ri`) within the limits; `trial` gets the result.
bool try_join(const PlannedBatch& b, const PlanRect* rects, std::uint32_t ri, std::size_t max_px,
              std::size_t max_holes, std::uint64_t member_px, PlannedBatch& trial) {
  const PlanRect& r = rects[ri];
  constexpr std::size_t kMaxMembers = sizeof(b.members) / sizeof(b.members[0]);
  if (b.member_count >= kMaxMembers) return false;
  // Near one of its members, not near the batch's box: a U-shaped batch's box covers its
  // opening, however far the opening's middle is from every member.
  std::int32_t nearest = gap(rects[b.members[0]], r);
  for (std::size_t m = 1; m < b.member_count; ++m) {
    nearest = std::min(nearest, gap(rects[b.members[m]], r));
  }
  if (nearest > kMaxBatchGap) return false;
  const PlanRect box = join(b.box, r);
  if (area(box) > max_px) return false;
  if (area(box) > kMaxBatchWasteNum * (member_px + area(r))) return false;
  trial = b;
  trial.box = box;
  trial.members[trial.member_count++] = ri;
  return holes_of(box, rects, trial.members, trial.member_count, trial) &&
         trial.hole_count <= max_holes;
}

}  // namespace

int frame_at(const AnimPiece& p, std::uint32_t now_ms) {
  if (p.px == nullptr || p.count == 0) return -1;
  if (p.frame_ms == 0) return 0;  // static: a batch's fill
  if (p.cycle_ms == 0) return -1;
  const std::uint32_t i = ((now_ms + p.phase_ms) % p.cycle_ms) / p.frame_ms;
  return i < p.count ? static_cast<int>(i) : -1;
}

std::size_t plan_batches(const PlanRect* rects, std::size_t n, std::size_t max_px,
                         std::size_t max_holes, PlannedBatch* out, std::size_t cap) {
  // Top to bottom, left to right, so a row of neighbours meets its batch in order.
  std::uint32_t order[256];
  const std::size_t count = std::min<std::size_t>(n, sizeof(order) / sizeof(order[0]));
  for (std::size_t i = 0; i < count; ++i) order[i] = static_cast<std::uint32_t>(i);
  std::sort(order, order + count, [rects](std::uint32_t a, std::uint32_t b) {
    return rects[a].y != rects[b].y ? rects[a].y < rects[b].y : rects[a].x < rects[b].x;
  });
  std::uint64_t member_px[256] = {};
  std::size_t made = 0;
  PlannedBatch trial;
  for (std::size_t k = 0; k < count; ++k) {
    const std::uint32_t ri = order[k];
    bool placed = false;
    if (max_px > 0) {
      for (std::size_t b = 0; b < made && !placed; ++b) {
        if (try_join(out[b], rects, ri, max_px, max_holes, member_px[b], trial)) {
          out[b] = trial;
          member_px[b] += area(rects[ri]);
          placed = true;
        }
      }
    }
    if (placed) continue;
    if (made >= cap) continue;  // left out: pushed alone by the caller
    PlannedBatch& b = out[made];
    b = PlannedBatch{};
    b.box = rects[ri];
    b.members[0] = ri;
    b.member_count = 1;
    b.hole_count = 0;
    member_px[made] = area(rects[ri]);
    ++made;
  }
  return made;
}

// ---- PresentTable -----------------------------------------------------------------------------

namespace {
struct Locked {
  BusLock& l;
  explicit Locked(BusLock& lock) : l(lock) { l.lock(); }
  ~Locked() { l.unlock(); }
  Locked(const Locked&) = delete;
  Locked& operator=(const Locked&) = delete;
};
}  // namespace

bool PresentTable::reserve(std::size_t slots, std::size_t batches) {
  const Locked hold(*lock_);
  ++generation_;
  ++membership_;
  batch_count_ = 0;
  batch_slot_count_ = 0;
  if (!pieces_.resize(slots) || !on_.assign(slots, 0) || !batch_of_.assign(slots, 0) ||
      !batches_.resize(batches) || !batch_slots_.resize(slots) || !watch_.assign(slots, Watch{}) ||
      !extra_.resize(slots * kMaxExtraParts) || !extra_n_.assign(slots, 0)) {
    watch_.release();
    extra_.release();
    extra_n_.release();
    pieces_.release();
    on_.release();
    batch_of_.release();
    batches_.release();
    batch_slots_.release();
    return false;
  }
  return true;
}

void PresentTable::release() {
  const Locked hold(*lock_);
  pieces_.release();
  on_.release();
  batch_of_.release();
  batches_.release();
  batch_slots_.release();
  watch_.release();
  extra_.release();
  extra_n_.release();
  batch_count_ = 0;
  batch_slot_count_ = 0;
  ++generation_;
  ++membership_;
}

void PresentTable::drop_batches_with(std::size_t slot) {
  const std::uint32_t b = batch_of_[slot];
  if (b == 0) return;
  AnimBatch& batch = batches_[b - 1U];
  batch.live = false;
  for (std::uint32_t i = 0; i < batch.parts; ++i) batch_of_[batch_slots_[batch.first + i]] = 0;
}

void PresentTable::publish(std::size_t slot, const AnimPiece& p) {
  publish_parts(slot, &p, 1, p.x, p.y, p.w, p.h, nullptr, 0);
}

void PresentTable::publish(std::size_t slot, const AnimPiece& p, std::int32_t wx, std::int32_t wy,
                           std::int32_t ww, std::int32_t wh) {
  publish_parts(slot, &p, 1, wx, wy, ww, wh, nullptr, 0);
}

void PresentTable::publish_parts(std::size_t slot, const AnimPiece* parts, std::size_t n,
                                 std::int32_t wx, std::int32_t wy, std::int32_t ww, std::int32_t wh,
                                 const PlanRect* repaint, std::size_t nrep) {
  if (slot >= pieces_.size() || n == 0 || n > 1 + kMaxExtraParts || nrep > kMaxRepaint) return;
  set_watch(slot, wx, wy, ww, wh, kAdmitted, repaint, nrep);
  const Locked hold(*lock_);
  drop_batches_with(slot);
  pieces_[slot] = parts[0];
  for (std::size_t i = 1; i < n; ++i) extra_[slot * kMaxExtraParts + i - 1] = parts[i];
  extra_n_[slot] = static_cast<std::uint8_t>(n - 1);
  on_[slot] = 1;
  ++generation_;
  ++membership_;
}

void PresentTable::set_watch(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w,
                             std::int32_t h, std::uint8_t state, const PlanRect* repaint,
                             std::size_t nrep) {
  Watch& wt = watch_[slot];
  wt.x = x;
  wt.y = y;
  wt.w = w;
  wt.h = h;
  wt.state = state;
  wt.nrep = static_cast<std::uint8_t>(nrep);
  for (std::size_t i = 0; i < nrep; ++i) wt.rep[i] = repaint[i];
}

void PresentTable::park(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w,
                        std::int32_t h) {
  if (slot >= watch_.size()) return;
  revoke(slot);
  set_watch(slot, x, y, w, h, kParked, nullptr, 0);
}

void PresentTable::refuse(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w,
                          std::int32_t h, const PlanRect* repaint, std::size_t nrep) {
  if (slot >= watch_.size() || nrep > kMaxRepaint) return;
  revoke(slot);
  set_watch(slot, x, y, w, h, kRefused, repaint, nrep);
}

const PlanRect* PresentTable::repaint(std::size_t slot, std::size_t* n) const {
  if (slot >= watch_.size()) {
    *n = 0;
    return nullptr;
  }
  *n = watch_[slot].nrep;
  return watch_[slot].rep;
}

void PresentTable::revoke(std::size_t slot) {
  if (slot < watch_.size()) {
    watch_[slot].state = kAdmitted;
    watch_[slot].nrep = 0;
  }
  if (slot >= on_.size() || on_[slot] == 0) return;
  const Locked hold(*lock_);
  drop_batches_with(slot);
  on_[slot] = 0;
  ++generation_;
  ++membership_;
}

namespace {
bool meets_rect(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h, std::int32_t x1,
                std::int32_t y1, std::int32_t x2, std::int32_t y2) {
  return x <= x2 && x1 < x + w && y <= y2 && y1 < y + h;
}
}  // namespace

void PresentTable::revoke_area(std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2,
                               std::int32_t margin) {
  x1 -= margin;
  y1 -= margin;
  x2 += margin;
  y2 += margin;
  // Each slot is judged by its watched rectangle (the writer's alone, read without the lock):
  // the piece, or for a piece admitted in parts or cropped, the whole image, so a change to what
  // hid the rest (the card closing) revokes it too. Parked and refused pieces are released the
  // same way: anything that changes over them may uncover them.
  auto meets = [&](const Watch& w) { return meets_rect(w.x, w.y, w.w, w.h, x1, y1, x2, y2); };
  bool any = false;
  for (std::size_t s = 0; s < on_.size(); ++s) {
    Watch& w = watch_[s];
    if (w.state != kAdmitted && meets(w)) {
      w.state = kAdmitted;
      w.nrep = 0;
    }
    any = any || (on_[s] != 0 && meets(w));
  }
  if (!any) return;  // the common case (a pin, a label): no lock taken
  const Locked hold(*lock_);
  for (std::size_t s = 0; s < on_.size(); ++s) {
    if (on_[s] != 0 && meets(watch_[s])) {
      drop_batches_with(s);
      on_[s] = 0;
      watch_[s].nrep = 0;
    }
  }
  ++generation_;
  ++membership_;
}

void PresentTable::revoke_rendered(std::int32_t x1, std::int32_t y1, std::int32_t x2,
                                   std::int32_t y2) {
  // What the player pushes, only: a render elsewhere in a piece's image (its repaint rectangles,
  // under what hides the rest) cannot overwrite a push.
  auto pushed_meets = [&](std::size_t s) {
    const AnimPiece& p = pieces_[s];
    if (meets_rect(p.x, p.y, p.w, p.h, x1, y1, x2, y2)) return true;
    for (std::size_t i = 0; i < extra_n_[s]; ++i) {
      const AnimPiece& e = extra_[s * kMaxExtraParts + i];
      if (meets_rect(e.x, e.y, e.w, e.h, x1, y1, x2, y2)) return true;
    }
    return false;
  };
  bool any = false;
  for (std::size_t s = 0; s < on_.size() && !any; ++s) any = on_[s] != 0 && pushed_meets(s);
  if (!any) return;
  const Locked hold(*lock_);
  for (std::size_t s = 0; s < on_.size(); ++s) {
    if (on_[s] != 0 && pushed_meets(s)) {
      drop_batches_with(s);
      on_[s] = 0;
      watch_[s].nrep = 0;
    }
  }
  ++generation_;
  ++membership_;
}

void PresentTable::revoke_all() {
  for (Watch& w : watch_) {
    w.state = kAdmitted;
    w.nrep = 0;
  }
  const Locked hold(*lock_);
  for (std::size_t s = 0; s < on_.size(); ++s) {
    on_[s] = 0;
    batch_of_[s] = 0;
  }
  batch_count_ = 0;
  batch_slot_count_ = 0;
  ++generation_;
  ++membership_;
}

void PresentTable::set_batches(const AnimBatch* batches, std::size_t n,
                               const std::uint32_t* slot_list, std::size_t slot_count) {
  const Locked hold(*lock_);
  for (std::size_t s = 0; s < batch_of_.size(); ++s) batch_of_[s] = 0;
  batch_count_ = 0;
  batch_slot_count_ = 0;
  for (std::size_t b = 0; b < n && batch_count_ < batches_.size(); ++b) {
    const AnimBatch& in = batches[b];
    bool ok = in.parts > 0 && in.first + in.parts <= slot_count &&
              batch_slot_count_ + in.parts <= batch_slots_.size();
    for (std::uint32_t i = 0; ok && i < in.parts; ++i) {
      const std::uint32_t s = slot_list[in.first + i];
      ok = s < on_.size() && on_[s] != 0 && batch_of_[s] == 0;
    }
    if (!ok) continue;
    AnimBatch& out = batches_[batch_count_];
    out = in;
    out.first = static_cast<std::uint32_t>(batch_slot_count_);
    out.live = true;
    for (std::uint32_t i = 0; i < in.parts; ++i) {
      const std::uint32_t s = slot_list[in.first + i];
      batch_slots_[batch_slot_count_++] = s;
      batch_of_[s] = static_cast<std::uint32_t>(batch_count_ + 1U);
    }
    ++batch_count_;
  }
  ++generation_;  // membership is unchanged: the same pieces, grouped anew
}

// ---- FramePlayer ------------------------------------------------------------------------------

namespace {
void bump(std::atomic<std::uint32_t>& c, std::uint32_t by = 1) {
  c.store(c.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
}
}  // namespace

FramePlayer::FramePlayer(PresentTable& table, Presenter& presenter)
    : table_(&table), presenter_(&presenter) {
  const std::size_t slots = table.slots();
  const std::size_t parts = slots + kMaxBatchHoles * table.batch_capacity();
  ok_ = slots > 0 && pieces_.resize(slots) && on_.assign(slots, 0) &&
        batches_.resize(table.batch_capacity()) && batch_slots_.resize(slots) &&
        in_batch_.assign(slots, 0) && last_.assign(slots, -1) && last_px_.assign(slots, 0U) &&
        parts_.resize(parts) && extra_.resize(slots * PresentTable::kMaxExtraParts) &&
        extra_n_.assign(slots, 0);
}

FramePlayer::Stats FramePlayer::stats() const {
  Stats s;
  s.ticks = ticks_.load(std::memory_order_relaxed);
  s.pushes = pushes_.load(std::memory_order_relaxed);
  s.refused = refused_.load(std::memory_order_relaxed);
  s.frames = frames_.load(std::memory_order_relaxed);
  s.skipped = skipped_.load(std::memory_order_relaxed);
  s.restarts = restarts_.load(std::memory_order_relaxed);
  s.px = px_.load(std::memory_order_relaxed);
  return s;
}

bool FramePlayer::snapshot() {
  // Under the lock: a consistent copy of the table, never one half-written.
  const Locked hold(table_->lock());
  const std::uint32_t gen = table_->generation();
  if (have_ && gen == seen_gen_) return true;
  const std::size_t slots = std::min(pieces_.size(), table_->pieces().size());
  for (std::size_t s = 0; s < slots; ++s) {
    on_[s] = table_->on()[s];
    pieces_[s] = table_->pieces()[s];
    extra_n_[s] = on_[s] != 0 ? table_->extra_counts()[s] : 0U;
    for (std::size_t i = 0; i < extra_n_[s]; ++i) {
      const std::size_t at = s * PresentTable::kMaxExtraParts + i;
      extra_[at] = table_->extra_parts()[at];
    }
    in_batch_[s] = 0;
    // A slot that now holds another piece (or none) starts again: its next frame is pushed.
    const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(pieces_[s].px);
    if (on_[s] == 0 || last_px_[s] != at) {
      last_[s] = -1;
      last_px_[s] = on_[s] != 0 ? at : 0U;
    }
  }
  batch_count_ = std::min(table_->batch_count(), batches_.size());
  const std::size_t nslots = std::min(table_->batch_slot_count(), batch_slots_.size());
  for (std::size_t i = 0; i < nslots; ++i) batch_slots_[i] = table_->batch_slots()[i];
  for (std::size_t b = 0; b < batch_count_; ++b) {
    batches_[b] = table_->batches()[b];
    if (!batches_[b].live || batches_[b].first + batches_[b].parts > nslots) {
      batches_[b].live = false;
      continue;
    }
    for (std::uint32_t i = 0; i < batches_[b].parts; ++i) {
      in_batch_[batch_slots_[batches_[b].first + i]] = 1;
    }
  }
  seen_gen_ = gen;
  have_ = true;
  return true;
}

void FramePlayer::tick(std::uint32_t now_ms) {
  if (!ok_) return;
  bump(ticks_);
  // At most a few restarts a tick: the writer changing the table on every push would otherwise
  // keep the player here; it simply tries again next tick.
  for (int attempt = 0; attempt < 3; ++attempt) {
    snapshot();
    bool restarted = false;
    for (std::size_t b = 0; b < batch_count_ && !restarted; ++b) {
      if (batches_[b].live) restarted = !push_batch(b, now_ms);
    }
    for (std::size_t s = 0; s < pieces_.size() && !restarted; ++s) {
      if (on_[s] != 0 && in_batch_[s] == 0 && pieces_[s].frame_ms != 0) {
        restarted = !push_alone(s, now_ms);
      }
    }
    if (!restarted) return;
    bump(restarts_);
  }
}

namespace {
// Frames the clock passed between two pushes of a piece, less the one pushed now.
std::uint32_t passed(const AnimPiece& p, int last, int now) {
  if (last < 0 || p.count == 0) return 0;
  const auto c = static_cast<int>(p.count);
  const int d = ((now - last) % c + c) % c;
  return d > 1 ? static_cast<std::uint32_t>(d - 1) : 0U;
}
View565 frame_view(const AnimPiece& p, int index) {
  return View565{p.px + static_cast<std::size_t>(index) * p.frame_px, p.w, p.h, p.stride};
}
}  // namespace

bool FramePlayer::push_alone(std::size_t slot, std::uint32_t now_ms) {
  const AnimPiece& p = pieces_[slot];
  const int index = frame_at(p, now_ms);
  if (index < 0 || index == last_[slot]) return true;
  const Locked hold(table_->lock());
  if (table_->generation() != seen_gen_) return false;  // changed since the copy: start again
  bool ok = presenter_->present(p.x, p.y, frame_view(p, index));
  std::uint32_t px = static_cast<std::uint32_t>(p.w * p.h);
  // A piece shown through several rectangles: the rest of them, the same frame, under the same
  // hold (together they are at most the piece's own pixels).
  for (std::size_t i = 0; ok && i < extra_n_[slot]; ++i) {
    const AnimPiece& e = extra_[slot * PresentTable::kMaxExtraParts + i];
    ok = presenter_->present(e.x, e.y, frame_view(e, index));
    px += static_cast<std::uint32_t>(e.w * e.h);
  }
  if (ok) {
    bump(pushes_);
    bump(frames_);
    bump(skipped_, passed(p, last_[slot], index));
    bump(px_, px);
  } else {
    bump(refused_);
  }
  // Refused or not, this frame is done: a refusing presenter is not asked again every tick.
  last_[slot] = index;
  return true;
}

bool FramePlayer::push_batch(std::size_t b, std::uint32_t now_ms) {
  const AnimBatch& batch = batches_[b];
  bool due = false;
  for (std::uint32_t i = 0; i < batch.parts; ++i) {
    const std::uint32_t s = batch_slots_[batch.first + i];
    if (pieces_[s].frame_ms == 0) continue;  // fill
    const int index = frame_at(pieces_[s], now_ms);
    if (index < 0) return true;  // a member with no frame now: the batch waits
    due = due || index != last_[s];
  }
  if (!due) return true;
  const Locked hold(table_->lock());
  if (table_->generation() != seen_gen_) return false;
  // The views are formed only once the copy is known current: before the check a member's
  // pointer may name a set the writer has since freed, and even offsetting it is not allowed.
  // The cost under the lock is an index and an offset per member (at most parts_.size()).
  std::size_t n = 0;
  std::uint32_t animated = 0;
  for (std::uint32_t i = 0; i < batch.parts && n < parts_.size(); ++i) {
    const std::uint32_t s = batch_slots_[batch.first + i];
    const AnimPiece& p = pieces_[s];
    const int index = frame_at(p, now_ms);
    parts_[n++] = PresentPart{p.x, p.y, frame_view(p, index)};
    animated += p.frame_ms != 0 ? 1U : 0U;
  }
  const bool ok = presenter_->present_parts(batch.x, batch.y, batch.w, batch.h, parts_.data(), n);
  if (ok) {
    bump(pushes_);
    bump(frames_, animated);
    bump(px_, static_cast<std::uint32_t>(batch.w * batch.h));
  } else {
    bump(refused_);
  }
  for (std::uint32_t i = 0; i < batch.parts; ++i) {
    const std::uint32_t s = batch_slots_[batch.first + i];
    if (pieces_[s].frame_ms == 0) continue;
    const int index = frame_at(pieces_[s], now_ms);
    if (ok) bump(skipped_, passed(pieces_[s], last_[s], index));
    last_[s] = index;
  }
  return true;
}

}  // namespace hearthmap::ui
