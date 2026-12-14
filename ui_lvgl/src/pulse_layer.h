// pulse_layer.h — danger rings and room outlines as pre-rendered opaque sprites (D-053, D-085).
//
// Every pulse is shown by opaque RGB565 lv_images over the map, above the pins. Rings are drawn
// by the pieces of a fixed cut: at construction the ring tiles of every pin (each the ring's
// whole reach) are cut into disjoint rectangles, each inside or outside every tile, so no pixel
// belongs to two pieces and a piece's frames are stored once (D-085). A piece needs frames while
// a pulsing ring's tile holds it. Outlines are drawn by the cells of a kCellPx grid that some
// room's stroke passes through, one tile per cell whichever rooms share it, so outline tiles
// never overlap one another and each can be presented (D-058). Frames are
// composed by us, never drawn by LVGL: the scene under a piece or cell is captured through LVGL's
// own renderer (render_area(): once with the pins, once without), and every frame of its
// cycle is composed from those captures once, in prepare_step(), and kept (RAM for CPU, D-053).
// Animating is then only pointing the descriptor at the next frame: no arithmetic per
// frame. After a change under a piece its frames are recomposed in the background while the old
// set keeps playing; the new set replaces it whole.
//
// Frames come from LVGL's tick: frame = (tick + phase) mod cycle / frame time, so a slow loop
// skips frames instead of queueing them. Every ring's phase is a whole number of frames, so a
// piece's frame k shows each ring reaching it exactly at the state its other pieces show.
//
// Budget by construction (PulseBudget): frames per cycle are divided along kRateLadder3 until
// every pulsing object fits the memory budget; past that, pulses are admitted in config order
// (rings first) while they fit, and the rest show their badge or nothing.
//
// Memory (D-064): the layer itself, every frame set, capture, table and the containers holding
// them come from the embedder's memory port (hearthmap/ui/memory.h), never the default heap. A
// buffer the port refuses frees that unit (counted in PulseStats::alloc_failures); it is asked
// again at the next change under it or kStarveRetryMs later, whichever is first (starve(),
// D-085).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/sprite_composer.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker.h"
#include "lvgl.h"
#include "sprites.h"

