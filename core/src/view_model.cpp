// view_model.cpp — hit-testing, UI state transitions and the view model (view_model.h).
#include "hearthmap/view_model.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "hearthmap/calibration.h"

namespace hearthmap {
namespace {

constexpr Role kAllRoles[] = {Role::Temperature, Role::Humidity,      Role::Moisture,
                              Role::Co2,         Role::Pm25,          Role::Voc,
                              Role::Battery,     Role::PredictedDryAt};
constexpr Layer kAllLayers[] = {Layer::Temperature, Layer::Humidity, Layer::Soil, Layer::Air};

std::optional<std::size_t> find_pin(const Config& config, const std::string& id) {
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    if (config.pins[i].id == id) return i;
  }
  return std::nullopt;
}

std::optional<std::size_t> find_room(const Config& config, const std::string& id) {
  for (std::size_t i = 0; i < config.rooms.size(); ++i) {
    if (config.rooms[i].id == id) return i;
  }
  return std::nullopt;
}

// The role through which `pin` feeds `layer`, if any. A layer is fed by exactly one role, and
// a pin binds each role at most once, so there is at most one such binding.
std::optional<Role> feeding_role(const Pin& pin, Layer layer) {
  for (const auto& b : pin.entities) {
    if (layer_of(b.role) == layer && feeds_layer(pin.kind, b.role)) return b.role;
  }
  return std::nullopt;
}

// An Assessment for a binding the pin should have but does not (only in an invalid config).
Assessment missing_assessment(Role role) {
  Assessment a;
  a.role = role;
  a.freshness = Freshness::Missing;
  a.severity = Severity::Stale;
  return a;
}

// The pilot soil rule (soil_rule.h, D-086) for pin `index`, whose primary assessment is `a`:
// nullopt with the Raw rule or for a pin that is not a pot; otherwise the rule's result, and `a`
// re-judged on the effective moisture when that came from the plateau and the live reading is on
// the dry side (judge_on_effective()); the result's `effective` and `from_plateau` then say what
// `a` was judged on. Otherwise `a` is left exactly as assess() made it, and `effective` is the
// live reading.
std::optional<SoilRuleResult> soil_judgement(const Config& config, std::size_t index, Assessment& a,
                                             Timestamp now, const HistorySource& source) {
  if (config.soil.rule != SoilRule::Plateau || a.role != Role::Moisture) return std::nullopt;
  const Pin& pin = config.pins[index];
  if (!pin.calibration) return std::nullopt;
  const HistoryRing* ring =
      source.history != nullptr ? source.history->find(index, Role::Moisture) : nullptr;
  std::optional<double> live;
  if (a.freshness == Freshness::Fresh && a.value) live = 1.0 - *a.value;
  const double span = std::fabs(pin.calibration->wet - pin.calibration->dry);
  SoilRuleResult r =
      plateau_rule(ring != nullptr ? *ring : HistoryRing{}, live, source.mornings, now, span);
  // The plateau lifts a dry-side verdict only (judge_on_effective()); otherwise the pot is
  // judged, and shown, on its live reading.
  if (r.from_plateau && r.effective && judge_on_effective(config, a, *r.effective)) {
    r.effective = 1.0 - *a.value;
  } else {
    r.from_plateau = false;
    r.effective = r.live;
  }
  // A pot whose history is still arriving (after a reboot, before its seed) is not called dry on
  // its live reading alone: the verdict is held until the history arrives or the wait ends. A
  // pot with a usable P is exempt, whether or not E came from it (a P below the live reading
  // leaves E = live): it was judged with its history, so one already dry at dawn shows dry.
  // "Dry" is the band's own classification, as hud_candidate() makes it, not `a.severity`: on
  // a disabled soil layer assess() leaves that Ok, yet the HUD still lists the plant.
  if (!r.plateau && a.freshness == Freshness::Fresh && a.value && a.band &&
      *a.value > a.band->comfort_max && classify(*a.band, *a.value) != Severity::Ok &&
      source.history != nullptr && source.history->pending(index, Role::Moisture)) {
    a.severity = Severity::Ok;
    r.held = true;
  }
  return r;
}

Layer shown_layer(const Config& config, Layer requested) {
  return config.layer(requested).enabled ? requested : config.default_layer;
}

// HUD candidacy (docs/decisions.md D-009 with ruling R2): a fresh plant whose thirst is past
// the dry edge of its comfort band and whose severity is Warn or Danger. The severity is
// classified here from the effective band rather than taken from the assessment, so the HUD
// does not depend on the active layer or on whether the soil layer is enabled.
std::optional<HudItem> hud_candidate(const Config& config, std::size_t index,
                                     const Assessment& primary) {
  const Pin& pin = config.pins[index];
  if (pin.kind != PinKind::Plant) return std::nullopt;
  if (primary.freshness != Freshness::Fresh || !primary.value || !primary.band) {
    return std::nullopt;
  }
  const double thirst_value = *primary.value;
  if (!(thirst_value > primary.band->comfort_max)) return std::nullopt;
  const Severity s = classify(*primary.band, thirst_value);
  if (s != Severity::Warn && s != Severity::Danger) return std::nullopt;
  return HudItem{index, thirst_value, s};
}

// Fills `hud` in place. The candidates are collected straight into hud.items, sorted, then cut
// to the cap; the storage is reserved for every Plant pin, so a warmed-up rebuild does not
// allocate whichever plants are thirsty.
void build_hud(const Config& config, const std::vector<PinView>& pins, Hud& hud) {
  hud.items.clear();
  // Every Plant pin is a possible candidate, and all candidates are collected before the cut
  // to max_items, so reserve for all of them: a no-op once warm, whatever the readings were
  // then, so plants turning thirsty later never allocates.
  std::size_t plants = 0;
  for (const auto& pin : config.pins) {
    if (pin.kind == PinKind::Plant) ++plants;
  }
  hud.items.reserve(plants);
  for (const auto& pv : pins) {
    if (pv.soil && pv.soil->held) continue;  // its dry verdict waits for its history (D-086)
    if (auto item = hud_candidate(config, pv.pin_index, pv.primary)) hud.items.push_back(*item);
  }
  // Danger before Warn, then thirst descending, ties in config order (the order collected).
  // A stable insertion sort: no allocation (std::stable_sort may allocate a buffer, D-022), and
  // n is at most the 256 pins validate() allows.
  auto before = [](const HudItem& a, const HudItem& b) {
    if (rank(a.severity) != rank(b.severity)) return rank(a.severity) > rank(b.severity);
    return a.thirst > b.thirst;
  };
  for (std::size_t i = 1; i < hud.items.size(); ++i) {
    const HudItem item = hud.items[i];
    std::size_t j = i;
    for (; j > 0 && before(item, hud.items[j - 1]); --j) hud.items[j] = hud.items[j - 1];
    hud.items[j] = item;
  }
  const std::size_t cap =
      config.hud.max_items > 0 ? static_cast<std::size_t>(config.hud.max_items) : 0;
  const std::size_t shown = std::min(cap, hud.items.size());
  hud.overflow = hud.items.size() - shown;
  hud.items.resize(shown);  // shrinking keeps the capacity
}

// Fills `view` in place, reusing its rows' storage (and each row's unit string, reserved to
// kOverlayUnitCapacity when the row is created).
void build_overlay(const Config& config, const PinView& pv, const Readings& readings, Timestamp now,
                   OverlayView& view) {
  const std::size_t index = pv.pin_index;
  const Pin& pin = config.pins[index];
  const Role primary = primary_role(pin.kind);
  view.pin_index = index;
  std::size_t n = 0;
  // Rows in Role enum order, never binding order (D-019).
  for (Role role : kAllRoles) {
    if (role == Role::PredictedDryAt) continue;  // reserved, not shown in v1
    const EntityBinding* binding = find_binding(pin, role);
    if (binding == nullptr) continue;
    if (view.rows.size() <= n) {
      view.rows.emplace_back();
      view.rows.back().unit.reserve(kOverlayUnitCapacity);  // a unit arriving later fits
    }
    OverlayRow& row = view.rows[n++];
    // The primary row is the pin's own assessment, as judged for its badge (the soil rule's
    // effective moisture with the Plateau rule; assess() itself otherwise).
    row.assessment =
        role == primary
            ? pv.primary
            : assess(config, pin, role, readings, now).value_or(missing_assessment(role));
    if (const Reading* r = readings.find(binding->entity_id)) {
      row.unit.assign(r->unit);
      row.last_updated = r->last_updated;
    } else {
      row.unit.clear();
      row.last_updated.reset();
    }
  }
  view.rows.resize(n);
}

// The overlay's graphs (D-081): which series go where, and each one's comfort band.
void build_overlay_history(const Config& config, const OverlayView& view, Layer active,
                           Timestamp now, const HistorySource& source,
                           std::array<HistoryView, 2>& out) {
  HistoryViewSpec spec;
  spec.unit = config.temperature_unit;
  spec.columns = source.columns;
  spec.utc_offset_seconds = source.utc_offset_seconds;
  const Pin& pin = config.pins[view.pin_index];
  std::array<Role, 2> roles{};
  std::size_t n = source.history != nullptr ? history_roles(pin, roles) : 0;
  // Only the series the embedder kept.
  std::size_t kept = 0;
  for (std::size_t k = 0; k < n; ++k) {
    if (source.history->find(view.pin_index, roles[k]) != nullptr) roles[kept++] = roles[k];
  }
  n = kept;
  if (n == 2) {
    // The active layer's quantity leads; else the pin's primary role.
    Role lead = roles[0];
    if (layer_of(roles[1]) == active) {
      lead = roles[1];
    } else if (layer_of(roles[0]) != active && primary_role(pin.kind) == roles[1]) {
      lead = roles[1];
    }
    if (lead == roles[1]) std::swap(roles[0], roles[1]);
  }
  bool outdoor = false;
  for (const Room& r : config.rooms) {
    if (r.id == pin.room_id) outdoor = r.outdoor;
  }
  for (std::size_t g = 0; g < 2; ++g) {
    if (g >= n) {
      spec.role = Role::Moisture;
      spec.band.reset();
      spec.columns = 0;
      history_view(HistoryRing{}, now, spec, out[g]);
      spec.columns = source.columns;
      continue;
    }
    spec.role = roles[g];
    spec.band.reset();
    for (const OverlayRow& row : view.rows) {
      if (row.assessment.role != roles[g] || !row.assessment.band) continue;
      const Band& b = *row.assessment.band;
      if (roles[g] == Role::Moisture) {
        auto moist = [](double thirst) {  // hundredths of a percent
          return static_cast<std::int16_t>(
              std::lround(std::min(1.0, std::max(0.0, 1.0 - thirst)) * 10000.0));
        };
        spec.band = std::make_pair(moist(b.comfort_max), moist(b.comfort_min));
      } else if (!outdoor) {
        auto t = [](double v) {
          return static_cast<std::int16_t>(
              std::lround(std::min(300.0, std::max(-300.0, v)) * 100.0));
        };
        spec.band = std::make_pair(t(b.comfort_min), t(b.comfort_max));
      }
    }
    history_view(*source.history->find(view.pin_index, roles[g]), now, spec, out[g]);
  }
}

}  // namespace

