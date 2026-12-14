// view_model.h — everything the screen shows, as a pure function of its inputs.
//
//   build_view_model(config, readings, now, ui_state) -> ViewModel
//   hit_test(config, canvas point)                    -> what a tap on the map landed on
//   apply(config, ui_state, event)                    -> the next ui_state
//
// ui_lvgl renders a ViewModel and diffs consecutive ones; it decides nothing itself. The same
// inputs always produce the same ViewModel, so the host renderer's golden images are a test of
// this file as much as of the drawing.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hearthmap/config.h"
#include "hearthmap/feedback.h"
#include "hearthmap/geometry.h"
#include "hearthmap/heat_field.h"
#include "hearthmap/history.h"
#include "hearthmap/readings.h"
#include "hearthmap/severity.h"
#include "hearthmap/soil_rule.h"

namespace hearthmap {

// ---------------------------------------------------------------------------------------------
// UI state and events
// ---------------------------------------------------------------------------------------------

/// The only state the UI holds. Everything else is derived.
struct UiState {
  Layer active_layer = Layer::Temperature;
  /// The selected pin, by pin id, or nullopt when none is. Its detail is shown while it is
  /// selected (ViewModel::overlay; the panel's placement is detail_placement(), D-083), and a
  /// UI may mark the pin on the map from it.
  std::optional<std::string> selected_pin;
};

/// The initial UiState for a config: default_layer, nothing selected.
inline UiState initial_ui_state(const Config& config) {
  return UiState{config.default_layer, std::nullopt};
}

/// Something the user did. Construct with the named factories; a UI turns what was touched
/// into one with route_touch() (below), which says which events each placement allows.
struct UiEvent {
  enum class Type : std::uint8_t {
    TapMap,       ///< A tap inside the map image; `point` in canvas pixels.
    SelectLayer,  ///< A layer tab was tapped; `layer`.
    TapHudItem,   ///< A HUD row was tapped; `pin_id`.
    CloseDetail,  ///< The detail's own close control (the sidebar's back pill, the takeover's ×).
    /// The detail's feedback button (D-086), for the selected pin. Not a UiState change: apply()
    /// leaves the state as it is; the embedder hands it to its FeedbackButton.
    Feedback,
  };

  Type type = Type::CloseDetail;
  CanvasPoint point;
  Layer layer = Layer::Temperature;
  std::string pin_id;

  static UiEvent tap_map(CanvasPoint p) { return UiEvent{Type::TapMap, p, {}, {}}; }
  static UiEvent select_layer(Layer l) { return UiEvent{Type::SelectLayer, {}, l, {}}; }
  static UiEvent tap_hud_item(std::string id) {
    return UiEvent{Type::TapHudItem, {}, {}, std::move(id)};
  }
  static UiEvent close_detail() { return UiEvent{}; }
  static UiEvent feedback() { return UiEvent{Type::Feedback, {}, {}, {}}; }
};

// ---------------------------------------------------------------------------------------------
// Hit-testing
// ---------------------------------------------------------------------------------------------

/// Pin touch target radius in canvas pixels: about 5 mm on a 10.1" 1280x800 panel.
inline constexpr double kDefaultPinHitRadiusPx = 32.0;

struct HitResult {
  enum class Kind : std::uint8_t { None, Pin, Room };
  Kind kind = Kind::None;
  std::size_t index = 0;  ///< Index into Config::pins or Config::rooms; meaningless for None.
};

/// What a tap at `point` (canvas pixels) lands on.
/// - Outside canvas.map_area: None.
/// - Else the pin with the smallest canvas-pixel distance <= radius_px; ties go to the pin
///   earlier in config order. Pins of every kind are hittable whichever layer is active.
/// - Else the first room in config order whose polygon contains the point (in map space).
/// - Else None.
HitResult hit_test(const Config& config, CanvasPoint point,
                   double radius_px = kDefaultPinHitRadiusPx);

/// The next UiState. apply() does not rely on route_touch(): it stays total.
/// - TapMap: hit a pin -> selected_pin = that pin, unless it is already the selected one, in
///   which case the selection clears (a second tap toggles). Hit a room or nothing -> clears.
///   With the sidebar, which never covers the map, this is how a tap on another pin switches
///   the detail in place (D-083).
/// - SelectLayer: active_layer = layer when that layer is enabled, else unchanged. The
///   selection stays as it is.
/// - TapHudItem: selected_pin = pin_id when it names a pin in config, else unchanged.
/// - CloseDetail: selected_pin = nullopt.
/// - Feedback: unchanged (the embedder's FeedbackButton takes it, D-086).
UiState apply(const Config& config, const UiState& state, const UiEvent& event);

// ---------------------------------------------------------------------------------------------
// Tap routing (docs/decisions.md D-013, amended by D-083)
// ---------------------------------------------------------------------------------------------

/// What a touch landed on, as the UI's widgets know it. LVGL's own hit-testing finds the widget;
/// which event (if any) that touch becomes is route_touch()'s decision, not the widget's.
struct Touch {
  enum class Target : std::uint8_t {
    Map,             ///< The map; `point` in canvas pixels.
    LayerTab,        ///< A layer tab; `layer`.
    HudRow,          ///< A thirsty-plant row; `pin_id`.
    DetailClose,     ///< The detail's close control: the sidebar's back pill, the takeover's ×.
    DetailBody,      ///< Anywhere else on the detail panel.
    DetailFeedback,  ///< The detail's feedback button (shown only when the embedder offers it).
  };
  Target target = Target::Map;
  CanvasPoint point;
  Layer layer = Layer::Temperature;
  std::string pin_id;

