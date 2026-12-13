// The present table and the frame player (docs/decisions.md D-082): pure, no LVGL.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "hearthmap/ui/frame_player.h"

using namespace hearthmap::ui;

namespace {

/// Records every push; batches as one push when `batch_px` > 0.
struct RecordingPresenter final : Presenter {
  std::size_t batch_px = 0;
  int singles = 0;
  int batches = 0;
  std::vector<std::uint16_t> first_px;  ///< the first pixel of every part pushed, in order
  bool present(int, int, const View565& tile) override {
    ++singles;
    first_px.push_back(tile.px[0]);
    return true;
  }
  bool present_parts(int, int, int, int, const PresentPart* parts, std::size_t n) override {
    if (batch_px == 0) return Presenter::present_parts(0, 0, 0, 0, parts, n);
    ++batches;
    for (std::size_t i = 0; i < n; ++i) first_px.push_back(parts[i].src.px[0]);
    return true;
  }
  std::size_t max_block_px() const override { return batch_px; }
};

/// Frames whose every pixel is (frame index + base), so a pushed frame names itself.
struct Frames {
  std::vector<std::uint16_t> px;
  Frames(int w, int h, std::uint32_t count, std::uint16_t base)
      : px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * count) {
    const std::size_t per = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    for (std::size_t i = 0; i < px.size(); ++i) {
      px[i] = static_cast<std::uint16_t>(base + i / per);
    }
  }
};

AnimPiece piece(std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h, const Frames& f,
                std::uint32_t count, std::uint32_t frame_ms, std::uint32_t phase_ms = 0) {
  AnimPiece p;
  p.x = x;
  p.y = y;
  p.w = w;
  p.h = h;
  p.px = f.px.data();
  p.stride = w;
  p.frame_px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  p.count = count;
  p.frame_ms = frame_ms;
  p.phase_ms = phase_ms;
  p.cycle_ms = count * frame_ms;
  return p;
}

std::uint64_t area(const PlanRect& r) {
  return static_cast<std::uint64_t>(r.w) * static_cast<std::uint64_t>(r.h);
}

}  // namespace

TEST_CASE("frame_at chooses the frame by the clock, wrapping, and refuses what is not there") {
  Frames f(4, 4, 48, 0);
  const AnimPiece p = piece(0, 0, 4, 4, f, 48, 33, 66);
  CHECK(frame_at(p, 0) == 2);  // the phase is two frames
  CHECK(frame_at(p, 32) == 2);
  CHECK(frame_at(p, 34) == 3);
  CHECK(frame_at(p, 1584 - 66) == 0);  // a whole cycle later
  AnimPiece fill = p;
  fill.frame_ms = 0;
  fill.count = 1;
  CHECK(frame_at(fill, 12345) == 0);
  AnimPiece none = p;
  none.count = 0;
  CHECK(frame_at(none, 0) == -1);
  AnimPiece short_set = p;
  short_set.count = 10;  // the clock asks for frames past the set's end: never pushed
  CHECK(frame_at(short_set, 40 * 33) == -1);
}

TEST_CASE("plan_batches: a row of touching pieces becomes one batch, within the presenter's size") {
  std::vector<PlanRect> row;
  for (int i = 0; i < 8; ++i) row.push_back(PlanRect{100 + 40 * i, 200, 40, 64});
  std::vector<PlannedBatch> out(16);
  CHECK(plan_batches(row.data(), row.size(), 40 * 64 * 8, 0, out.data(), out.size()) == 1);
  CHECK(out[0].member_count == 8);
  CHECK(out[0].hole_count == 0);
  CHECK(out[0].box.x == 100);
  CHECK(out[0].box.w == 320);
  // A presenter that takes four pieces' worth: two batches of four.
  CHECK(plan_batches(row.data(), row.size(), 40 * 64 * 4, 0, out.data(), out.size()) == 2);
  CHECK(out[0].member_count == 4);
  CHECK(out[1].member_count == 4);
  // A presenter that does not batch: every piece alone.
  CHECK(plan_batches(row.data(), row.size(), 0, 0, out.data(), out.size()) == 8);
  // Two rows of eight: two batches, never one with the rows' gap as holes (none allowed).
  std::vector<PlanRect> rows = row;
  for (int i = 0; i < 8; ++i) rows.push_back(PlanRect{100 + 40 * i, 280, 40, 64});
  CHECK(plan_batches(rows.data(), rows.size(), 1 << 20, 0, out.data(), out.size()) == 2);
}