namespace hearthmap::ui::detail {

/// What the pulse layer may use. Derived by the embedder from its memory (D-054); the defaults
/// suit a small target.
struct PulseBudget {
  std::size_t memory_bytes = 2U * 1024U * 1024U;  ///< frames, captures and tables, all pulses
  std::uint32_t (*micros)() = nullptr;  ///< a microsecond clock to time captures and composing
  std::uint32_t min_divisor = 1;        ///< keep at most 1/N of the frames (1, 2, 4 or 8)
  /// Where tables and frames are computed (D-069); nullptr: inline, in prepare_step() slices.
  Worker* worker = nullptr;
  /// Areas tick() invalidates at most per tick when undeferred (LVGL keeps 32 and repaints the
  /// whole screen past that). Tests lower it to make groups take turns.
  std::uint32_t max_invalidations = 20;
};

struct PulseStats {
  std::uint32_t frames = 0;         ///< Frames shown since construction.
  std::uint32_t dropped = 0;        ///< Ring frames skipped because the clock moved on.
  std::uint32_t captures = 0;       ///< Tiles captured since construction.
  std::size_t tile_bytes = 0;       ///< Memory held by tiles, frames and tables now.
  std::size_t rings_shown = 0;      ///< Rings with frames now.
  std::size_t rooms_animated = 0;   ///< Room outlines with frames now.
  std::uint32_t frame_divisor = 1;  ///< 1: full frame rate; 2, 4, 8: fewer frames to fit memory
  /// The rate step as thirds of a divisor (frame time x 3 / the full rate's): 3 full, 4 for
  /// 4/3 (36 ring frames a cycle), 6, 12, 24. frame_divisor is this / 3, rounded down.
  std::uint32_t frame_rate3 = 3;
  /// need_at() for every step of the ladder (kRateLadder3 order), now: what each would hold at
  /// its peak. And the budget they are judged against.
  std::array<std::size_t, 5> need_bytes{};
  std::size_t budget_bytes = 0;
  std::uint32_t not_ready = 0;       ///< frames not shown: their set incomplete, or out of range.
  bool pending = false;              ///< prepare_step() has work.
  std::uint64_t frame_us = 0;        ///< Time in tick() (choosing and showing frames).
  std::uint64_t prepare_us = 0;      ///< Time in prepare_step() (captures and composing frames).
  std::uint32_t alloc_failures = 0;  ///< Buffers the memory port refused (D-064).
  bool paused = false;               ///< set_paused(): no new sets are being built.
  std::uint32_t sets_built = 0;      ///< frame sets composed and adopted
  std::uint32_t sets_discarded = 0;  ///< sets whose inputs changed while being built (D-069)
  std::uint32_t sets_kept = 0;       ///< recaptures that found nothing changed (no new set)
  std::uint64_t composed_px = 0;     ///< pixels of every frame composed (frames x unit px)
  std::uint64_t captured_px = 0;     ///< pixels rendered by captures (two per unit built)
  std::size_t ring_units = 0;        ///< units holding ring frames, or needing them, now
  std::size_t ring_unit_px = 0;      ///< their pixels
  std::size_t ring_pieces = 0;       ///< pieces in the cut of the shown layer (D-085)
  std::size_t ring_slivers = 0;      ///< of those, pieces with a side of kTileAlign px or less
  /// Pieces (of any layer's cut) more than PulseLayer::kMaxComposed rings, or rooms, can reach:
  /// with all of them pulsing, the piece draws the top ring and the next ones in config order up
  /// to the limit, which the per-tile layer did not do the same way (D-085). Fixed per config.
  std::size_t crowded_pieces = 0;
  /// Units the memory port refused a buffer, waiting to be asked again, now (D-085): each was
  /// freed (the rings sharing a ring piece, or the room outline through a cell, hidden) and is
  /// asked again every PulseLayer::kStarveRetryMs while a pulse needs it.
  std::size_t starved_units = 0;
};

/// One ring piece as the layer holds it now (PulseLayer::piece_view(), for tests and tools).
struct PulsePieceView {
  lv_area_t area{};                       ///< screen px, fixed at construction
  bool live = false;                      ///< a pulsing ring's tile holds it: it needs frames
  bool shown = false;                     ///< its image is on screen
  std::vector<std::size_t> cover;         ///< the rings whose tile holds it, in config order
  std::vector<std::size_t> near;          ///< the rings whose reach meets it, in config order
  std::size_t top = 0;                    ///< the last ring of `cover` that pulses now (when live)
  const std::uint16_t* frames = nullptr;  ///< `count` frames of its w x h, when complete
  std::uint32_t count = 0, frame_ms = 0;
  lv_obj_t* image = nullptr;
};

class PulseLayer {
 public:
  static constexpr std::uint32_t kCycleMs = theme::kPulseRingCycleMs;  ///< rings and rooms
  static constexpr std::uint32_t kRingFrameMs = 33;  ///< 48 frames per cycle: 30 frames/s
  static constexpr std::uint32_t kRoomStepMs = 66;   ///< 24 steps per cycle
  /// Frames per cycle may be divided by 2, 4 or 8 to fit memory. Every divided frame time must
  /// still divide the cycle, or the clock would ask for a frame past the end of a set.
  static constexpr std::uint32_t kMaxDivisor = 8;
  /// The rate steps choose_divisor() walks, finest first, as thirds of a divisor (see
  /// PulseStats::frame_rate3). Each frame time, base x step / 3, divides the cycle.
  static constexpr std::array<std::uint32_t, 5> kRateLadder3 = {3, 4, 6, 12, 24};
  static constexpr std::uint32_t kTickMs = 16;  ///< ESPHome's refresh period
  static constexpr std::uint32_t kMaxInvalidationsPerTick = 20;
  static constexpr int kRingFrom = theme::kPulseRingFrom;
  static constexpr int kRingTo = theme::kPulseRingTo;
  static constexpr int kRingWidth = theme::kPulseRingWidth;
  static constexpr int kRoomWidth = theme::kRoomPulseWidth;
  /// The outline grid's cell, px (a multiple of theme::kTileAlign): every outline tile lies
  /// inside one cell, so within the 128 x 128 a presenter accepts.
  static constexpr std::int32_t kCellPx = 64;
  /// Rings, and rooms, one unit composes at most (a keyline and a stroke each, in 32 layers):
  /// planned() lists no more, so no table is held for a pulse no frame would draw.
  static constexpr std::size_t kMaxComposed = 16;
  /// A unit the memory port refused is asked again this long after the refusal while a pulse
  /// needs it (D-085), not only when something changes under it: two captures and one request
  /// per starved unit per period under steady pressure.
  static constexpr std::uint32_t kStarveRetryMs = 5000;
  /// A room outline's opacity at each of its kCycleMs / kRoomStepMs steps: theme::kRoomPulseMinOpa
  /// -> 255 -> back on a cosine ease, (lo + (255 - lo) (1 - cos 2 pi s / 24) / 2 + 0.5) truncated.
  /// Committed as numbers, not computed: the float expression lands on a whole number at steps
  /// 4, 8, 16 and 20, and std::cos is not correctly rounded in every libm, so one ulp elsewhere
  /// would turn 131 into 130 and change every frame with a room in it. These are the values the
  /// committed frame hashes and goldens were made from (Apple's libm; CI's glibc builds pass
  /// against them); pulse_pieces_test.cpp recomputes the ease with a margin.
  static constexpr std::array<std::uint8_t, 24> kRoomOpa = {89,  92,  100, 113, 131, 151, 172, 193,
                                                            214, 231, 244, 252, 255, 252, 244, 231,
                                                            214, 193, 172, 151, 131, 113, 100, 92};

  /// `map` is the map container at `map_origin` (screen px) of `map_size`. `pins` are the pin
  /// containers, hidden while the scene under a piece is captured. Sprites are created above
  /// everything already in `map`, so construct this after the pins.
  ///
  /// `pin_layers`: per pin, a bit per layer (index_of(Layer)) on which its ring can pulse. Each
  /// layer's ring tiles are cut by only those pins (D-085); empty: every pin on one layer, 0.
  /// The cut of layer 0 is shown until set_layer().
  PulseLayer(lv_obj_t* map, lv_point_t map_origin, lv_point_t map_size,
             const std::vector<std::vector<lv_point_precise_t>>& room_outlines,
             const std::vector<lv_point_t>& pin_centres, std::vector<lv_obj_t*> pins,
             PulseBudget budget, const SpriteComposer& ops,
             const std::vector<std::uint8_t>& pin_layers = {});
  ~PulseLayer();
  PulseLayer(const PulseLayer&) = delete;
  PulseLayer& operator=(const PulseLayer&) = delete;