HitResult hit_test(const Config& config, CanvasPoint point, double radius_px) {
  HitResult result;
  if (!contains(config.canvas.map_area, point)) return result;

  double best = std::numeric_limits<double>::infinity();
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    const CanvasPoint c = to_canvas(config.canvas.map_area, config.pins[i].position);
    const double d = std::hypot(c.x - point.x, c.y - point.y);
    if (d <= radius_px && d < best) {  // strict: the earlier pin keeps a tie
      best = d;
      result = HitResult{HitResult::Kind::Pin, i};
    }
  }
  if (result.kind == HitResult::Kind::Pin) return result;

  const MapPoint m = to_map(config.canvas.map_area, point);
  for (std::size_t i = 0; i < config.rooms.size(); ++i) {
    if (point_in_polygon(config.rooms[i].polygon, m)) return HitResult{HitResult::Kind::Room, i};
  }
  return result;
}

UiState apply(const Config& config, const UiState& state, const UiEvent& event) {
  UiState next = state;
  switch (event.type) {
    case UiEvent::Type::TapMap: {
      const HitResult hit = hit_test(config, event.point);
      if (hit.kind == HitResult::Kind::Pin) {
        const std::string& id = config.pins[hit.index].id;
        if (state.selected_pin == id) {
          next.selected_pin.reset();
        } else {
          next.selected_pin = id;
        }
      } else {
        next.selected_pin.reset();
      }
      break;
    }
    case UiEvent::Type::SelectLayer:
      if (config.layer(event.layer).enabled) next.active_layer = event.layer;
      break;
    case UiEvent::Type::TapHudItem:
      if (find_pin(config, event.pin_id)) next.selected_pin = event.pin_id;
      break;
    case UiEvent::Type::CloseDetail: next.selected_pin.reset(); break;
    case UiEvent::Type::Feedback: break;
  }
  return next;
}