TEST_CASE("plan_batches: holes are bounded by the waste factor and the gap, and tile the box") {
  std::vector<PlannedBatch> out(8);
  // Two 64 x 64 pieces 8 px apart: box 136 x 64 = 8704 px, pieces 8192: within 2x, one hole.
  const PlanRect near[] = {{0, 0, 64, 64}, {72, 0, 64, 64}};
  REQUIRE(plan_batches(near, 2, 1 << 20, kMaxBatchHoles, out.data(), out.size()) == 1);
  CHECK(out[0].hole_count == 1);
  std::uint64_t covered = area(near[0]) + area(near[1]);
  for (std::size_t h = 0; h < out[0].hole_count; ++h) covered += area(out[0].holes[h]);
  CHECK(covered == area(out[0].box));
  // Without holes allowed they stay apart.
  CHECK(plan_batches(near, 2, 1 << 20, 0, out.data(), out.size()) == 2);
  // Further apart than kMaxBatchGap: never batched, whatever the waste.
  const PlanRect far[] = {{0, 0, 64, 64}, {64 + kMaxBatchGap + 1, 0, 64, 64}};
  CHECK(plan_batches(far, 2, 1 << 20, kMaxBatchHoles, out.data(), out.size()) == 2);
  // Within the gap but the box past twice the pieces' pixels (offset diagonally): apart.
  const PlanRect diag[] = {{0, 0, 32, 32}, {40, 40, 32, 32}};  // box 72 x 72 = 5184 > 2 x 2048
  CHECK(plan_batches(diag, 2, 1 << 20, kMaxBatchHoles, out.data(), out.size()) == 2);
  // The same pair at exactly the limit (box == 2 x pieces): batched. 32x32 + 32x32 = 2048; a box
  // of 4096 = 64 x 64 means one piece at (0,0) and one at (32,32).
  const PlanRect edge[] = {{0, 0, 32, 32}, {32, 32, 32, 32}};
  CHECK(plan_batches(edge, 2, 1 << 20, kMaxBatchHoles, out.data(), out.size()) == 1);
  CHECK(kMaxBatchWasteNum == 2);
}

TEST_CASE("plan_batches: nearness is to a member, not to the batch's box") {
  // A U of three members, its box 100 x 100; a piece in the opening, inside the box but more
  // than kMaxBatchGap from every member. Holes allowed and the waste within 2x: only the
  // distance can keep it out, and it must be the distance to the members.
  const PlanRect rects[] = {{0, 0, 100, 40}, {0, 40, 30, 60}, {70, 40, 30, 60}, {48, 80, 4, 20}};
  std::vector<PlannedBatch> out(4);
  const std::size_t made = plan_batches(rects, 4, 1 << 20, kMaxBatchHoles, out.data(), out.size());
  CHECK(made == 2);
  CHECK(out[0].member_count == 3);
}

TEST_CASE("the default present_parts() refuses a block before writing any part of it") {
  // A presenter that does not batch, and takes only blocks left of x = 64: a batch reaching
  // past it must leave the panel untouched, not half written.
  struct LeftOnly final : Presenter {
    int writes = 0;
    bool present(int, int, const View565&) override {
      ++writes;
      return true;
    }
    bool accepts(int x, int, int w, int) const override { return x + w <= 64; }
  } presenter;
  Frames f(32, 8, 1, 7);
  const PresentPart parts[] = {{0, 0, View565{f.px.data(), 32, 8, 32}},
                               {32, 0, View565{f.px.data(), 32, 8, 32}},
                               {64, 0, View565{f.px.data(), 32, 8, 32}}};
  CHECK_FALSE(presenter.present_parts(0, 0, 96, 8, parts, 3));
  CHECK(presenter.writes == 0);
  CHECK(presenter.present_parts(0, 0, 64, 8, parts, 2));  // every part taken: pushed alone
  CHECK(presenter.writes == 2);
}

