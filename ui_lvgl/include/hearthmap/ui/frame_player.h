// frame_player.h — pulse frames pushed by the clock, from a table of pieces checked once
// (docs/decisions.md D-082).
//
// D-058's present path checked every frame against the LVGL tree (present_check(), a walk of
// every object on the screen) before pushing it: on the panel that walk, not the push, was most
// of each present's cost. Here a piece is checked once, when it is admitted to a PresentTable
// on LVGL's thread, and stays admitted until something could have changed what the check saw:
// any LVGL invalidation touching it, or its owner moving, re-cutting or freeing it. A
// FramePlayer then pushes each admitted piece's frame for the time it runs at: the frame is
// chosen from the clock, so a late tick skips frames and never slows the animation.
//
// Threads (D-082): the table has one writer, LVGL's thread (the main loop); the player may run
// on another task. Every write to the table and every push happen under one BusLock, which the
// embedder also takes around LVGL's own flushes, so exactly one writer is on the display bus at
// a time. The player copies the table under the lock at a tick's start and checks, under the
// lock again before each push, that the table has not changed since; so once a write to the
// table returns, nothing the table pointed at before is read again, and the writer may free it.
// The lock is held for one push (one batch) at a time, never for a whole tick.
//
// Portable C++17: no LVGL, no clock, no thread. The main loop drives the same player inline on a
// single-core target and on the host.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/presenter.h"

namespace hearthmap::ui {

/// The display bus: the presenter's pushes and LVGL's flushes take it, one at a time.
class BusLock {
 public:
  virtual ~BusLock() = default;
  virtual void lock() = 0;
  virtual void unlock() = 0;
};

/// For a player driven from LVGL's own thread: nothing else can be on the bus.
class NoBusLock final : public BusLock {
 public:
  void lock() override {}
  void unlock() override {}
};

/// One rectangle of an animated tile the player may push. `px` is the piece's top-left pixel in
/// frame 0; frame k starts `k * frame_px` pixels later. A static piece (count 1, frame_ms 0) is a
/// batch's fill: pushed only with the batch it fills.
struct AnimPiece {
  std::int32_t x = 0, y = 0, w = 0, h = 0;  ///< screen px
  const std::uint16_t* px = nullptr;
  std::int32_t stride = 0;  ///< pixels per row
  std::size_t frame_px = 0;
  std::uint32_t count = 0;
  std::uint32_t frame_ms = 0;
  std::uint32_t phase_ms = 0;
  std::uint32_t cycle_ms = 0;
};

/// The frame `p` shows at `now_ms`, as the pulse layer's own clock chooses it; -1 for a piece
/// with no frames or an index outside them (never pushed). A static piece is always frame 0.
int frame_at(const AnimPiece& p, std::uint32_t now_ms);

/// Pieces pushed as one block: `parts` table slots (animated pieces and their fill) that tile
/// the bounding rectangle exactly. Planned by plan_batches().
struct AnimBatch {
  std::int32_t x = 0, y = 0, w = 0, h = 0;
  std::uint32_t first = 0;  ///< into the table's batch slot list
  std::uint32_t parts = 0;
  bool live = true;  ///< false once any of its slots is revoked
};

/// Batching limits (D-082). Pieces are batched when they change frame together and lie within
/// kMaxBatchGap of each other, the block is at most the presenter's max_block_px(), and the
/// block's pixels are at most kMaxBatchWaste times the animated pieces' own: the rest (holes
/// between the pieces) is pushed too, from a capture of what LVGL shows there.
inline constexpr std::int32_t kMaxBatchGap = 16;
inline constexpr std::uint32_t kMaxBatchWasteNum = 2;  ///< block px <= 2 x pieces' px
inline constexpr std::size_t kMaxBatchHoles = 8;

/// A rectangle, for planning.
struct PlanRect {
  std::int32_t x = 0, y = 0, w = 0, h = 0;
};

/// One planned batch: `members` (indices into plan_batches()'s input) and the `holes` between
/// them inside the bounding box (rectangles no member covers), which together tile `box`.
struct PlannedBatch {
  PlanRect box;
  std::uint32_t members[16] = {};
  std::size_t member_count = 0;
  PlanRect holes[kMaxBatchHoles];
  std::size_t hole_count = 0;
};

/// Groups `n` disjoint rectangles that change frame together (the caller groups by timing) into
/// batches within the limits above and with at most `max_holes` holes each (0: only pieces
/// whose union is their bounding box); every rectangle ends in exactly one batch, alone if
/// nothing fits with it. Writes at most `cap` batches to `out` and returns how many
/// (rectangles past `cap` batches are left out: the caller pushes them alone). At most 256
/// rectangles are planned. Pure, deterministic.
std::size_t plan_batches(const PlanRect* rects, std::size_t n, std::size_t max_px,
                         std::size_t max_holes, PlannedBatch* out, std::size_t cap);

/// The admitted pieces, in slots the writer numbers, and the batches over them.
class PresentTable {
 public:
  explicit PresentTable(BusLock& lock) : lock_(&lock) {}
  PresentTable(const PresentTable&) = delete;
  PresentTable& operator=(const PresentTable&) = delete;