std::optional<UiEvent> route_touch(DetailPlacement placement, bool detail_open,
                                   const Touch& touch) {
  // A takeover covers the whole canvas while it is open: only its own close control answers.
  const bool modal = detail_open && placement == DetailPlacement::Takeover;
  switch (touch.target) {
    case Touch::Target::Map:
      if (modal) return std::nullopt;
      return UiEvent::tap_map(touch.point);
    case Touch::Target::LayerTab:
      if (modal) return std::nullopt;
      return UiEvent::select_layer(touch.layer);
    case Touch::Target::HudRow:
      if (modal) return std::nullopt;
      return UiEvent::tap_hud_item(touch.pin_id);
    case Touch::Target::DetailClose:
      if (!detail_open) return std::nullopt;
      return UiEvent::close_detail();
    case Touch::Target::DetailBody: return std::nullopt;
    case Touch::Target::DetailFeedback:
      if (!detail_open) return std::nullopt;
      return UiEvent::feedback();
  }
  return std::nullopt;
}

HouseSummary house_summary(const Config& config, const Readings& readings, Timestamp now) {
  struct Mean {
    double sum = 0.0;
    int count = 0;
    std::optional<double> value() const {
      return count > 0 ? std::optional<double>(sum / count) : std::nullopt;
    }
  };
  Mean temp;
  Mean hum;
  Mean pm;
  for (const Pin& pin : config.pins) {
    bool indoor = false;
    for (const Room& r : config.rooms) {
      if (r.id == pin.room_id) {
        indoor = !r.outdoor;
        break;
      }
    }
    if (!indoor) continue;
    for (Role role : {Role::Temperature, Role::Humidity, Role::Pm25}) {
      if (role != Role::Pm25 && !feeds_layer(pin.kind, role)) continue;
      const std::optional<Assessment> a = assess(config, pin, role, readings, now);
      if (!a || a->freshness != Freshness::Fresh || !a->value) continue;
      Mean& m = role == Role::Temperature ? temp : role == Role::Humidity ? hum : pm;
      m.sum += *a->value;
      ++m.count;
    }
  }
  return HouseSummary{temp.value(), hum.value(), pm.value()};
}