TEST_CASE("the player pushes each admitted piece's frame by the clock, once per frame") {
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(8, 8));
  RecordingPresenter presenter;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  Frames a(8, 8, 48, 100), b(8, 8, 24, 200);
  table.publish(0, piece(0, 0, 8, 8, a, 48, 33));
  table.publish(5, piece(64, 0, 8, 8, b, 24, 66));
  player.tick(0);
  CHECK(presenter.singles == 2);
  CHECK(presenter.first_px == std::vector<std::uint16_t>{100, 200});
  player.tick(10);  // same frames: nothing
  CHECK(presenter.singles == 2);
  player.tick(34);  // ring frame 1; the outline still at step 0
  CHECK(presenter.singles == 3);
  CHECK(presenter.first_px.back() == 101);
  // A late tick (the loop was slow) skips frames, never slows the animation.
  player.tick(34 + 33 * 5);
  REQUIRE(presenter.first_px.size() >= 4);
  CHECK(presenter.first_px[3] == 106);
  CHECK(player.stats().skipped >= 4);
  // Revoked: never pushed again.
  table.revoke(0);
  const int before = presenter.singles;
  for (std::uint32_t t = 300; t < 1600; t += 16) player.tick(t);
  for (std::size_t i = static_cast<std::size_t>(before); i < presenter.first_px.size(); ++i) {
    CHECK(presenter.first_px[i] >= 200);  // only b's frames
  }
  // A static fill piece alone is never pushed.
  Frames c(8, 8, 1, 900);
  AnimPiece fill = piece(0, 64, 8, 8, c, 1, 0);
  fill.cycle_ms = 0;
  table.publish(1, fill);
  const int n = presenter.singles;
  player.tick(2000);
  for (std::size_t i = static_cast<std::size_t>(n); i < presenter.first_px.size(); ++i) {
    CHECK(presenter.first_px[i] != 900);
  }
}

TEST_CASE("a batch goes out as one push of every member's current frame, and a revoke ends it") {
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(8, 8));
  RecordingPresenter presenter;
  presenter.batch_px = 1 << 20;
  FramePlayer player(table, presenter);
  Frames a(8, 8, 48, 100), b(8, 8, 48, 300);
  table.publish(0, piece(0, 0, 8, 8, a, 48, 33));
  table.publish(1, piece(8, 0, 8, 8, b, 48, 33, 33));
  const AnimBatch batch{0, 0, 16, 8, 0, 2, true};
  const std::uint32_t slots[] = {0, 1};
  table.set_batches(&batch, 1, slots, 2);
  player.tick(0);
  CHECK(presenter.batches == 1);
  CHECK(presenter.singles == 0);
  CHECK(presenter.first_px == std::vector<std::uint16_t>{100, 301});
  player.tick(40);
  CHECK(presenter.batches == 2);
  // A member revoked: the batch is dropped, the other member goes out alone.
  table.revoke(1);
  player.tick(80);
  CHECK(presenter.batches == 2);
  CHECK(presenter.singles == 1);
  // A batch naming a slot that is not admitted is refused whole.
  table.set_batches(&batch, 1, slots, 2);
  CHECK(table.batch_count() == 0);
}

TEST_CASE("a table change between a tick's copy and a push stops that push") {
  // The writer changes the table while the player is between its copy and a push: here the
  // presenter itself publishes, as the main loop would between two pushes on another core.
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  Frames a(8, 8, 48, 100), b(8, 8, 48, 500), c(8, 8, 48, 700);
  struct Meddling final : Presenter {
    PresentTable* table = nullptr;
    AnimPiece replacement;
    int calls = 0;
    std::vector<std::uint16_t> seen;
    bool present(int, int, const View565& tile) override {
      ++calls;
      seen.push_back(tile.px[0]);
      if (calls == 1) table->publish(1, replacement);  // slot 1's old frames are gone now
      return true;
    }
  } presenter;
  presenter.table = &table;
  presenter.replacement = piece(8, 0, 8, 8, c, 48, 33);
  FramePlayer player(table, presenter);
  table.publish(0, piece(0, 0, 8, 8, a, 48, 33));
  table.publish(1, piece(8, 0, 8, 8, b, 48, 33));
  player.tick(0);
  // Slot 0 pushed; slot 1's old frames (500) never: the tick copied the table again and pushed
  // the replacement (700).
  REQUIRE(presenter.seen.size() == 2);
  CHECK(presenter.seen[0] == 100);
  CHECK(presenter.seen[1] == 700);
  CHECK(player.stats().restarts == 1);
}

