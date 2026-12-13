// theme.h — the UI spec's colours and fixed geometry, in one place.
//
// Colours are 0xRRGGBB; widgets convert them with lv_color_hex(). Nothing here decides anything:
// severity, thirst and layout of the map come from core.
//
// Two colour sets, dark (the approved mockup's, ui spec "Colours") and light, as constant Theme
// values. One is current at a time, chosen at runtime with select() (docs/decisions.md D-084):
// everything ui_lvgl draws or pre-renders reads current(). A Screen bakes the current colours into
// its widgets, sprites, bake and graphs when it is built, so select() is refused while any Screen
// exists: an embedder switching themes destroys its Screen, selects, and builds a new one (the
// heat image's colour tables are the embedder's to rebuild too: heat_palette). Geometry is the
// same in both and stays constexpr.
#pragma once

#include <cstdint>

#include "hearthmap/colour_scale.h"

namespace hearthmap::ui::theme {

enum class ThemeId : std::uint8_t { Dark, Light };

struct Theme {
  ThemeId id;
  const char* name;  ///< "dark" or "light", for logs and the host's --theme
  // Surfaces
  std::uint32_t background;
  std::uint32_t card;
  std::uint32_t track;
  std::uint32_t wall;
  std::uint32_t card_stroke;
  std::uint32_t tab_inactive;
  std::uint32_t plant_disc;
  std::uint32_t outdoor_fill;
  /// Unmeasured room cells (CellState::NoData) are drawn as diagonal stripes of these two, so a
  /// room without a sensor reads as "no data", never as a colour (docs/decisions.md D-005).
  std::uint32_t no_data_a;
  std::uint32_t no_data_b;
  // Text
  std::uint32_t text_primary;
  std::uint32_t text_secondary;
  std::uint32_t text_muted;
  // Status
  std::uint32_t danger;
  std::uint32_t warn;
  std::uint32_t ok;
  std::uint32_t stale;
  // Plant placeholder leaf
  std::uint32_t leaf;
  std::uint32_t leaf_stale;
  /// The keyline under pulses, rings, badges and plain pins.
  std::uint32_t keyline;
  /// Text and marks on a filled accent: the active layer tab.
  std::uint32_t on_accent;
  /// The badge's "!".
  std::uint32_t badge_mark;
  /// The backing under a plain pin's value, so it reads on any heat colour.
  std::uint32_t pill_backing;
  std::uint8_t pill_backing_opa;
  /// The happy band in the moisture bar and the graphs (detail panel).
  std::uint8_t happy_range_opa;
  /// The heat field's comfort-quiet diverging palette (ui spec, "Heatmap").
  Palette heat_palette;
};

/// The approved dark set. Roles that a light set chooses separately (keyline, on_accent,
/// badge_mark, pill_backing) are all the background here.
inline constexpr Theme kDark{
    ThemeId::Dark,
    "dark",
    /*background*/ 0x0D1013,
    /*card*/ 0x161B21,
    /*track*/ 0x2A3038,
    /*wall*/ 0x4A535D,
    /*card_stroke*/ 0x3A424B,
    /*tab_inactive*/ 0x1B2026,
    /*plant_disc*/ 0x16261C,
    /*outdoor_fill*/ 0x101A14,
    /*no_data_a*/ 0x14181D,
    /*no_data_b*/ 0x1B2026,
    /*text_primary*/ 0xE6EDF3,
    /*text_secondary*/ 0x9AA4AF,
    /*text_muted*/ 0x6B7280,
    /*danger*/ 0xE5484D,
    /*warn*/ 0xF5A524,
    /*ok*/ 0x30A46C,
    /*stale*/ 0x6B7280,
    /*leaf*/ 0x3FA56B,
    /*leaf_stale*/ 0x4B5563,
    /*keyline*/ 0x0D1013,
    /*on_accent*/ 0x0D1013,
    /*badge_mark*/ 0x0D1013,
    /*pill_backing*/ 0x0D1013,
    /*pill_backing_opa*/ 153,  // LV_OPA_60
    /*happy_range_opa*/ 89,    // 0.35 * 255, rounded
    /*heat_palette*/ Palette{Rgb888{30, 35, 41}, Rgb888{42, 120, 214}, Rgb888{227, 73, 72}},
};

/// The light set (approved on the panel 2026-12-13, issue 45). Every grey (R = G = B) still has
/// R, G and B within one level of each other once converted to RGB565 and back (r and b 5-bit,
/// g 6-bit), so none tints on the panel; format_test.cpp checks them all. 0xDEDEDE, not
/// 0xDBDBDB, which came back as (222, 219, 222), a magenta cast. Text contrast (WCAG, after RGB565)
/// on the card (on the background): primary 18.0 (14.6), secondary 7.6 (6.1), muted 4.9 (3.9).
/// Status colours are deeper than the dark set's, so they hold against a light ground.
inline constexpr Theme kLight{
    ThemeId::Light,
    "light",
    /*background*/ 0xE7E7E7,
    /*card*/ 0xFFFFFF,
    /*track*/ 0xDEDEDE,
    /*wall*/ 0x5F6873,
    /*card_stroke*/ 0xC6C6C6,
    /*tab_inactive*/ 0xDEDEDE,
    /*plant_disc*/ 0xDCEADF,
    /*outdoor_fill*/ 0xDDE6DC,
    /*no_data_a*/ 0xEFEFEF,
    /*no_data_b*/ 0xDEDEDE,
    /*text_primary*/ 0x161A1F,
    /*text_secondary*/ 0x4B5562,
    /*text_muted*/ 0x6A7380,
    /*danger*/ 0xD7262C,
    /*warn*/ 0xE08A00,
    /*ok*/ 0x1F8A55,
    /*stale*/ 0x7A828C,
    /*leaf*/ 0x2F9A5C,
    /*leaf_stale*/ 0x9AA2AB,
    // White keyline, so a red ring still separates from a red room; on the light ground the
    // coloured stroke itself carries the contrast.
    /*keyline*/ 0xFFFFFF,
    /*on_accent*/ 0xFFFFFF,
    /*badge_mark*/ 0x161A1F,
    /*pill_backing*/ 0xFFFFFF,
    /*pill_backing_opa*/ 204,  // 0.8 * 255
    // 35 % of ok over white is a heavy mint field, so the light set uses less.
    /*happy_range_opa*/ 56,  // 0.22 * 255, rounded
    // Comfort is a near-white a step above the ground (247 grey: exact in RGB565, where 246/248
    // drift blue), so a comfortable room reads as quiet paper; cold and hot are deeper than the
    // dark set's, because the lerp from a light neutral spends most of its range on pale tints.
    /*heat_palette*/ Palette{Rgb888{247, 247, 247}, Rgb888{36, 108, 204}, Rgb888{218, 62, 58}},
};

/// kDark or kLight.
constexpr const Theme& theme_for(ThemeId id) {
  return id == ThemeId::Light ? kLight : kDark;
}

/// The theme everything in ui_lvgl draws with. kDark until select() changes it.
const Theme& current();

/// Makes `id` current. Refused (false, nothing changes) while any Screen exists, since a Screen
/// keeps the colours it was built with (D-084); true when `id` is current afterwards (also when
/// it already was, Screens or not). Call it from the thread that builds Screens, with no job of
/// theirs or of the embedder's heat image on a worker: those read current() too.
bool select(ThemeId id);

/// Screens alive now (Screen's constructor and destructor count themselves here).
int live_screens();

namespace detail {
void screen_born();
void screen_died();
}  // namespace detail

// The detail panel. (The spec's scrim, 0x050709 at 72 %, went with the floating card: D-083.)
/// The history graphs' band edges (dry and wet), stronger than the band so they read (D-081).
inline constexpr std::uint8_t kBandEdgeOpa = 178;  ///< 0.7 * 255, rounded.
inline constexpr int kNoDataStripePx = 8;

// Pulses (UI spec, "Pins" and "Rooms"; D-053): drawn as sprites by ui_lvgl's pulse layer.
inline constexpr int kPulseRingFrom = 26;  ///< danger ring radius at the start of a cycle, px
inline constexpr int kPulseRingTo = 52;    ///< and at the end, where it has faded out
inline constexpr int kPulseRingWidth = 4;
/// The spec's 1.6 s, shortened to 1584 ms so whole frames of 33 ms (48 a cycle, 30 a second) and
/// every coarser rate the sprites may fall back to divide it (D-053).
inline constexpr std::uint32_t kPulseRingCycleMs = 1584;
inline constexpr int kRoomPulseWidth = 5;                 ///< room outline width, px
inline constexpr std::uint32_t kRoomPulseCycleMs = 2800;  ///< opacity 0.35 -> 1 -> 0.35
inline constexpr std::uint8_t kRoomPulseMinOpa = 89;      ///< 0.35 * 255
/// Pulses carry a keyline (Theme::keyline: dark on the dark set) under their colour, so a red ring
/// still reads on a red room: this many px wider than the stroke in all, at this share of the
/// stroke's opacity.
inline constexpr int kPulseHaloExtra = 4;
inline constexpr std::uint8_t kPulseHaloOpa = 200;

/// Sprite tiles and their repaints are aligned to this many pixels, a multiple of any display
/// driver's draw rounding (ESPHome rounds invalidated areas out to its draw_rounding, 2 on the
/// panel): a rounded repaint must stay inside its opaque tile, or LVGL draws everything under it.
inline constexpr int kTileAlign = 8;

// Geometry (device pixels, landscape 1280 x 800)
inline constexpr int kScreenWidth = 1280;
inline constexpr int kScreenHeight = 800;
inline constexpr int kTopBarHeight = 64;
/// The map region (ui spec, "Regions": x 0..920, y 64..800): where a config's map_area belongs,
/// below the top bar and clear of the HUD column. The editor's default for new projects is this
/// rectangle (editor/test/defaults.test.ts reads these constants).
inline constexpr int kMapRegionX = 0;
inline constexpr int kMapRegionY = kTopBarHeight;
inline constexpr int kMapRegionWidth = 920;
inline constexpr int kMapRegionHeight = 800 - kTopBarHeight;
inline constexpr int kHudX = 936;
inline constexpr int kHudY = 76;
inline constexpr int kHudWidth = 328;
inline constexpr int kHudCardHeight = 84;
inline constexpr int kHudCardGap = 10;

}  // namespace hearthmap::ui::theme