void show_feedback(const Config& config, const FeedbackButton& button, std::uint32_t now_ms,
                   ViewModel& vm) {
  vm.detail_feedback.reset();
  if (!vm.overlay || vm.overlay->pin_index >= config.pins.size()) return;
  if (primary_role(config.pins[vm.overlay->pin_index].kind) != Role::Moisture) return;
  vm.detail_feedback = button.phase(vm.overlay->pin_index, now_ms);
}

void build_view_model(const Config& config, const Readings& readings, Timestamp now,
                      const UiState& ui_state, ViewModel& out, const HistorySource& history) {
  out.detail_feedback.reset();  // the embedder's, after the build (show_feedback())
  out.summary = house_summary(config, readings, now);
  out.active_layer = shown_layer(config, ui_state.active_layer);
  const bool layer_enabled = config.layer(out.active_layer).enabled;
  out.tabs.clear();
  out.tabs.reserve(kLayerCount);  // a no-op once warm, whichever layers are enabled
  for (Layer l : kAllLayers) {
    if (config.layer(l).enabled) out.tabs.push_back(l);
  }

  out.pins.resize(config.pins.size());
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    const Pin& pin = config.pins[i];
    PinView& pv = out.pins[i];
    pv = PinView{};
    pv.pin_index = i;
    pv.position = to_canvas(config.canvas.map_area, pin.position);
    const Role primary = primary_role(pin.kind);
    pv.primary = assess(config, pin, primary, readings, now).value_or(missing_assessment(primary));
    pv.soil = soil_judgement(config, i, pv.primary, now, history);
    pv.active_severity = pv.primary.severity;
    const std::optional<Role> role =
        layer_enabled ? feeding_role(pin, out.active_layer) : std::nullopt;
    if (role) {
      pv.on_active_layer = true;
      const Assessment a =
          (*role == primary) ? pv.primary : *assess(config, pin, *role, readings, now);
      pv.active_severity = a.severity;
      if (a.freshness == Freshness::Fresh) pv.active_value = a.value;
    }
  }

  out.rooms.resize(config.rooms.size());
  for (std::size_t r = 0; r < config.rooms.size(); ++r) {
    RoomView& rv = out.rooms[r];
    rv = RoomView{};
    rv.room_index = r;
    if (!layer_enabled) continue;
    for (const auto& pv : out.pins) {
      if (!pv.on_active_layer || config.pins[pv.pin_index].room_id != config.rooms[r].id) {
        continue;
      }
      // Stale counts as Ok for pulsing (D-008); only Warn and Danger raise the pulse.
      if (pv.active_severity == Severity::Warn || pv.active_severity == Severity::Danger) {
        rv.pulse = worse(rv.pulse, pv.active_severity);
      }
    }
  }

  build_hud(config, out.pins, out.hud);

  std::optional<std::size_t> overlay_index;
  if (ui_state.selected_pin) overlay_index = find_pin(config, *ui_state.selected_pin);
  if (overlay_index) {
    if (!out.overlay) out.overlay.emplace();
    build_overlay(config, out.pins[*overlay_index], readings, now, *out.overlay);
  } else {
    out.overlay.reset();
  }
  // Sized once and kept, whether or not an overlay is open (the allocation contract).
  for (HistoryView& v : out.overlay_history) v.columns.reserve(history.columns);
  if (overlay_index) {
    build_overlay_history(config, *out.overlay, out.active_layer, now, history,
                          out.overlay_history);
  } else {
    for (HistoryView& v : out.overlay_history) history_view(HistoryRing{}, now, {}, v);
  }
}