TEST_CASE("after release() the player pushes nothing it copied before, ticked between or not") {
  // A theme switch (D-084): revoke_all(), the Screen destroyed with its frames, and the new
  // Screen's start_table() refused, which release()s the table. The player is kept across
  // Screens, so its next copy must hold nothing, whether or not it ticked between the revoke and
  // the release (the inline player, from loop(), never does: review of PR 54).
  for (const bool between : {false, true}) {
    CAPTURE(between);
    NoBusLock lock;
    PresentTable table(lock);
    REQUIRE(table.reserve(4, 4));
    RecordingPresenter presenter;
    FramePlayer player(table, presenter);
    REQUIRE(player.ok());
    Frames a(8, 8, 2, 100);
    table.publish(0, piece(0, 0, 8, 8, a, 2, 10));
    player.tick(0);
    CHECK(presenter.singles == 1);
    table.revoke_all();
    if (between) player.tick(5);
    table.release();
    for (auto& p : a.px) p = 0xDEAD;  // the old Screen's frames, freed
    player.tick(10);
    player.tick(20);
    CHECK(presenter.singles == 1);
    // A later Screen's table: the same player pushes its pieces, and only those.
    REQUIRE(table.reserve(4, 4));
    Frames b(8, 8, 2, 300);
    table.publish(1, piece(8, 0, 8, 8, b, 2, 10));
    player.tick(30);
    CHECK(presenter.singles == 2);
    CHECK(presenter.first_px.back() == 301);
  }
}

TEST_CASE("a table set up smaller, with no tick between, leaves nothing past its end to push") {
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(8, 8));
  RecordingPresenter presenter;
  presenter.batch_px = 1 << 20;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  Frames a(8, 8, 2, 100), b(8, 8, 2, 200), c(8, 8, 2, 400);
  table.publish(6, piece(0, 0, 8, 8, a, 2, 10));
  table.publish(4, piece(16, 0, 8, 8, b, 2, 10));
  table.publish(5, piece(24, 0, 8, 8, c, 2, 10));
  const AnimBatch batch{16, 0, 16, 8, 0, 2, true};
  const std::uint32_t slots[] = {4, 5};
  table.set_batches(&batch, 1, slots, 2);
  player.tick(0);
  CHECK(presenter.singles == 1);
  CHECK(presenter.batches == 1);
  table.revoke_all();
  REQUIRE(table.reserve(4, 4));  // slots 4 to 7 are gone, and nothing was republished
  player.tick(10);
  player.tick(20);
  CHECK(presenter.singles == 1);
  CHECK(presenter.batches == 1);
}

TEST_CASE("a piece published after revoke_all() is new to the player, at the same address too") {
  // A new Screen's frame set may land at the old one's address with other pixels (a theme
  // switch): the player must not take it for the piece whose frame it last pushed there.
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  RecordingPresenter presenter;
  FramePlayer player(table, presenter);
  Frames a(8, 8, 2, 100);
  table.publish(0, piece(0, 0, 8, 8, a, 2, 10));
  player.tick(0);
  CHECK(presenter.singles == 1);
  table.revoke_all();
  for (auto& p : a.px) p = static_cast<std::uint16_t>(p + 50);  // other pixels, same address
  table.publish(0, piece(0, 0, 8, 8, a, 2, 10));
  player.tick(5);  // the same frame index as last pushed
  CHECK(presenter.singles == 2);
  CHECK(presenter.first_px.back() == 150);
}

TEST_CASE("a table that grows past the player's copy is read only as far as the player holds") {
  // The player is sized from the first table and kept across Screens (D-084); a later table
  // with more slots must never make it index past its own buffers (AddressSanitizer would
  // report it), and pieces it cannot hold are not pushed by it.
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  RecordingPresenter presenter;
  presenter.batch_px = 1 << 20;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  CHECK(player.slots() == 4);
  REQUIRE(table.reserve(16, 16));
  std::vector<std::unique_ptr<Frames>> frames;
  for (std::uint32_t s = 0; s < 16; ++s) {
    frames.push_back(std::make_unique<Frames>(8, 8, 2, static_cast<std::uint16_t>(1000 + 10 * s)));
    table.publish(s, piece(static_cast<std::int32_t>(8 * s), 0, 8, 8, *frames.back(), 2, 10));
  }
  // Batches: one inside the player's slots, one reaching past them, one wholly past them.
  const AnimBatch batches[] = {
      {0, 0, 16, 8, 0, 2, true}, {24, 0, 16, 8, 2, 2, true}, {96, 0, 16, 8, 4, 2, true}};
  const std::uint32_t list[] = {0, 1, 3, 4, 12, 13};
  table.set_batches(batches, 3, list, 6);
  REQUIRE(table.batch_count() == 3);
  player.tick(0);
  CHECK(presenter.batches == 1);  // slots 0 and 1
  CHECK(presenter.singles == 2);  // slots 2 and 3, alone; nothing at slot 4 or past it
  for (const std::uint16_t v : presenter.first_px) CHECK(v < 1040);
}

