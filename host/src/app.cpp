#include "app.h"

#include <utility>

#include "clock_text.h"
#include "hearthmap/ui/fonts.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/theme.h"

namespace hearthmap::host {

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"  // lv_image_header_t bit-fields
#endif
static void describe_rgb565(lv_image_dsc_t& dsc, const ui::BulkVector<Rgb565>& pixels,
                            std::int32_t w, std::int32_t h) {
  dsc = lv_image_dsc_t{};
  dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  dsc.header.w = static_cast<std::uint32_t>(w);
  dsc.header.h = static_cast<std::uint32_t>(h);
  dsc.header.stride = static_cast<std::uint32_t>(w) * 2U;
  dsc.data_size = static_cast<std::uint32_t>(pixels.size() * sizeof(Rgb565));
  dsc.data = reinterpret_cast<const std::uint8_t*>(pixels.data());
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

App::App(lv_obj_t* parent, Config config, Readings readings, Timestamp now, int utc_offset_minutes,
         const ui::ImageProvider* photos, std::size_t pulse_memory_bytes, ui::Worker* worker,
         ui::PresentTable* present_table)
    : config_(std::move(config)),
      readings_(std::move(readings)),
      now_(now),
      utc_offset_minutes_(utc_offset_minutes),
      state_(initial_ui_state(config_)),
      raster_(config_),
      parent_(parent) {
  build_room_mask(config_, mask_);
  build_luts();
  heat_pixels_.assign(raster_.pixel_count(), 0);
  // One ring per kept series (plants' moisture, climate pins' temperature and humidity), all in
  // one block from the memory port, as the device holds them.
  const std::size_t ring_codes = HistoryRing::storage_size(kDefaultHistoryBuckets);
  history_series(config_, history_.series);
  history_storage_.assign(history_.series.size() * ring_codes, kHistoryMissing);
  for (std::size_t i = 0; i < history_.series.size(); ++i) {
    HistorySeries& s = history_.series[i];
    s.ring = HistoryRing(history_storage_.data() + i * ring_codes, kDefaultHistoryBuckets,
                         kDefaultHistoryBucketSeconds,
                         history_encoding(s.role, config_.temperature_unit));
  }
  describe_rgb565(heat_dsc_, heat_pixels_, raster_.width(), raster_.height());
  deps_.fonts = ui::builtin_fonts();
  deps_.sink = this;
  deps_.photos = photos;
  deps_.pulse_memory_bytes = pulse_memory_bytes;
  deps_.worker = worker;
  deps_.present_table = present_table;
  build_screen();
}

void App::build_luts() {
  // The heat field's colours: the current theme's palette (D-084).
  for (std::size_t i = 0; i < kLayerCount; ++i) {
    build_colour_lut(config_.layers[i].band, ui::theme::current().heat_palette,
                     kDefaultColourLutSize, luts_[i]);
  }
}

void App::build_screen() {
  screen_ = std::make_unique<ui::Screen>(parent_, config_, &heat_dsc_, deps_);
  // The map bake (walls and labels) before the first image, so that image carries it.
  while (screen_->prepare_step()) {
  }
  heat_layer_.reset();  // drawn again in the current colours, over the new bake
  refresh();
}

bool App::set_theme(ui::theme::ThemeId id, const std::function<void()>& torn_down) {
  if (ui::theme::current().id == id) return true;
  // The old Screen first: it revokes every piece in the present table, collects its job from the
  // worker and frees its sprites before anything of the new theme is allocated (D-084). This is
  // the Screen's half of the panel's switch only: the host has no presenter task to stop first
  // and no heat job on a worker (components/hearthmap/theme_switch.h has the panel's steps).
  screen_.reset();
  if (torn_down) torn_down();
  const bool selected = ui::theme::select(id);
  if (selected) build_luts();
  build_screen();
  return selected;
}

HistorySource App::history_source() const {
  HistorySource s{&history_, screen_ ? screen_->history_columns() : 0, utc_offset_minutes_ * 60};
  // The soil rule's plateau windows (D-086): the host's time zone is a fixed offset.
  s.mornings = morning_windows_fixed(now_, utc_offset_minutes_ * 60);
  return s;
}

void App::render_heat(Layer layer) {
  // vm_ was built just before, from the same inputs: the soil rule's judgement is reused.
  heat_samples(config_, readings_, now_, layer, samples_, history_source(), &vm_);
  compute_heat_field(config_, mask_, samples_, field_);
  ui::colour_cells(field_, luts_[index_of(layer)], cell_colours_);
  raster_.render(field_, cell_colours_, heat_pixels_.data());
  heat_baked_ = screen_->bake_rows(heat_pixels_.data(), raster_.width(), 0, raster_.height());
  screen_->invalidate_heat();
  heat_layer_ = layer;
}

void App::refresh() {
  // As the device does: the readings go into each plant's ring once per minute of the clock.
  // Other refreshes in the same minute (taps, tab changes) only advance, so a reading is not
  // weighted again in its bucket's mean.
  const Timestamp minute = now_ / 60 - (now_ % 60 < 0 ? 1 : 0);
  if (observed_minute_ != minute) {
    observe_history(config_, readings_, now_, history_);
    observed_minute_ = minute;
  } else {
    advance_history(history_, now_);
  }
  build_view_model(config_, readings_, now_, state_, vm_, history_source());
  if (feedback_offered_) show_feedback(config_, feedback_, feedback_ms_, vm_);
  if (heat_layer_ != vm_.active_layer) render_heat(vm_.active_layer);
  ui::HeaderText header{clock_text(now_, utc_offset_minutes_), ui::summary_text(vm_.summary)};
  ui::SourceStatus status;
  status.heat_baked = heat_baked_;
  screen_->update(vm_, header, now_, status);
  // The host has no frame budget: prepare every pulse sprite now (the device slices this).
  while (screen_->prepare_step()) {
  }
}

std::size_t App::process_events() {
  std::vector<UiEvent> events;
  events.swap(pending_);
  for (const UiEvent& e : events) {
    if (e.type == UiEvent::Type::Feedback && state_.selected_pin) {
      // The button on the selected pin's detail (D-086): the FeedbackButton's, not UiState's.
      for (std::size_t i = 0; i < config_.pins.size(); ++i) {
        if (config_.pins[i].id != *state_.selected_pin) continue;
        const std::optional<FeedbackCommit> c =
            feedback_.press(i, feedback_ms_, feedback_can_record_);
        if (c && c->record) ++feedback_records_;
      }
    }
    state_ = apply(config_, state_, e);
  }
  if (!events.empty()) refresh();
  return events.size();
}

void App::seed_history(const FixtureHistory& history) {
  const auto bucket = static_cast<Timestamp>(kDefaultHistoryBucketSeconds);
  const Timestamp present = now_ - (((now_ % bucket) + bucket) % bucket);  // now's bucket start
  for (const HistorySeries& s : history_.series) {
    for (const EntityBinding& b : config_.pins[s.pin].entities) {
      if (b.role != s.role) continue;
      const auto it = history.find(b.entity_id);
      if (it == history.end()) continue;
      // The last value is the bucket completed just before now's.
      const auto n = static_cast<Timestamp>(it->second.size());
      for (Timestamp k = 0; k < n; ++k) {
        const std::optional<double>& v = it->second[static_cast<std::size_t>(k)];
        if (!v) continue;
        hearthmap::seed_history(config_, s.pin, s.role, now_, present - (n - k) * bucket,
                                kDefaultHistoryBucketSeconds, *v, history_);
      }
    }
  }
  heat_layer_.reset();  // the soil rule reads history, so the image may change: rebuild it
  refresh();
}

void App::set_layer(Layer layer) {
  state_ = apply(config_, state_, UiEvent::select_layer(layer));
  refresh();
}

void App::offer_feedback(bool can_record) {
  feedback_offered_ = true;
  feedback_can_record_ = can_record;
  refresh();
}

void App::advance_feedback(std::uint32_t ms) {
  feedback_ms_ += ms;
  const std::optional<FeedbackCommit> c = feedback_.tick(feedback_ms_, feedback_can_record_);
  if (c && c->record) ++feedback_records_;
  refresh();
}

void App::set_readings(Readings readings, Timestamp now) {
  readings_ = std::move(readings);
  now_ = now;
  heat_layer_.reset();  // the image is drawn from the readings: rebuild it
  refresh();
}

}  // namespace hearthmap::host