  /// Sizes the table (from the memory port, on the writer's thread, before any player runs).
  /// False when the port refused; the table then admits nothing.
  bool reserve(std::size_t slots, std::size_t batches);
  std::size_t slots() const { return pieces_.size(); }
  /// Gives every buffer back and leaves the table with no slots (it admits nothing), for a
  /// writer that cannot finish setting up. Before any player is made over it.
  void release();

  // ---- the writer (LVGL's thread). Reads need no lock: it is the only writer. ----
  void publish(std::size_t slot, const AnimPiece& p);
  /// As publish(), for a piece cropped to what shows of its image (present.h, visible_rects()):
  /// LVGL's invalidations revoke it when they meet (wx, wy, ww, wh), the whole image, not only
  /// the crop, so a change to what hid the rest makes it be checked again.
  void publish(std::size_t slot, const AnimPiece& p, std::int32_t wx, std::int32_t wy,
               std::int32_t ww, std::int32_t wh);
  /// A piece whose image shows through several rectangles (what an opaque object over it
  /// leaves, present.h, visible_rects()): `parts` (1 to 1 + kMaxExtraParts, each a crop of the
  /// same frames) are pushed together, never batched with others. It is watched over (wx, wy,
  /// ww, wh), the whole image. `repaint` (at most kMaxRepaint) are rectangles of the image that
  /// must be drawn by LVGL (under the rounded corner of what covers it): the writer invalidates
  /// them with each frame (repaint()).
  static constexpr std::size_t kMaxExtraParts = 7;
  static constexpr std::size_t kMaxRepaint = 8;
  void publish_parts(std::size_t slot, const AnimPiece* parts, std::size_t n, std::int32_t wx,
                     std::int32_t wy, std::int32_t ww, std::int32_t wh, const PlanRect* repaint,
                     std::size_t nrep);
  void revoke(std::size_t slot);
  /// Revokes every piece whose watched rectangle meets (x1, y1)-(x2, y2) (inclusive), grown by
  /// `margin`, and releases parked and refused ones there. For LVGL's invalidations, which may
  /// run inside LVGL's own callbacks: something changed there.
  void revoke_area(std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2,
                   std::int32_t margin);
  /// Revokes every piece whose pushed rectangles meet the area: for LVGL's renders, which would
  /// overwrite a push landing between the render and its flush (D-082). Parked and refused
  /// pieces are not pushed, so a render leaves them as they are.
  void revoke_rendered(std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2);
  void revoke_all();
  bool published(std::size_t slot) const { return slot < on_.size() && on_[slot] != 0; }
  /// A piece wholly under an opaque object (present.h, covered_whole()) is parked at its
  /// rectangle instead of admitted: never pushed, and its frames need not be drawn at all. The
  /// player never sees it. Every revocation that would revoke a piece there (revoke(),
  /// revoke_area(), revoke_all(), publish()) unparks it, so the next frame checks it again.
  void park(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h);
  bool parked(std::size_t slot) const {
    return slot < watch_.size() && watch_[slot].state == kParked;
  }
  /// A piece partly under something, which cannot be pushed: refused until revoke_area() meets
  /// its image (or it is revoked), shown meanwhile by LVGL repainting its repaint() rectangles
  /// with each frame, without being checked again.
  void refuse(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h,
              const PlanRect* repaint, std::size_t nrep);
  bool refused(std::size_t slot) const {
    return slot < watch_.size() && watch_[slot].state == kRefused;
  }
  /// The rectangles the writer must have LVGL repaint with each frame of a refused piece, or of
  /// an admitted one in parts.
  const PlanRect* repaint(std::size_t slot, std::size_t* n) const;
  /// The extra parts of an admitted piece (0 for a whole or cropped one): never batched.
  std::size_t extra_count(std::size_t slot) const {
    return slot < extra_n_.size() ? extra_n_[slot] : 0U;
  }
  const AnimPiece& piece(std::size_t slot) const { return pieces_[slot]; }
  /// Replaces every batch: batch b's slots are slot_list[first, first + parts). Every slot must be
  /// published, and at most `batches` batches and 4 x `slots` slots (reserve()) are kept.
  void set_batches(const AnimBatch* batches, std::size_t n, const std::uint32_t* slot_list,
                   std::size_t slot_count);
  /// Bumped by every change: the writer replans batches when it moved since its last plan.
  std::uint32_t membership() const { return membership_; }