namespace {

/// Set on the player's thread only: the gate below holds back that thread, never the writer.
thread_local bool t_is_player = false;

/// The bus, as the panel has it: a real mutex. Plus a gate for the test's hand-off: once armed
/// (by the presenter, inside a push), the player thread's next lock() waits, before taking the
/// mutex, until the writer opens it. So the writer takes the bus between two pushes of one tick,
/// every time it is asked to, with no timing luck. The waits are bounded and counted.
struct GatedBusLock final : BusLock {
  std::mutex m;
  std::mutex gm;
  std::condition_variable cv;
  bool armed = false;  // guarded by gm
  bool open = false;   // guarded by gm
  std::atomic<int> gate_timeouts{0};
  void lock() override {
    if (t_is_player) {
      std::unique_lock<std::mutex> g(gm);
      if (armed) {
        if (!cv.wait_for(g, std::chrono::seconds(10), [this] { return open; })) ++gate_timeouts;
        armed = false;
        open = false;
      }
    }
    m.lock();
  }
  void unlock() override { m.unlock(); }
  void arm() {
    const std::lock_guard<std::mutex> g(gm);
    armed = true;
    open = false;
  }
  void release() {
    {
      const std::lock_guard<std::mutex> g(gm);
      open = true;
    }
    cv.notify_all();
  }
};

/// Checks every pixel it is given against its frame's own value: a push from freed (poisoned)
/// or half-written frames fails. When `interleave` is set and it pushes the piece at x = 0
/// (slot 0, pushed first in a tick), it arms the bus gate and tells the writer it is mid-tick.
struct CheckingPresenter final : Presenter {
  GatedBusLock* gate = nullptr;
  std::atomic<bool> interleave{false};
  std::atomic<bool> mid_tick{false};
  std::atomic<int> pushes{0};
  std::atomic<int> bad{0};
  bool present(int x, int, const View565& tile) override {
    const std::uint16_t want = tile.px[0];
    if (want == 0xDEAD) ++bad;
    for (int y = 0; y < tile.h; ++y) {
      for (int xx = 0; xx < tile.w; ++xx) {
        if (tile.px[y * tile.stride + xx] != want) ++bad;
      }
    }
    ++pushes;
    if (x == 0 && gate != nullptr && interleave.exchange(false)) {
      gate->arm();  // the player's next lock() (its push of slot 1) waits for the writer
      mid_tick.store(true);
    }
    // Hold the bus a while, as a real push does, so the writer queues on the lock and changes
    // the table between two pushes of one tick: the window a stale copy would be read in.
    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(30);
    while (std::chrono::steady_clock::now() < until) {
    }
    return true;
  }
};

}  // namespace