  /// Per room: an empty marker object, hidden when the room is not pulsing, whose line colour is
  /// its outline's. Per pin: an empty marker object the size and place of its ring's tile,
  /// shown while the ring is (it draws nothing: the ring pieces do). The container of every
  /// outline tile, and the container of every ring piece.
  const std::vector<lv_obj_t*>& room_objects() const { return room_marker_; }
  const std::vector<lv_obj_t*>& ring_objects() const { return ring_marker_; }
  lv_obj_t* outline_object() const { return outline_box_; }
  lv_obj_t* ring_pieces_object() const { return ring_box_; }

  void set_ring(std::size_t pin, bool on);
  /// The layer shown (its index, as in `pin_layers`): its cut replaces the ring pieces. Every
  /// piece is given up and laid out again where the new cut puts it, so call it with the map
  /// about to change colours (mark_all_dirty(true) follows); nothing if it is the shown one.
  /// A ring left on that cannot pulse on the new layer shows nothing until it is turned off.
  void set_layer(std::size_t layer);
  /// colour: 0xRRGGBB; `on` false hides the outline.
  void set_room(std::size_t room, bool on, std::uint32_t colour);
  /// Something under `area` (screen px) changed: recompose the pieces and cells it touches.
  void mark_dirty(const lv_area_t& area);
  /// The whole map changed: every unit is recomposed. With `hide` (another layer's colours) the
  /// sprites step aside until then; without (a refresh of the same layer's image) the old frames
  /// keep playing until the new ones are ready.
  void mark_all_dirty(bool hide);
  /// `o` (drawn in the map, above the pulses) is hidden whenever a background is captured.
  void hide_in_captures(lv_obj_t* o) { never_captured_.push_back(o); }
  /// While veiled every sprite is hidden (the map under them is not the one they captured).
  void set_veiled(bool veiled);

  /// One unit of preparation: one capture, or one frame composed. Returns true while work
  /// remains.
  bool prepare_step();

  /// Choose every unit's frame for `now_ms` (run by the layer's own timer). With `defer`, a unit
  /// whose frame changed is only listed (take_due()); without, its descriptor is pointed at the
  /// frame and the image invalidated at once.
  void tick(std::uint32_t now_ms);
  void set_defer(bool defer) { defer_ = defer; }
  /// Frozen: tick() chooses every unit's frame for time 0, so each shows one fixed frame
  /// (Screen::set_pulse_mode, PulseMode::Still).
  void set_frozen(bool frozen) { frozen_ = frozen; }
  /// Paused: prepare_step() starts nothing new (a set being composed is dropped), and the sets
  /// already built keep playing; a coarser frame rate that a newly admitted pulse needs waits
  /// until resumed, since coarsening gives every set up. The embedder pauses it when memory
  /// runs short (D-064).
  void set_paused(bool paused);
  /// Suspended: the map is not on screen (a takeover covers the whole canvas, D-083). tick()
  /// chooses no frame and invalidates nothing, prepare_step() captures, composes and adopts
  /// nothing, a set being built is dropped (one out on the worker is asked to stop, as by
  /// set_paused(), and collected after the resume), and the frames already listed are dropped.
  /// Resumed, the next tick shows each unit the frame the clock says, with no catch-up.
  void set_suspended(bool suspended);
  bool suspended() const { return suspended_; }
  struct Due {
    lv_obj_t* image;
    lv_image_dsc_t* dsc;
    const std::uint16_t* frame;
    std::size_t slot;  ///< the piece's slot in a PresentTable (present_slots())
  };
  /// The frames chosen since the last call, for the embedder to show (present or invalidate).
  const BulkVector<Due>& take_due();
  /// Back on the list, for the next take_due() (the embedder ran out of invalidations).
  void requeue(const Due& d) { due_.push_back(d); }

  /// Present table slots (D-082): one per ring piece, then kMaxPieces per outline cell.
  std::size_t present_slots() const { return pieces_.size() + cells_.size() * kMaxPieces; }
  /// Pieces admitted to `table` are revoked before they move, are re-cut, hidden, given a
  /// new set or freed; nullptr: none (the default). Set before any piece is admitted.
  void set_present_table(PresentTable* table) { table_ = table; }
  /// What the player needs to push slot `slot`'s piece: where it is and the frames it plays, by
  /// the same clock as tick(). False when the slot shows nothing now.
  bool anim_piece(std::size_t slot, AnimPiece& out) const;
  /// A shown view that must stop with slot `slot` (freeze_group()).
  struct Still {
    std::size_t slot;
    lv_obj_t* image;
    lv_area_t area;  ///< screen px
  };
  /// The shown ring pieces that stop with ring piece slot `slot`, itself included, so a ring is
  /// animated or still as a whole (D-085): every piece of every shown ring whose tile holds it,
  /// and so on through the rings those pieces belong to. Each one's descriptor is pointed at its
  /// frame for the moment `frame` (a frame of `slot`'s set, as listed by take_due()) shows,
  /// unless `point` is false (only the list). When one of them is already frozen in the present
  /// table, the moment is instead the one its descriptor holds, and frozen ones are not moved: a
  /// piece joining a still group stops at the group's moment. An outline cell's slot, or a piece
  /// not shown, stops alone (just itself, nothing pointed).
  const BulkVector<Still>& freeze_group(std::size_t slot, const std::uint16_t* frame,
                                        bool point = true);