  // ---- the player, under the lock ----
  BusLock& lock() { return *lock_; }
  /// Changed by every write; read under the lock.
  std::uint32_t generation() const { return generation_; }
  const BulkBuffer<AnimPiece>& pieces() const { return pieces_; }
  const BulkBuffer<std::uint8_t>& on() const { return on_; }
  const BulkBuffer<AnimPiece>& extra_parts() const { return extra_; }
  const BulkBuffer<std::uint8_t>& extra_counts() const { return extra_n_; }
  const BulkBuffer<AnimBatch>& batches() const { return batches_; }
  std::size_t batch_capacity() const { return batches_.size(); }
  std::size_t batch_count() const { return batch_count_; }
  const BulkBuffer<std::uint32_t>& batch_slots() const { return batch_slots_; }
  std::size_t batch_slot_count() const { return batch_slot_count_; }

 private:
  void drop_batches_with(std::size_t slot);

  BusLock* lock_;
  BulkBuffer<AnimPiece> pieces_;
  BulkBuffer<std::uint8_t> on_;
  BulkBuffer<AnimBatch> batches_;
  BulkBuffer<std::uint32_t> batch_slots_;
  BulkBuffer<std::uint32_t> batch_of_;  ///< per slot: its batch + 1, 0 for none
  static constexpr std::uint8_t kAdmitted = 0, kParked = 1, kRefused = 2;
  /// Per slot, what revoke_area() judges it by, its state, and the rectangles LVGL must repaint
  /// with each frame. The writer's alone (the player never reads it): no lock.
  struct Watch {
    std::int32_t x = 0, y = 0, w = 0, h = 0;
    std::uint8_t state = kAdmitted;
    std::uint8_t nrep = 0;
    PlanRect rep[kMaxRepaint]{};
  };
  void set_watch(std::size_t slot, std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h,
                 std::uint8_t state, const PlanRect* repaint, std::size_t nrep);
  BulkBuffer<Watch> watch_;
  BulkBuffer<AnimPiece> extra_;       ///< per slot, kMaxExtraParts parts after pieces_[slot]
  BulkBuffer<std::uint8_t> extra_n_;  ///< per slot, how many of them are in use
  std::size_t batch_count_ = 0;
  std::size_t batch_slot_count_ = 0;
  std::uint32_t generation_ = 0;
  std::uint32_t membership_ = 0;
};

/// Pushes admitted pieces' frames by the clock. tick() may run on any one thread; everything it
/// reads of the table it reads under the table's lock. Its own memory is taken at construction.
class FramePlayer {
 public:
  /// Counters since construction; they wrap, so take differences (as the perf log does).
  struct Stats {
    std::uint32_t ticks = 0;
    std::uint32_t pushes = 0;  ///< present() / present_parts() calls the presenter accepted
    /// calls it refused. The piece stays admitted; the refused frame index is not asked again,
    /// and the player tries the piece's next index when the clock reaches it.
    std::uint32_t refused = 0;
    std::uint32_t frames = 0;    ///< piece frames pushed (a batch counts its animated pieces)
    std::uint32_t skipped = 0;   ///< frames the clock passed between two pushes of a piece
    std::uint32_t restarts = 0;  ///< pushes abandoned because the table changed under the tick
    std::uint32_t px = 0;        ///< pixels pushed, holes included
  };

  FramePlayer(PresentTable& table, Presenter& presenter);
  FramePlayer(const FramePlayer&) = delete;
  FramePlayer& operator=(const FramePlayer&) = delete;
  /// False when the memory port refused the player's copy of the table: tick() does nothing.
  bool ok() const { return ok_; }

  /// Pushes every piece (or batch) whose frame at `now_ms` differs from the one it last pushed.
  void tick(std::uint32_t now_ms);
  /// Safe from another thread than tick()'s: every counter has one writer, tick().
  Stats stats() const;

 private:
  bool snapshot();
  bool push_batch(std::size_t b, std::uint32_t now_ms);
  bool push_alone(std::size_t slot, std::uint32_t now_ms);

  PresentTable* table_;
  Presenter* presenter_;
  bool ok_ = false;
  std::uint32_t seen_gen_ = 0;
  bool have_ = false;
  BulkBuffer<AnimPiece> pieces_;
  BulkBuffer<std::uint8_t> on_;
  BulkBuffer<AnimBatch> batches_;
  BulkBuffer<std::uint32_t> batch_slots_;
  std::size_t batch_count_ = 0;
  BulkBuffer<std::uint8_t> in_batch_;
  BulkBuffer<std::int32_t> last_;  ///< per slot: the frame last pushed, -1 none
  /// Per slot: the address of the piece it was pushed for, as a number: that set may since have
  /// been freed, and an invalid pointer may not even be compared.
  BulkBuffer<std::uintptr_t> last_px_;
  BulkBuffer<PresentPart> parts_;
  BulkBuffer<AnimPiece> extra_;  ///< the table's extra parts, copied with the rest
  BulkBuffer<std::uint8_t> extra_n_;
  // Written by tick() alone (a relaxed load and store, no read-modify-write, as D-069's worker
  // does), read by stats() from any thread.
  std::atomic<std::uint32_t> ticks_{0}, pushes_{0}, refused_{0}, frames_{0}, skipped_{0},
      restarts_{0}, px_{0};
};

}  // namespace hearthmap::ui