  static Touch map(CanvasPoint p) { return Touch{Target::Map, p, {}, {}}; }
  static Touch layer_tab(Layer l) { return Touch{Target::LayerTab, {}, l, {}}; }
  static Touch hud_row(std::string id) { return Touch{Target::HudRow, {}, {}, std::move(id)}; }
  static Touch detail_close() { return Touch{Target::DetailClose, {}, {}, {}}; }
  static Touch detail_body() { return Touch{Target::DetailBody, {}, {}, {}}; }
  static Touch detail_feedback() { return Touch{Target::DetailFeedback, {}, {}, {}}; }
};

/// The event a touch sends, or nullopt for none. `detail_open`: the detail of a selected pin is
/// on screen (the view model's `overlay` was present at the last update).
/// - Nothing open: Map -> TapMap; LayerTab -> SelectLayer; HudRow -> TapHudItem; DetailClose
///   and DetailBody -> none (the panel is not shown).
/// - Open as a Sidebar, which is not modal (the map stays visible and live): Map -> TapMap,
///   which apply() turns into "switch to that pin", "close" (the selected pin again, a room or
///   empty map); LayerTab -> SelectLayer (the selection is kept); HudRow -> TapHudItem;
///   DetailClose -> CloseDetail; DetailBody -> none.
/// - Open as a Takeover, which is modal (the map is not visible): DetailClose -> CloseDetail;
///   everything else -> none.
/// - DetailFeedback, in either placement: Feedback while the detail is open, none otherwise (it
///   is on the detail, so the takeover's modality does not hide it).
std::optional<UiEvent> route_touch(DetailPlacement placement, bool detail_open, const Touch& touch);

// ---------------------------------------------------------------------------------------------
// The view model
// ---------------------------------------------------------------------------------------------

struct PinView {
  std::size_t pin_index = 0;  ///< Into Config::pins; ViewModel::pins is in config order.
  CanvasPoint position;       ///< Pin centre in canvas pixels.
  /// The assessment of the pin's primary role (primary_role(kind)). Its severity is the pin's
  /// badge; for plant and soil pins its value is thirst.
  Assessment primary;
  /// True when the pin feeds the active layer through any binding (feeds_layer()). Pins that
  /// do not are drawn dimmed but stay tappable.
  bool on_active_layer = false;
  /// The value to print on the pin for the active layer: the assessed value of the binding
  /// that feeds the active layer, when on_active_layer and that binding is Fresh.
  std::optional<double> active_value;
  /// Severity for the active layer's binding when on_active_layer, else primary.severity.
  Severity active_severity = Severity::Stale;
  /// With config.soil.rule Plateau, for a plant or soil pin: what the pilot rule found
  /// (soil_rule.h, D-086), and `primary` is already judged on its effective moisture (value =
  /// 1 - effective, severity re-classified), so the badge, the ring, the room's pulse, the HUD and
  /// the detail all follow it. Stale readings stay stale. nullopt with the Raw rule, and for
  /// every other kind.
  std::optional<SoilRuleResult> soil;
};

struct RoomView {
  std::size_t room_index = 0;  ///< Into Config::rooms; ViewModel::rooms is in config order.
  /// Ok = no pulse; Warn or Danger = pulse at that level. The worst severity, by rank(), over
  /// the active-layer assessments of pins in this room that feed the active layer, with Stale
  /// counted as Ok (a silent sensor shows on its pin, it does not pulse a room). Never Stale.
  /// Disabled active layer: always Ok. (docs/decisions.md D-008.)
  Severity pulse = Severity::Ok;
};

struct HudItem {
  std::size_t pin_index = 0;           ///< Into Config::pins; always a Plant pin.
  double thirst = 0.0;                 ///< 0..1, the fresh primary value.
  Severity severity = Severity::Warn;  ///< Warn or Danger.
};

/// Plants that need water, worst first (docs/decisions.md D-009).
/// Candidates: Plant pins whose primary assessment is Fresh and on the dry side, where "dry
/// side" means s = classify(*primary.band, thirst) is Warn or Danger AND thirst >
/// primary.band->comfort_max (it does not refer to warn_above, which may be absent; a too-wet
/// plant is not listed). HudItem::severity is that s. Order: Danger before Warn, then thirst
/// descending, then config order. `items` holds at most config.hud.max_items; `overflow`
/// counts the candidates left out ("+N more"). The HUD is independent of the active layer and
/// of whether the soil layer is enabled: it classifies the band itself rather than reading
/// primary.severity, which is Ok while the soil layer is disabled (D-020).
struct Hud {
  std::vector<HudItem> items;
  std::size_t overflow = 0;
};

/// The selected pin's detail ("overlay" in the names below: it was a card floating over the map
/// until D-083 moved it beside the map or over the whole canvas; the data is unchanged).
/// Bytes reserved for each detail row's unit when the row is created (see build_view_model()'s
/// allocation contract). Real units ("°C", "%", "µg/m³", "ppm") fit with room to spare.
inline constexpr std::size_t kOverlayUnitCapacity = 16;

/// One row of the detail: a bound role and what is known about it.
struct OverlayRow {
  Assessment assessment;                  ///< role, freshness, value, raw, severity.
  std::string unit;                       ///< From the reading when present, else empty.
  std::optional<Timestamp> last_updated;  ///< From the reading when present.
};

struct OverlayView {
  std::size_t pin_index = 0;
  /// One row per binding, ordered by the Role enum (Temperature, Humidity, Moisture, Co2, Pm25,
  /// Voc, Battery), never by binding or JSON key order, which a source need not preserve
  /// (D-019). PredictedDryAt is omitted (reserved, not shown in v1). Rows for roles whose
  /// layer is disabled still appear, with their values, unjudged (D-020).
  std::vector<OverlayRow> rows;
};

/// The top bar's house summary as numbers (D-030, D-049); ui_lvgl's summary_text() words it
/// ("House 21.4°   52% RH   PM2.5 6"). Each part is the mean over pins in indoor rooms (a pin
/// whose room id is unknown counts as outdoor) of Fresh assessments (assess()):
/// - temperature, humidity: of that role, only where it feeds its layer on that pin kind
///   (feeds_layer(): a plant's pot probe does not);
/// - pm25: of every PM2.5 binding (any kind; no layer reads PM2.5 yet, D-003).
/// A part with no fresh reading is nullopt. Independent of the active layer and of whether a
/// layer is enabled. Allocates nothing.
struct HouseSummary {
  std::optional<double> temperature;
  std::optional<double> humidity;
  std::optional<double> pm25;
};

/// house_summary() for (config, readings, now).
HouseSummary house_summary(const Config& config, const Readings& readings, Timestamp now);

struct ViewModel {
  /// The layer actually shown: ui_state.active_layer when enabled, else config.default_layer
  /// (D-020). Never the requested layer when that one is disabled.
  Layer active_layer = Layer::Temperature;
  std::vector<Layer> tabs;  ///< Enabled layers, in Layer enum order.
  std::vector<PinView> pins;
  std::vector<RoomView> rooms;
  Hud hud;
  /// The selected pin's detail: present when ui_state.selected_pin names a pin in config; an
  /// unknown id yields nullopt.
  std::optional<OverlayView> overlay;
  /// house_summary(config, readings, now).
  HouseSummary summary;
  /// The detail's graphs (history.h, D-081): [0] the main one, [1] a second, smaller one.
  /// A plant or soil pin keeps one series (moisture, in [0]). A temperature or humidity pin keeps
  /// temperature and humidity where it binds them: [0] is the one feeding the active layer, or,
  /// on a layer it feeds neither, its primary role's (the other one where that is not kept); [1]
  /// the other. A pin of another kind, no selection, or no HistorySource: neither is kept. A graph
  /// is available when at least two completed samples lie in its window; otherwise the UI says
  /// "No history yet". Kept here rather than in OverlayView so the columns' storage outlives
  /// clearing the selection (see the allocation contract below).
  std::array<HistoryView, 2> overlay_history;
  /// The detail's feedback button (D-086): what it shows, or nullopt for no button. Never filled
  /// by build_view_model(), which clears it: the embedder offers the button by calling
  /// show_feedback() after each build, so forgetting to shows no button rather than a stale one.
  std::optional<FeedbackPhase> detail_feedback;
};

/// Everything the screen shows for (config, readings, now, ui_state), written into `out`,
/// reusing its vectors' and strings' storage. Allocation (D-022): once warmed up with the same
/// config, a rebuild does not allocate while the selection is unchanged (ui_state.selected_pin
/// the same as on the previous rebuild into `out`; readings, now and the active layer may change,
/// including readings going missing, arriving, or making any number of plants thirsty), provided
/// no reading shown in the detail has a unit longer than kOverlayUnitCapacity bytes. A longer
/// unit is still shown in full but may allocate. Selecting a pin may allocate once (each row's
/// unit is reserved to kOverlayUnitCapacity then); clearing it releases its rows. If
/// ui_state.active_layer is disabled, the view model uses config.default_layer instead
/// (ViewModel::active_layer says which). `history` fills ViewModel::overlay_history
/// (history_view() at `now`), and with config.soil.rule Plateau feeds the soil rule
/// (PinView::soil): its moisture rings and `mornings`; the rule allocates nothing. Both graphs'
/// columns are reserved to history.columns on the first build into `out` that has a HistorySource
/// and kept, so the contract above holds with it from then on, through selections made and cleared
/// and histories appearing and ageing out.
void build_view_model(const Config& config, const Readings& readings, Timestamp now,
                      const UiState& ui_state, ViewModel& out, const HistorySource& history = {});

/// Offers the detail's feedback button (D-086): with the detail open on a plant or soil pin,
/// vm.detail_feedback = button.phase(that pin, now_ms); otherwise nullopt (climate pins have no
/// button). Call after build_view_model(), only when the embedder can take presses.
void show_feedback(const Config& config, const FeedbackButton& button, std::uint32_t now_ms,
                   ViewModel& vm);

/// Returning form of build_view_model(); allocates.
ViewModel build_view_model(const Config& config, const Readings& readings, Timestamp now,
                           const UiState& ui_state);

/// Heat samples for `layer`, written into `out` (cleared first, storage reused): one per
/// binding that feeds `layer` (feeds_layer()) and is Fresh, at the pin's position and room,
/// except a pot whose moisture verdict is held (SoilRuleResult::held: a dry verdict waiting for
/// its history under the plateau rule), which contributes no sample, whether its judgement is
/// reused from `judged` or made here. The value is the assessed value as float (thirst for the
/// soil layer; with config.soil.rule Plateau, the thirst of the effective moisture, from
/// `history` as in build_view_model()). Empty when
/// `layer` is disabled. Pins in outdoor rooms are included; compute_heat_field() ignores them, so
/// the outdoor rule lives in one place. Pins whose room id is unknown are skipped (validate() makes
/// that impossible in a usable config). `judged`: the view model build_view_model() has just
/// built from the same config, readings, now and history; a pot the soil rule judged there
/// (PinView::soil) takes its judged assessment from it rather than running the rule again, so
/// the rule runs once per pot per refresh. Without it, the rule runs here.
void heat_samples(const Config& config, const Readings& readings, Timestamp now, Layer layer,
                  std::vector<HeatSample>& out, const HistorySource& history = {},
                  const ViewModel* judged = nullptr);

/// Returning form of heat_samples(); allocates.
std::vector<HeatSample> heat_samples(const Config& config, const Readings& readings, Timestamp now,
                                     Layer layer, const HistorySource& history = {});

}  // namespace hearthmap