  /// Diagnostics, for the perf log: counts, memory, and every rate step's need (need_at() five
  /// times: not for the frame path).
  PulseStats stats() const;
  /// prepare_step() has work. Cheap: what prepare_step() itself asks.
  bool pending() const;
  /// Every piece or cell that LVGL or a presenter may show points at a whole frame of a complete
  /// set of its own size. False, with the first problem in `why`, otherwise. For tests: walks
  /// all of them.
  bool verify_shown(const char** why);
  /// Frame sets whose canaries have changed (something wrote outside its frames), now.
  std::uint32_t check_canaries() const;
  /// What a frame not composed yet holds, so a test can tell one shown by mistake.
  static constexpr std::uint16_t kUncomposed = 0xF81F;
  /// The LVGL objects must not be touched any more (their parent was deleted).
  void forget_objects();

  /// For tests and tools (D-085): the ring pieces of the fixed cut, and the pieces inside ring
  /// `ring`'s tile.
  /// The pieces of the shown layer's cut are piece 0 to piece_count() - 1.
  std::size_t piece_count() const { return piece_n_; }
  PulsePieceView piece_view(std::size_t piece) const;
  std::vector<std::size_t> pieces_of_ring(std::size_t ring) const;
  lv_area_t ring_tile(std::size_t ring) const { return rings_[ring].area; }
  /// For tests (D-085): ring `ring`'s whole tile composed for the moment `t_ms` as one tile
  /// (its own ring first, then every other pulsing ring reaching the tile in config order, the
  /// pulsing rooms reaching it under them), from captures of the whole tile taken now: what the
  /// layer showed there before its frames were stored per piece. `out` gets the tile's w x h.
  /// False when the port refused a buffer, or a capture failed.
  bool tile_reference(std::size_t ring, std::uint32_t t_ms, BulkBuffer<std::uint16_t>& out);