TEST_CASE("worker: the player on a second thread never pushes a freed or half-written piece") {
  // The main loop republishes slots with new frame sets and poisons and frees the old ones as
  // soon as publish() returns, while the player ticks on its own thread. Every push must read a
  // live, whole frame. ThreadSanitizer runs this in CI (the worker:* cases).
  //
  // Even rounds force the case the generation re-check exists for: the player has copied the
  // table and pushed slot 0 in this tick; the gate then holds it before its push of slot 1 while
  // the writer replaces slot 1 and poisons the old frames. The re-check must refuse the stale
  // copy and the tick start again (a restart), pushing the replacement. Odd rounds churn slots 2
  // and 3 (and revoke them) without waiting, so other publishes land wherever they land.
  GatedBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  CheckingPresenter presenter;
  presenter.gate = &lock;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  constexpr int kRounds = 3000;
  constexpr int kForced = kRounds / 2;
  std::vector<std::unique_ptr<Frames>> live(4);
  for (std::size_t slot = 0; slot < 2; ++slot) {
    live[slot] = std::make_unique<Frames>(16, 16, 8, static_cast<std::uint16_t>(60000 + slot * 8));
    table.publish(slot, piece(static_cast<std::int32_t>(slot) * 16, 0, 16, 16, *live[slot], 8, 33));
  }
  std::atomic<bool> stop{false};
  std::atomic<std::uint32_t> clock{0};
  std::thread presenter_task([&] {
    t_is_player = true;
    while (!stop.load()) {
      player.tick(clock.load());
      std::this_thread::yield();
    }
  });
  auto replace = [&](std::size_t slot, int round) {
    auto next = std::make_unique<Frames>(16, 16, 8, static_cast<std::uint16_t>(round * 8));
    table.publish(slot, piece(static_cast<std::int32_t>(slot) * 16, 0, 16, 16, *next, 8, 33));
    for (auto& p : live[slot]->px) p = 0xDEAD;  // freed: whatever reads it now sees poison
    live[slot] = std::move(next);
  };
  int timeouts = 0;
  int forced = 0;
  for (int round = 0; round < kRounds; ++round) {
    if (round % 2 == 0) {
      // The clock moves a whole frame (33 ms), so slots 0 and 1 are both due in the next tick;
      // slot 0 goes first and arms the gate.
      presenter.interleave.store(true);
      clock.store(clock.load() + 33);
      const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      bool mid = false;
      while (!(mid = presenter.mid_tick.exchange(false))) {
        if (std::chrono::steady_clock::now() > give_up) break;
        std::this_thread::yield();
      }
      if (!mid) {
        ++timeouts;
        presenter.interleave.store(false);
        lock.release();
        continue;
      }
      replace(1, round);  // the player is inside the tick, its copy of slot 1 now stale
      ++forced;
      lock.release();
    } else {
      const std::size_t slot = 2 + static_cast<std::size_t>(round / 2) % 2;
      if (live[slot]) {
        replace(slot, round);
      } else {
        live[slot] = std::make_unique<Frames>(16, 16, 8, static_cast<std::uint16_t>(round * 8));
        table.publish(slot,
                      piece(static_cast<std::int32_t>(slot) * 16, 0, 16, 16, *live[slot], 8, 33));
      }
      if (round % 7 == 0) table.revoke(5 - slot);  // the other churned slot
      clock.store(clock.load() + 11);
    }
  }
  stop.store(true);
  presenter_task.join();
  const FramePlayer::Stats st = player.stats();
  MESSAGE("forced " << forced << ", pushes " << presenter.pushes.load() << ", restarts "
                    << st.restarts << ", refused " << st.refused);
  CHECK(timeouts == 0);
  CHECK(lock.gate_timeouts.load() == 0);
  CHECK(forced == kForced);  // every even round replaced slot 1 between two pushes of one tick
  // Each forced replacement was caught by the generation re-check: the tick started again. (A
  // refusal is the presenter's, not the re-check's: this presenter takes everything.)
  CHECK(st.restarts >= static_cast<std::uint32_t>(kForced));
  CHECK(st.refused == 0);
  CHECK(presenter.pushes.load() >= 2 * kForced);
  CHECK(presenter.bad.load() == 0);
}

TEST_CASE("worker: a table revoked and released between two of the player's locks pushes nothing") {
  // The presenter task's half of the theme switch (D-084): the player on its own thread; the
  // main loop runs revoke_all() and the refused Screen's release() while the player is held
  // off the bus (at its next lock(), wherever in a tick that falls), so it never copies the
  // table between them. The old frames are poisoned once released. ThreadSanitizer in CI.
  struct HoldingLock final : BusLock {
    std::mutex m;
    std::mutex hm;
    std::condition_variable cv;
    bool held = false;  // guarded by hm
    void lock() override {
      if (t_is_player) {
        std::unique_lock<std::mutex> g(hm);
        cv.wait(g, [this] { return !held; });
      }
      m.lock();
    }
    void unlock() override { m.unlock(); }
    void hold(bool on) {
      {
        const std::lock_guard<std::mutex> g(hm);
        held = on;
      }
      cv.notify_all();
    }
  } lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  CheckingPresenter presenter;
  FramePlayer player(table, presenter);
  REQUIRE(player.ok());
  auto frames = std::make_unique<Frames>(16, 16, 2, 60000);
  table.publish(0, piece(0, 0, 16, 16, *frames, 2, 10));
  std::atomic<bool> stop{false};
  std::atomic<std::uint32_t> clock{0};
  std::atomic<std::uint32_t> ticks{0};
  std::thread presenter_task([&] {
    t_is_player = true;
    while (!stop.load()) {
      player.tick(clock.load());
      ticks.fetch_add(1);
      std::this_thread::yield();
    }
  });
  auto wait_for = [](auto&& done) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done() && std::chrono::steady_clock::now() < give_up) std::this_thread::yield();
    return done();
  };
  REQUIRE(wait_for([&] { return presenter.pushes.load() >= 1; }));
  lock.hold(true);
  table.revoke_all();
  table.release();
  for (auto& p : frames->px) p = 0xDEAD;
  const int pushed = presenter.pushes.load();
  lock.hold(false);
  // Every frame change from here would push the old piece if the player still held it.
  for (std::uint32_t t = 10; t <= 200; t += 10) {
    const std::uint32_t seen = ticks.load();
    clock.store(t);
    CHECK(wait_for([&] { return ticks.load() >= seen + 2; }));
  }
  stop.store(true);
  presenter_task.join();
  CHECK(presenter.pushes.load() == pushed);
  CHECK(presenter.bad.load() == 0);
}