ViewModel build_view_model(const Config& config, const Readings& readings, Timestamp now,
                           const UiState& ui_state) {
  ViewModel vm;
  build_view_model(config, readings, now, ui_state, vm);
  return vm;
}

void heat_samples(const Config& config, const Readings& readings, Timestamp now, Layer layer,
                  std::vector<HeatSample>& out, const HistorySource& history,
                  const ViewModel* judged) {
  out.clear();
  if (!config.layer(layer).enabled) return;
  for (std::size_t index = 0; index < config.pins.size(); ++index) {
    const Pin& pin = config.pins[index];
    const std::optional<Role> role = feeding_role(pin, layer);
    if (!role) continue;
    const std::optional<std::size_t> room = find_room(config, pin.room_id);
    if (!room || *room > static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max())) {
      continue;
    }
    // The room's soil colour follows E: from the view model just built when it judged this pot
    // (the rule runs once per refresh), else judged here.
    const bool reuse = judged != nullptr && *role == Role::Moisture &&
                       index < judged->pins.size() && judged->pins[index].soil.has_value();
    std::optional<Assessment> a = reuse ? std::optional<Assessment>(judged->pins[index].primary)
                                        : assess(config, pin, *role, readings, now);
    if (!a || a->freshness != Freshness::Fresh || !a->value) continue;
    bool held = false;
    if (reuse) {
      held = judged->pins[index].soil->held;
    } else if (const auto r = soil_judgement(config, index, *a, now, history)) {
      held = r->held;
    }
    // A pot whose dry verdict is held for its history shows ok on its pin, so it contributes no
    // sample: the room's colour must not read dry from the live thirst it is not judged on.
    if (held) continue;
    HeatSample s;
    s.position = to_float(pin.position);
    s.room_index = static_cast<std::int16_t>(*room);
    s.value = static_cast<float>(*a->value);
    out.push_back(s);
  }
}

std::vector<HeatSample> heat_samples(const Config& config, const Readings& readings, Timestamp now,
                                     Layer layer, const HistorySource& history) {
  std::vector<HeatSample> samples;
  heat_samples(config, readings, now, layer, samples, history, nullptr);
  return samples;
}

}  // namespace hearthmap