 private:
  /// Canary words either side of every frame set's frames, checked by check_canaries().
  static constexpr std::size_t kGuardWords = 16;
  static constexpr std::uint16_t kCanary = 0xA5C3;
  struct FrameSet {
    /// kGuardWords canaries, `count` frames of w x h back to back, kGuardWords canaries, then
    /// `pad` words (one row, D-070): a cell piece's descriptor claims stride * h bytes, which for
    /// a piece on the bottom row of the last frame runs up to its x offset (< w) past the frames.
    BulkBuffer<std::uint16_t> px;
    std::size_t pad = 0;
    // nullptr for a set holding nothing (an offset applied to a null pointer is undefined).
    std::uint16_t* frames() { return px.empty() ? nullptr : px.data() + kGuardWords; }
    const std::uint16_t* frames() const { return px.empty() ? nullptr : px.data() + kGuardWords; }
    std::size_t frame_words() const {
      return px.size() < 2 * kGuardWords + pad ? 0 : px.size() - 2 * kGuardWords - pad;
    }
    std::uint32_t count = 0;
    std::uint32_t frame_ms = 0;  ///< count * frame_ms == kCycleMs
    bool complete = false;       ///< every frame composed: only then is it shown
  };
  /// One view of a unit on screen: an lv_image whose descriptor points into the unit's current
  /// frame at (ox, oy), with the unit's stride. A ring piece is one view, the whole piece. An
  /// outline cell shows through its views: one, the whole cell, unless a shown ring's tile
  /// overlaps it, when its views are its area less those tiles', so no two shown views overlap
  /// and each can be presented (D-070).
  struct Piece {
    lv_obj_t* img = nullptr;
    lv_image_dsc_t dsc{};
    std::int32_t ox = 0, oy = 0;
    bool on = false;  ///< part of the unit's current cut
  };
  static constexpr std::size_t kMaxPieces = 4;
  /// A unit with frames: a ring piece (RingPiece::t) or an outline cell (Cell::t).
  struct Tile {
    /// pc[0].img is the unit's own image; the others exist only for cells that a ring's tile
    /// can overlap, made at construction.
    std::array<Piece, kMaxPieces> pc{};
    std::size_t piece_slots = 1;  ///< views with an image
    std::size_t pieces = 1;       ///< views in the current cut (0: wholly under rings' tiles)
    std::size_t slot = 0;         ///< its first present table slot
    std::size_t slots = 1;        ///< and how many it has (1 for a ring piece, kMaxPieces a cell)
    bool vis = false;             ///< shown (before cutting)
    const std::uint16_t* frame = nullptr;  ///< the whole frame the views point into
    lv_point_t origin{};                   ///< the views' parent, screen px
    lv_area_t area{};                      // screen px
    std::int32_t w = 0, h = 0;
    BulkBuffer<std::uint16_t> below, full;  ///< the captures
    FrameSet shown;                         ///< what plays
    std::uint32_t phase_ms = 0;             ///< a whole number of frames (0 for every unit)
    /// A ring piece whose group's sets differ in frame time plays on their least common multiple
    /// (find_groups()), so a ring shows one moment; 0: its own frame time.
    std::uint32_t play_ms = 0;
    int shown_index = -1;
    std::uint32_t shown_ms = 0;
    std::uint32_t gen = 0;  ///< bumped whenever a set being built for it must not be adopted
    /// `below` and `full` are the captures `shown` was built from (not those of a set that was
    /// then discarded): only then may an equal recapture keep `shown` (D-071).
    bool captures_match = false;
    bool dirty = true;    ///< needs a capture and new frames
    bool hidden = false;  ///< step aside until new frames exist
    /// The port refused a buffer for its last build, and it was freed (starve()): asked again
    /// at starved_at + kStarveRetryMs while a pulse needs it, whether or not anything changes
    /// under it.
    bool starved = false;
    std::uint32_t starved_at = 0;  ///< lv_tick_get() at the refusal, or at the last retry
  };
  /// A pulse reaching a unit, and its table. The table is allocated when the unit's set is
  /// planned and freed once composing ends (collect_job()); the entry itself stays, naming the
  /// pulse the playing set was built with (D-071's unchanged()).
  struct RingRef {
    std::size_t ring = 0;
    BulkBuffer<std::uint16_t> distance;
    TileBox box;  ///< where that ring can reach in this unit
  };
  struct RoomRef {
    std::size_t room = 0;
    std::uint16_t colour = 0;  ///< the room's colour when the tables were planned
    BulkBuffer<std::uint8_t> coverage;
    BulkBuffer<std::uint8_t> halo;  ///< the dark keyline under the stroke
    TileBox box;
  };
  /// A pin's ring. Its tile (the ring's whole reach, aligned) is drawn by the pieces inside it.
  struct Ring {
    lv_area_t area{};  ///< its tile, screen px
    float cx = 0, cy = 0;
    std::uint32_t phase_ms = 0;  ///< a whole number of frames at the coarsest rate
    bool on = false;
    bool allocated = false;
    /// Its pin can pulse on the shown layer: its tile is in the cut (a ring outside it has no
    /// pieces, is drawn by none and never shows).
    bool in_cut = true;
    /// On, allocated, in the cut, not veiled, and every piece of its tile plays a set that shows
    /// it: its pieces are shown (the ring appears whole).
    bool vis = false;
    /// The moment (ms into the cycle, as its pieces play it) of its frame last counted
    /// (PulseStats::frames, dropped), and when; -1 while it shows nothing.
    int shown_moment = -1;
    std::uint32_t shown_ms = 0;
    BulkVector<std::size_t> pieces;  ///< the pieces inside its tile
    BulkVector<std::size_t> touch;   ///< the pieces inside its tile or within its reach
  };
  /// One disjoint rectangle of the fixed cut of every ring tile: inside or outside each tile.
  /// Its own frames are composed from its own captures; no pixel is in two pieces (D-085).
  struct RingPiece {
    Tile t;
    BulkVector<std::size_t> cover;       ///< the rings whose tile holds it, in config order
    BulkVector<std::size_t> near;        ///< the rings whose reach meets it, in config order
    BulkVector<std::size_t> rooms_near;  ///< the rooms some stroke of which reaches it
    /// Per entry of `cover`: the playing set is the set that would be built now were that ring
    /// pulsing (it was built, or kept, while it was). A ring shows only once all its pieces say
    /// so for it, so it never shows a piece without itself.
    BulkVector<std::uint8_t> current;
    /// The pulses the playing set was planned with, and their tables while it is composed.
    BulkVector<RingRef> rings;
    BulkVector<RoomRef> rooms;
  };
  /// One outline tile: a cell of the grid, and every room whose stroke reaches it.
  struct Cell {
    Tile t;
    lv_area_t rect{};               ///< the grid cell, within the tile area
    BulkVector<std::size_t> rooms;  ///< in config order
    BulkVector<RoomRef> refs;       ///< the pulsing ones, from the last capture
    bool gone = false;  ///< wholly under a ring's tile, which draws its strokes: no tile
  };
  struct Segment {
    float ax = 0, ay = 0, bx = 0, by = 0;  // screen px
  };
  struct Room {
    BulkVector<Segment> segments;
    BulkVector<std::size_t> cells;
    BulkVector<std::size_t> pieces;  ///< ring pieces it reaches (RingPiece::rooms_near)
    std::uint32_t phase_ms = 0;      ///< a whole number of room steps at the coarsest rate
    int shown_step = -1;
    bool on = false;
    bool allocated = false;
    std::uint16_t colour = 0;
    lv_area_t extent{};  // screen px, the outline with its keyline
  };
  /// The unit being prepared: which, and how far. Captures happen on the main loop (they render
  /// through LVGL); the tables and every frame are then computed by a WorkJob, on the worker
  /// when there is one (D-069).
  ///
  /// Hand-off (worker.h's rule, applied here): at submit the unit's captures are swapped into the
  /// job (`below`, `full`), the pulses reaching it are planned into the job's own lists (`rings`,
  /// `rooms`, reserved at construction; the unit's keep naming its playing set's pulses), every
  /// table and the new set (`next`) are allocated, and the inputs that can change on the main loop
  /// (room colours, the frame rate, the unit's size and place) are copied in. While `out`, the job
  /// owns all of that and the main loop touches none of it; it reads only sizes, for accounting.
  /// Anything that would have dropped the set being built (a change under the unit, a release, a
  /// pause, a coarser rate) now bumps the unit's `gen` and cancels the lane. When the job is back,
  /// its captures are swapped back into the unit, and the set is adopted, with the job's lists as
  /// the unit's plan, only if it ran to the end and the unit's `gen` is still the one it was built
  /// for; otherwise the set and the job's lists are freed, and the unit's plan still names the set
  /// it plays (a refused or discarded build never changes it: review of PR 55). Either way the
  /// tables are freed (the lists stay: at most one unit holds tables at a time).
  /// Nothing the job reads besides is ever written after construction (the ring and keyline
  /// tables, every opacity table, phases, ring centres, room segments).
  struct Job final : WorkJob {
    const PulseLayer* layer = nullptr;
    Tile* tile = nullptr;  ///< identity only: never dereferenced by step()
    std::uint32_t gen = 0;
    enum class Stage : std::uint8_t {
      CaptureFull,
      CaptureBelow,
      Work  ///< tables and frames, in step()
    } stage = Stage::CaptureFull;
    bool out = false;  ///< submitted, not yet polled back
    // Owned by the job while out:
    BulkBuffer<std::uint16_t> below, full;
    BulkVector<RingRef> rings;
    BulkVector<RoomRef> rooms;
    FrameSet next;
    std::int32_t x0 = 0, y0 = 0, w = 0, h = 0;
    std::uint32_t phase_ms = 0;
    std::size_t table = 0;  ///< tables filled so far (rings, then rooms)
    bool filled = false;    ///< `next` holds the uncomposed marker
    std::uint32_t frame = 0;
    bool step() override;
  };
  /// What composing a frame reads. Every pointer is the job's while it runs, the unit's after.
  struct ComposeIn {
    const std::uint16_t* below;
    const std::uint16_t* full;
    std::int32_t w, h;
    std::uint32_t phase_ms;
    const BulkVector<RingRef>* rings;
    const BulkVector<RoomRef>* rooms;
  };