TEST_CASE("a frozen piece is never pushed; any revocation over it, or thaw_frozen(), thaws it") {
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  RecordingPresenter presenter;
  FramePlayer player(table, presenter);
  Frames a(8, 8, 48, 100);
  table.publish(0, piece(0, 0, 8, 8, a, 48, 33));
  table.freeze(0, 0, 0, 8, 8);  // admitted, then frozen: revoked first
  CHECK(table.frozen(0));
  CHECK_FALSE(table.published(0));
  player.tick(0);
  CHECK(presenter.singles == 0);  // the player never sees a frozen piece
  PlanRect where;
  REQUIRE(table.watched(0, &where));
  CHECK(where.w == 8);
  table.revoke_area(100, 100, 120, 120, 0);  // elsewhere: still frozen
  CHECK(table.frozen(0));
  table.revoke_rendered(0, 0, 7, 7);  // a render over it (its own repaint): still frozen
  CHECK(table.frozen(0));
  table.revoke_area(7, 7, 20, 20, 0);  // a change over one pixel of it
  CHECK_FALSE(table.frozen(0));
  CHECK_FALSE(table.watched(0, &where));  // nothing now: neither admitted, frozen nor refused
  table.freeze(0, 0, 0, 8, 8);
  table.revoke(0);
  CHECK_FALSE(table.frozen(0));
  table.freeze(0, 0, 0, 8, 8);
  table.revoke_all();
  CHECK_FALSE(table.frozen(0));
  table.freeze(0, 0, 0, 8, 8);
  table.publish(0, piece(0, 0, 8, 8, a, 48, 33));
  CHECK_FALSE(table.frozen(0));
  CHECK(table.published(0));
  // thaw_frozen() (the overlay closed) thaws frozen pieces only: admitted and refused stay.
  table.freeze(1, 16, 0, 8, 8);
  table.refuse(2, 32, 0, 8, 8);
  table.thaw_frozen();
  CHECK_FALSE(table.frozen(1));
  CHECK(table.published(0));
  CHECK(table.refused(2));
}

TEST_CASE(
    "a refused piece is not pushed; renders leave it refused and a change over it releases it") {
  NoBusLock lock;
  PresentTable table(lock);
  REQUIRE(table.reserve(4, 4));
  RecordingPresenter presenter;
  FramePlayer player(table, presenter);
  Frames a(16, 16, 48, 100);
  table.publish(1, piece(32, 0, 16, 16, a, 48, 33));
  table.refuse(1, 32, 0, 16, 16);
  CHECK(table.refused(1));
  CHECK_FALSE(table.published(1));
  player.tick(0);
  CHECK(presenter.singles == 0);
  table.revoke_rendered(32, 0, 47, 15);  // its own repaint being drawn: still refused
  CHECK(table.refused(1));
  table.revoke_area(40, 4, 41, 5, 0);  // a change over it: checked again
  CHECK_FALSE(table.refused(1));
  // A render revokes an admitted piece it meets (a push could land under it, D-082).
  table.publish(1, piece(32, 0, 16, 16, a, 48, 33));
  table.revoke_rendered(100, 100, 120, 120);
  CHECK(table.published(1));
  table.revoke_rendered(47, 15, 60, 60);
  CHECK_FALSE(table.published(1));
}