  static void on_timer(lv_timer_t* t);
  void make_tile(Tile& t, lv_obj_t* parent, lv_point_t parent_origin);
  void size_tile(Tile& t, lv_point_t parent_origin);
  /// The extra views' images, for a cell a ring's tile can overlap.
  void make_piece_slots(Tile& t, lv_obj_t* parent);
  /// Shows the unit through `n` views at `rects` (screen px, inside its area); hides the rest.
  void layout_pieces(Tile& t, const lv_area_t* rects, std::size_t n);
  /// Cuts every shown cell against the shown rings' tiles (update_visibility()).
  void cut_tiles();
  /// Points every view of the cut at `frame` (a whole frame of the unit's set).
  void point(Tile& t, const std::uint16_t* frame);
  void set_src(Tile& t);
  void invalidate_tile(Tile& t);
  /// Revokes the unit's views from the present table, if any: before anything about them moves
  /// or their frames are freed (D-082).
  void unpublish(const Tile& t);
  std::size_t slot_of(const Tile& t, std::size_t piece) const { return t.slot + piece; }
  /// Removes the unit's views from the due list; true if any were there.
  bool drop_due(Tile& t);
  bool tile_shown(const Tile& t) const { return t.vis && t.pieces > 0 && t.pc[0].img != nullptr; }
  /// One rectangle of a layer's cut, and the rings whose tile holds it (config order).
  struct CutPiece {
    lv_area_t a{};
    BulkVector<std::size_t> cover;
  };
  /// The fixed cut of the ring tiles of the pins that can pulse on `layer` into pieces.
  void cut_ring_pieces(std::size_t layer, BulkVector<CutPiece>& out) const;
  /// Pin `pin`'s ring can pulse on `layer` (pin_layers; every pin on layer 0 without them).
  bool pin_on_layer(std::size_t pin, std::size_t layer) const;
  /// Lays the pieces out as `layer`'s cut, with every list a piece or ring keeps (within the
  /// capacities reserved at construction: nothing grows, D-064).
  void apply_cut(std::size_t layer);
  /// The aligned box, within the cell, of the strokes of the rooms through it that pulse (and
  /// of `with`, if it is one of them); the current area when none.
  lv_area_t cell_area(const Cell& c, std::size_t with) const;
  /// `a` less what the rings' tiles cover, where that leaves a rectangle (a ring's tile draws the
  /// strokes under it, so a cell need not); false when a ring covers all of it.
  bool trim_by_rings(lv_area_t& a) const;
  /// The cell resized to its strokes less the rings (frames of another size are dropped).
  void fit_cell(Cell& c);
  void fit_cells(const Room& r);
  void fit_cells_under(const lv_area_t& area);
  /// Admits `room` if everything fits at the coarsest rate with it; otherwise leaves it waiting.
  bool try_admit_room(std::size_t room);
  /// Peak bytes at rate step `rate3` (kRateLadder3), allocated pulses only: every live unit's
  /// captures and frames, plus one unit's replacement set and tables (the largest pair).
  std::size_t need_at(std::uint32_t rate3, bool with_rooms) const;
  bool fits_at_coarsest(bool with_rooms) const;
  /// Gives up a room's memory (it stays on, waiting); its cells no other room holds are freed.
  void drop_room(std::size_t room);
  void release(Tile& t);
  /// The memory port refused one of `t`'s buffers (D-064): it is freed and asked again later.
  void starve(Tile& t);
  /// Marks dirty every starved unit a pulse still needs whose retry time has come (tick()).
  void retry_starved(std::uint32_t now_ms);
  bool any_starved_ = false;  ///< some unit is starved: retry_starved() has work
  /// Renders what lies under `area` (with or without the pins that reach into it) into `out`.
  bool render_under(const lv_area_t& area, bool with_pins, std::uint16_t* out);
  /// Renders what lies under `t` (with or without the pins) into the staging buffer.
  bool capture(Tile& t, bool with_pins);
  /// The unit's set was built from exactly what it would be built from now (the same pulses
  /// reaching it, colours and rate), and its captures equal the staged ones: nothing to rebuild.
  bool unchanged(Tile& t) const;
  /// The piece's playing set lists exactly the pulses plan_piece() would list now, in order and
  /// colour (its lists name the playing set's pulses, whatever a job is planning).
  bool plan_matches(const RingPiece& p) const;
  /// The last ring of the piece's cover that pulses now, or rings_.size() when none does.
  std::size_t top_ring(const RingPiece& p) const;
  /// Some pulsing ring's tile holds it: it needs frames.
  bool piece_live(const RingPiece& p) const { return top_ring(p) < rings_.size(); }
  /// Its playing set is now the one that would be built: `current` follows the rings' state.
  void mark_current(RingPiece& p);
  bool ring_ready(std::size_t ring) const;
  /// Piece `piece` is shown, its playing set draws no pulse that has stopped or changed, and a
  /// ring that is not shown yet reaches it while some piece of that ring nothing shows has no set
  /// built for it and is on its way (dirty or out, not starved): its rebuild waits
  /// (prepare_step()), so the ring's arc shows in it with the ring. A stopped pulse never waits
  /// (D-085).
  bool waits_for_ring(std::size_t piece) const;
  /// The job's lists of what reaches the piece, or cell `c`, with every table allocated
  /// (filled later, by the job). False when the memory port refused a table.
  bool plan_piece(const RingPiece& p);
  bool plan_cell(const Cell& c);
  /// The rings reaching `area` in the order a unit owned by `top` composes them (its own ring
  /// first, then the others in config order), and the pulsing rooms reaching it: into `rings`
  /// and `rooms`, each table sized for `area`. `near` lists the candidate rings, `rooms_near`
  /// the candidate rooms. False when the port refused a table.
  bool plan_area(const lv_area_t& area, std::size_t top, const BulkVector<std::size_t>& near,
                 const BulkVector<std::size_t>& rooms_near, BulkVector<RingRef>& rings,
                 BulkVector<RoomRef>& rooms) const;
  /// What plan_area() lists, one call each: `ring(j, reach)` per ring in order, `room(k)` per
  /// room; either returning false stops it (false).
  template <class RingFn, class RoomFn>
  bool planned(const lv_area_t& area, std::size_t top, const BulkVector<std::size_t>& near,
               const BulkVector<std::size_t>& rooms_near, RingFn&& ring, RoomFn&& room) const;
  /// Some stroke of `room` (with its keyline) reaches `area`: what plan_piece() / plan_cell()
  /// ask before giving the room a table.
  static bool reaches(const Room& room, const lv_area_t& area);
  /// Fills one table for the unit at (x0, y0) of w x h. Reads only the table and what is fixed
  /// at construction, so it runs on the worker (Job::step()).
  void fill_table(RingRef& ref, std::int32_t x0, std::int32_t y0, std::int32_t w,
                  std::int32_t h) const;
  void fill_table(RoomRef& ref, std::int32_t x0, std::int32_t y0, std::int32_t w,
                  std::int32_t h) const;
  /// Gives back the unit's tables and keeps its lists (unchanged() reads which pulses and colours
  /// they name). Main loop only.
  void free_tables(Tile& t);
  /// Allocates and fills the unit's tables again from its lists: verify_shown()'s reference
  /// frames only. False when the port refused one (the caller frees what was granted).
  bool refill_tables(Tile& t);
  void reset_job();
  /// Frame k (of `frame_ms` each) of a unit's cycle. Reads only `in` and tables fixed at
  /// construction, so it runs on the worker (D-069).
  void compose_frame(const ComposeIn& in, std::uint32_t k, std::uint32_t frame_ms,
                     std::uint16_t* out) const;
  ComposeIn tile_inputs(Tile& t);
  /// After the captures: plans the unit's tables, allocates them and the new set, and hands the
  /// job to the worker. False when the memory port refused (the unit starves).
  bool submit_job();
  /// The job is back from the worker: its captures and lists return to the unit, and its set is
  /// adopted (finish_job()) or freed.
  void collect_job(bool completed);
  /// Drops the set being built for `t` (or any unit, with nullptr): at once on the main loop's
  /// stages; while out, by cancelling it and bumping the unit's generation.
  void drop_job(Tile* t);
  void finish_job();
  void cancel_stale_job();
  void update_visibility();
  void ensure_timer();
  void admit_waiting();
  /// Ring `ring` started, stopped or was admitted: the pieces it holds or reaches whose set no
  /// longer matches are recomposed, those no ring holds any more are freed, and the rest are
  /// marked current (D-085: nothing else is rebuilt).
  void mark_ring_neighbours(std::size_t ring);
  /// The same for room `room`'s ring pieces (its cells are marked by mark_dirty_cells()).
  void mark_room_pieces(std::size_t room);
  /// The cells under `area` are recomposed.
  void mark_dirty_cells(const lv_area_t& area);
  /// The pieces whose set must be checked against what would be built now.
  void recheck_piece(RingPiece& p);
  void choose_divisor();
  /// Without rooms: what rings (and the set being composed) hold alone.
  std::size_t bytes_in_use(bool with_rooms = true) const;
  int ring_frame_at(std::size_t ring, std::uint32_t t_ms) const;
  std::uint8_t room_opa_at(std::size_t room, std::uint32_t t_ms) const;
  const std::uint8_t* opa_lut(std::uint8_t opa) const { return opa_luts_[opa].data(); }
  RingPiece* piece_of(const Tile* t);
  const RingPiece* piece_of(const Tile* t) const;
  Cell* cell_of(const Tile* t);
  /// Some room through it pulses and holds memory: the cell needs frames.
  bool cell_active(const Cell& c) const;
  /// Active, and not wholly under a ring: it needs frames.
  bool cell_live(const Cell& c) const { return !c.gone && cell_active(c); }
  /// Every cell of the room has frames.
  bool room_ready(const Room& r) const;
  /// Points the unit at frame `index`; undeferred it is invalidated too unless `invalidate` is
  /// false (the caller invalidates a whole group's box).
  void show_frame(Tile& t, int index, bool invalidate = true);
  /// The frame of the unit's set for `now_ms`; -1 when the set is not complete or the index
  /// would fall outside it (never shown: counted as not ready).
  int frame_index(const Tile& t, std::uint32_t now_ms) const;
  /// The frame time the unit plays at: its set's, or its group's grid (Tile::play_ms).
  std::uint32_t play_ms(const Tile& t) const;
  bool verify_tile(Tile& t, const char** why);

  lv_obj_t* map_;
  PulseBudget budget_;
  const SpriteComposer* ops_;
  lv_point_t origin_;
  lv_area_t map_area_{};
  lv_area_t tile_area_{};  ///< map_area_ shrunk to whole kTileAlign blocks
  // Object lists for the embedder and for hiding (a pointer per pin or room, sized here once)
  // stay plain vectors: ScreenWidgets hands them out as such.
  std::vector<lv_obj_t*> pins_;
  BulkVector<lv_obj_t*> never_captured_;
  BulkVector<Ring> rings_;
  BulkVector<RingPiece> pieces_;  ///< as many as the largest layer's cut; the shown one first
  std::size_t piece_n_ = 0;       ///< pieces in the shown layer's cut
  BulkVector<BulkVector<CutPiece>> cuts_;  ///< per layer, fixed at construction
  BulkVector<std::uint8_t> pin_layers_;
  std::size_t layer_ = 0;    ///< the cut laid out now
  std::size_t crowded_ = 0;  ///< PulseStats::crowded_pieces
  BulkVector<Room> rooms_;
  BulkVector<Cell> cells_;
  std::vector<lv_obj_t*> ring_marker_;
  std::vector<lv_obj_t*> room_marker_;
  BulkVector<lv_obj_t*> capture_hidden_;  ///< capture()'s scratch, reserved once
  lv_obj_t* outline_box_ = nullptr;
  lv_obj_t* ring_box_ = nullptr;
  /// Ring alpha by distance for each of the cycle's ring frames, and its keyline's.
  BulkVector<BulkBuffer<std::uint8_t>> ring_alpha_;
  BulkVector<BulkBuffer<std::uint8_t>> ring_halo_;
  /// coverage -> alpha, per opa; all filled at construction (read by the worker).
  std::array<std::array<std::uint8_t, 256>, 256> opa_luts_{};
  std::uint32_t rate3_ = 3;  ///< the rate step in thirds (kRateLadder3)
  InlineWorker inline_worker_;
  Worker* worker_ = nullptr;
  BulkVector<RingRef> no_rings_;  ///< a cell's (empty) ring list, for tile_inputs()
  Job job_;
  /// The shown ring pieces in groups that change frame together (update_visibility()): the
  /// pieces of shown rings joined through shared pieces. Undeferred, tick() moves a group whole
  /// with one invalidation of its box, and the groups take turns past the cap (D-085).
  struct Group {
    std::size_t first = 0, count = 0;  ///< into group_pieces_
    lv_area_t box{};                   ///< screen px
  };
  BulkVector<Group> groups_;              ///< reserved once
  BulkVector<std::size_t> group_pieces_;  ///< reserved once
  std::size_t next_group_ = 0;            ///< where tick() starts: the first left waiting
  void find_groups();
  BulkVector<Still> still_;          ///< freeze_group()'s answer, reserved once
  BulkVector<std::uint8_t> marked_;  ///< freeze_group()'s scratch, per piece, reserved once
  BulkVector<Due> due_;              ///< reserved once: at most two per view
  BulkVector<Due> due_out_;
  BulkBuffer<std::uint16_t> reference_;  ///< verify_shown()'s scratch frame
  /// Captures land here first (the largest unit's size, taken at construction), so a recapture
  /// can be compared with the captures the playing set was built from (D-071).
  BulkBuffer<std::uint16_t> staged_full_, staged_below_;
  /// Their size in pixels; counted in need_at() and bytes_in_use() whether or not the port has
  /// granted them yet (a refusal at construction is asked again at the next capture).
  std::size_t staging_px_ = 0;
  /// Both staging buffers at staging_px_, allocating them if a refusal left them short.
  bool ensure_staging();
  PresentTable* table_ = nullptr;
  bool defer_ = false;
  bool frozen_ = false;
  bool paused_ = false;
  bool suspended_ = false;
  bool restart_dropped_accounting_ = false;  ///< set on resume: the next tick restarts shown_ms
  lv_timer_t* timer_ = nullptr;
  bool veiled_ = false;
  bool alive_ = true;
  PulseStats stats_;
};

}  // namespace hearthmap::ui::detail
