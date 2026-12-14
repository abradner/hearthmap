#include "hearthmap_component.h"

#include "stall_monitor.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

#include "esp_heap_caps.h"
#include "esphome/components/api/api_server.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "heap_watch.h"
#include "hearthmap/ui/fonts.h"
#include "hearthmap/ui/format.h"
#include "hearthmap/ui/memory.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap_gen/photos.h"
#include "local_offset.h"
#include "present_plan.h"
#include "psram_memory.h"
#include "readings_ingest.h"
#include "sdkconfig.h"

namespace esphome::hearthmap_panel {

static const char* const TAG = "hearthmap";

namespace {

// Work per loop() call: steps run until this much time has gone, then loop() returns so the
// watchdog, Wi-Fi, the API and LVGL get the CPU. One step is a few rows (core's RoomScanner,
// the rasterizer's build, heat-field rows), small enough that a slice overruns the budget by at
// most one step even at the schema's maximums (components/hearthmap/README.md, "Cost").
constexpr uint32_t kSliceBudgetMs = 20;
// Heat work once the screen is running: shorter, so a pulse frame (one every 80 ms per ring,
// rings offset in phase, so one due every few milliseconds) waits at most this long behind it
// (D-056). A rebuild takes longer in wall time; nothing waits on it.
constexpr uint32_t kHeatSliceBudgetMs = 8;
// After a new heat image is swapped in, the map is invalidated in bands of this many rows, one
// band per loop() call at most every kBandIntervalMs, so LVGL repaints it over several refreshes
// instead of in one long one (a full 920 x 736 repaint took 645 ms on the panel).
constexpr int32_t kHeatBandRows = 48;
constexpr uint32_t kBandIntervalMs = 25;
// After a press, heat work waits this long, so the slices of a rebuild never sit between a
// touch and the refresh that answers it (the tap, its click and the screen update all happen
// within a few loop passes).
constexpr uint32_t kHeatHoldAfterPressMs = 300;
constexpr std::int32_t kBootRowsPerStep = 4;
// PSRAM left free when allocating extra heat-image buffers (for LVGL, sprites, the bake, Wi-Fi).
constexpr std::size_t kPsramReserve = 6U * 1024U * 1024U;
constexpr std::int32_t kFieldRowsPerStep = 1;

// Issues shown on screen when the config is refused; the rest go to the log only.
constexpr std::size_t kIssuesOnScreen = 8;

lv_image_dsc_t rgb565_dsc(const uint8_t* pixels, uint32_t w, uint32_t h) {
  lv_image_dsc_t d{};
  d.header.magic = LV_IMAGE_HEADER_MAGIC;
  d.header.cf = LV_COLOR_FORMAT_RGB565;
  d.header.w = w;
  d.header.h = h;
  d.header.stride = w * 2U;
  d.data_size = w * h * 2U;
  d.data = pixels;
  return d;
}

}  // namespace

namespace {

uint32_t g_lvgl_warnings = 0;
uint32_t g_lvgl_errors = 0;

}  // namespace

static const char* present_block_name(hm::ui::PresentBlock b) {
  using B = hm::ui::PresentBlock;
  switch (b) {
    case B::Ok: return "ok (presenter refused)";
    case B::NotImage: return "not-image";
    case B::NotRgb565: return "not-rgb565";
    case B::Refreshing: return "refreshing";
    case B::NotOnActiveScreen: return "not-active-screen";
    case B::Hidden: return "hidden";
    case B::NotOpaque: return "not-opaque";
    case B::Transformed: return "transformed";
    case B::SizeMismatch: return "size";
    case B::Clipped: return "clipped";
    case B::HasChildren: return "children";
    case B::Covered: return "covered";
  }
  return "?";
}

uint32_t lvgl_warnings() {
  return g_lvgl_warnings;
}
uint32_t lvgl_errors() {
  return g_lvgl_errors;
}

void hook_lvgl_log() {
#if LV_USE_LOG
  // Replaces ESPHome's own LVGL print callback (same output, tag "lvgl") to count warnings and
  // errors for the frame log, so a run shows whether LVGL complains (D-039). Runs after the
  // lvgl component's setup, which registered the callback this one takes over from.
  lv_log_register_print_cb([](lv_log_level_t level, const char* buf) {
    if (level == LV_LOG_LEVEL_WARN) ++g_lvgl_warnings;
    if (level == LV_LOG_LEVEL_ERROR) ++g_lvgl_errors;
    const char* next = strchr(buf, ')');
    if (next != nullptr) buf = next + 1;
    while (isspace(static_cast<unsigned char>(*buf))) buf++;
    int len = static_cast<int>(strlen(buf));
    if (len > 0 && buf[len - 1] == '\n') --len;
    switch (level) {
      case LV_LOG_LEVEL_TRACE: ESP_LOGD("lvgl", "%.*s", len, buf); break;
      case LV_LOG_LEVEL_INFO: ESP_LOGI("lvgl", "%.*s", len, buf); break;
      case LV_LOG_LEVEL_WARN: ESP_LOGW("lvgl", "%.*s", len, buf); break;
      default: ESP_LOGE("lvgl", "%.*s", len, buf); break;
    }
  });
#endif
}

void HearthmapComponent::setup() {
  // Nothing heavy here: boot work runs in slices from loop(). Subscriptions must exist before
  // Home Assistant connects (it asks for the list once per connection), so they are made now;
  // states that arrive early simply wait in readings_.
  // First, before anything of the UI's is allocated: its bulk storage comes from PSRAM through
  // the memory port, never from internal RAM (D-064).
  start_heap_watch();
#ifdef HEARTHMAP_FEEDBACK
  // The feedback record's boot id (feedback_record.h): presses from different boots never share
  // one, whatever their press numbers.
  this->boot_id_ = random_uint32();
#endif
  // The theme to boot in (D-084): `theme: light`, or dark (auto starts dark until Home Assistant
  // says where the sun is). No Screen exists yet, so it cannot be refused.
  hm::ui::theme::select(this->theme_follow_.wanted());
  if (this->ui_storage_psram_ && !hm::ui::set_bulk_memory(&psram_memory())) {
    ESP_LOGE(TAG, "memory port: UI storage was allocated before setup; it stays where it is");
  }
  hm::ui::set_bulk_failure_handler(report_bulk_exhausted);
  {
    // One heap walk, at boot, before the panel shows anything that matters (heap_watch.h).
    const MemorySample m = sample_memory();
    this->last_memory_ = m;
    ESP_LOGI(TAG,
             "memory at boot: internal free %u KiB (lowest %u KiB), largest DMA-capable block %u "
             "KiB, PSRAM free %u KiB; internal RAM floor %u KiB",
             static_cast<unsigned>(m.internal_free / 1024U),
             static_cast<unsigned>(m.internal_min / 1024U),
             static_cast<unsigned>(m.dma_largest / 1024U),
             static_cast<unsigned>(m.psram_free / 1024U),
             static_cast<unsigned>(this->ram_guard_.floor() / 1024U));
  }
  this->boot_started_ms_ = millis();
  this->stage_started_ms_ = this->boot_started_ms_;
  this->blitter_ = make_blitter(this->blitter_kind_, &this->blitter_name_);
  // Names the main loop's wait if it ever stops turning (D-062).
  breadcrumb().turn_ms.store(millis(), std::memory_order_relaxed);
  this->stall_monitor_ = start_stall_monitor(this->watchdog_ms_);
  start_hosted_diagnostics();  // only with `diagnostics: true` (D-063)
  this->presenter_ = std::make_unique<hm::ui::NoPresenter>();
  if (this->present_display_ != nullptr && this->lvgl_ != nullptr) {
    auto direct =
        std::make_unique<DisplayPresenter>(this->present_display_, this->lvgl_->get_rotation());
    if (direct->begin()) {
      this->display_presenter_ = direct.get();
      this->presenter_ = std::move(direct);
      this->presenter_name_ = "display";
      this->presenting_ = true;
    } else {
      this->presenter_name_ = "off (no internal RAM for the rotation buffer)";
    }
  }
  // Heat rebuilds and sprite frames on the core this loop does not use (D-069); inline on a
  // single-core chip, with `worker: false`, or when the task cannot be made.
  // Its stack is internal RAM (never PSRAM: flash and OTA writes disable the cache), taken only
  // if free internal RAM stays above the floor plus its margin afterwards (a counter read, no
  // heap walk, D-067).
  if (this->worker_enabled_ && portNUM_PROCESSORS > 1) {
    const std::size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!this->ram_guard_.affords(internal, TaskWorker::kStackBytes)) {
      this->worker_name_ = "inline (internal RAM too low for its stack)";
      ESP_LOGW(TAG,
               "worker: inline: %u KiB internal free, its %u KiB stack would leave less than the "
               "floor %u KiB plus margin %u KiB (D-069)",
               static_cast<unsigned>(internal / 1024U),
               static_cast<unsigned>(TaskWorker::kStackBytes / 1024U),
               static_cast<unsigned>(this->ram_guard_.floor() / 1024U),
               static_cast<unsigned>(this->ram_guard_.margin() / 1024U));
    } else {
      auto worker = std::make_unique<TaskWorker>();
      const int other = xPortGetCoreID() == 0 ? 1 : 0;
      if (worker->start(other)) {
        this->worker_ = std::move(worker);
        this->worker_name_ = other == 0 ? "core 0" : "core 1";
      } else {
        this->worker_name_ = "inline (task not created)";
        ESP_LOGW(TAG, "worker: inline: FreeRTOS could not create its task (D-069)");
      }
    }
  }
  // The present path (D-082): pieces are admitted to a table once checked, and a player pushes
  // their frames by the clock, on a task on the other core when there is one (presenter_task.h).
  // Only the lock and the table now: the player needs the Screen's sizes, and the task the
  // player.
  if (this->presenting_) {
    const bool threaded = this->presenter_task_enabled_ && portNUM_PROCESSORS > 1;
    if (threaded) {
      auto mutex = std::make_unique<BusMutex>();
      if (mutex->ok()) {
        this->bus_mutex_ = mutex.get();
        this->bus_lock_ = std::move(mutex);
      }
    }
    if (!this->bus_lock_) this->bus_lock_ = std::make_unique<hm::ui::NoBusLock>();
    this->present_table_ = std::make_unique<hm::ui::PresentTable>(*this->bus_lock_);
  }
  hearthmap_device::PanelPipeline::Builder builder;
  builder.steps = this->source_.build_steps();
  builder.step = [this](hm::Config& c, std::size_t k) { this->source_.build_step(c, k); };
  this->pipeline_ = std::make_unique<hearthmap_device::PanelPipeline>(
      std::move(builder), hm::ui::theme::current().heat_palette);
  this->pipeline_->set_heat_refresh_interval_ms(this->heat_refresh_interval_ms_);
  this->pipeline_->set_worker(this->worker_.get());
  hook_lvgl_log();  // after the lvgl component's setup, whose callback this takes over
  this->hook_perf_();
  this->subscribe_();
  this->show_status_("Starting");
  ESP_LOGI(TAG, "boot: build started (config %s, %u entities)", hearthmap_gen::kConfigSourceName,
           static_cast<unsigned>(hearthmap_gen::kSubscribedEntityCount));
}

void HearthmapComponent::subscribe_() {
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    const char* entity = hearthmap_gen::kSubscribedEntities[i].entity_id;
    // const char* overloads: the ids are static tables, so the API stores pointers, not copies.
    api::global_api_server->subscribe_home_assistant_state(
        entity, nullptr, [this, entity](StringRef state) {
          const hm::Timestamp now =
              this->clock_->now().is_valid() ? this->clock_->timestamp_now() : 0;
          hearthmap_device::apply_state(this->readings_, entity,
                                        std::string_view(state.c_str(), state.size()), now);
          this->dirty_ = true;
        });
    api::global_api_server->subscribe_home_assistant_state(
        entity, "unit_of_measurement", [this, entity](StringRef unit) {
          hearthmap_device::apply_unit(this->readings_, entity,
                                       std::string_view(unit.c_str(), unit.size()));
          this->dirty_ = true;
        });
  }
  if (this->theme_follow_.mode() == ThemeMode::Auto) {
    // Any entity's state comes through the same subscription as the sensors' (D-084); loop()
    // switches when the wanted theme changes. Unknown states change nothing (theme_follow.h).
    const char* entity = this->theme_entity_;
    api::global_api_server->subscribe_home_assistant_state(
        entity, nullptr, [this, entity](StringRef state) {
          const std::string_view s(state.c_str(), state.size());
          if (!this->theme_follow_.on_state(s)) {
            ESP_LOGD(TAG, "theme: %s is %.*s; keeping %s", entity, static_cast<int>(s.size()),
                     s.data(), hm::ui::theme::current().name);
          }
        });
  }
}

void HearthmapComponent::loop() {
  // The stall monitor's view (D-062): the loop turned, and is in hearthmap until this returns.
  breadcrumb().turn_ms.store(millis(), std::memory_order_relaxed);
  const CrumbScope crumb(Crumb::Hearthmap, millis());
  this->perf_.loop_start(micros());
  this->check_sprite_canaries_();
  this->check_memory_();
  this->log_perf_();
  switch (this->phase_) {
    case Phase::Booting: {
      this->follow_theme_();  // no Screen yet: a select only, so the first is built in it
      const uint32_t t0 = micros();
      this->boot_slice_();
      this->perf_.own_work(0, micros() - t0);  // boot work is counted with the heat work
      return;
    }
    case Phase::Failed: return;
    case Phase::WaitingForTime:
    case Phase::Running: break;
  }
  this->follow_theme_();
  if (!this->clock_->now().is_valid()) {
    if (this->phase_ != Phase::WaitingForTime) {
      this->phase_ = Phase::WaitingForTime;
      this->show_status_("Waiting for time");
    }
    this->pending_.clear();
    return;  // Before time is valid nothing is judged: no "everything is stale" screen.
  }
  if (this->phase_ == Phase::WaitingForTime) {
    ESP_LOGI(TAG, "time is valid: drawing");
    this->phase_ = Phase::Running;
    this->hide_status_();
    this->dirty_ = true;
  }
  this->frame_slice_();
}

void HearthmapComponent::boot_slice_() {
  using Stage = hearthmap_device::PanelPipeline::Stage;
  const uint32_t start = millis();
  ++this->stage_slices_;
  do {
    const Stage before = this->pipeline_->stage();
    const uint32_t step_start = micros();
    const Stage after = [&] {
      const CrumbScope crumb(Crumb::HmBoot, millis());
      return this->pipeline_->boot_step(kBootRowsPerStep);
    }();
    const uint32_t step_us = micros() - step_start;
    if (step_us > this->stage_worst_us_) this->stage_worst_us_ = step_us;
    if (after != before) {
      const uint32_t now = millis();
      ESP_LOGI(TAG, "boot: %s done in %u ms over %u loop slices (longest step %u.%03u ms)",
               hearthmap_device::PanelPipeline::stage_name(before),
               static_cast<unsigned>(now - this->stage_started_ms_),
               static_cast<unsigned>(this->stage_slices_),
               static_cast<unsigned>(this->stage_worst_us_ / 1000),
               static_cast<unsigned>(this->stage_worst_us_ % 1000));
      this->stage_started_ms_ = now;
      this->stage_slices_ = 0;
      this->stage_worst_us_ = 0;
      if (after != Stage::Ready && after != Stage::Refused) {
        ESP_LOGI(TAG, "boot: %s started (%d units)",
                 hearthmap_device::PanelPipeline::stage_name(after),
                 static_cast<int>(this->pipeline_->stage_total()));
      }
    }
    if (after == Stage::Refused) {
      std::string text = "hearthmap: the config was refused\n\n";
      std::size_t shown = 0;
      for (const hm::ConfigIssue& issue : this->pipeline_->issues()) {
        if (issue.severity == hm::IssueSeverity::Error) {
          ESP_LOGE(TAG, "config %s: %s", issue.path.c_str(), issue.message.c_str());
          if (shown++ < kIssuesOnScreen) text += issue.path + ": " + issue.message + "\n";
        } else {
          ESP_LOGW(TAG, "config %s: %s", issue.path.c_str(), issue.message.c_str());
        }
      }
      if (shown > kIssuesOnScreen) text += "...and more: see the device log\n";
      // Never render a config core refused: say why, on screen and in the log, and stop.
      this->phase_ = Phase::Failed;
      this->show_status_(text.c_str());
      this->status_set_error(LOG_STR("config refused by validate()"));
      return;
    }
    if (after == Stage::Ready) {
      for (const hm::ConfigIssue& issue : this->pipeline_->issues()) {
        ESP_LOGW(TAG, "config %s: %s", issue.path.c_str(), issue.message.c_str());
      }
      if (!this->start_screen_()) return;
      this->start_history_();
      ESP_LOGI(TAG, "boot: complete in %u ms",
               static_cast<unsigned>(millis() - this->boot_started_ms_));
      this->ui_state_ = hm::initial_ui_state(this->pipeline_->config());
      this->phase_ = Phase::WaitingForTime;
      this->show_status_("Waiting for time");
      return;
    }
  } while (millis() - start < kSliceBudgetMs);
}

bool HearthmapComponent::start_screen_() {
  const uint32_t start = millis();
  ESP_LOGI(TAG, "boot: screen started");
  const hm::ui::HeatRasterizer& raster = this->pipeline_->rasterizer();
  // From the memory port: PSRAM only (ESPHome's RAMAllocator would fall back to internal RAM),
  // or malloc with `ui_storage: system`, which puts blocks this large in PSRAM too.
  const std::size_t bytes = raster.pixel_count() * sizeof(hm::Rgb565);
  auto allocate = [bytes] {
    return static_cast<hm::Rgb565*>(hm::ui::bulk_allocate(bytes, alignof(hm::Rgb565)));
  };
  // Every buffer starts black, cleared by the blitter (a PPA fill on the panel, not 1.3 MiB of
  // CPU stores per buffer).
  auto clear = [this, &raster](hm::Rgb565* px) {
    const hm::ui::Surface565 s{px, static_cast<int>(raster.width()),
                               static_cast<int>(raster.height()), static_cast<int>(raster.width())};
    this->blitter_->fill(s, 0, 0, s.w, s.h, 0);
  };
  this->heat_pixels_ = allocate();
  if (this->heat_pixels_ == nullptr) {
    ESP_LOGE(TAG, "no memory for the %dx%d heat image", static_cast<int>(raster.width()),
             static_cast<int>(raster.height()));
    this->phase_ = Phase::Failed;
    this->show_status_("hearthmap: not enough memory for the heat image");
    this->status_set_error(LOG_STR("no memory for the heat image"));
    return false;
  }
  clear(this->heat_pixels_);
  // A second buffer: frames render into the back one and swap it in whole (PanelPipeline).
  this->heat_back_ = allocate();
  if (this->heat_back_ == nullptr) {
    // Nothing holds the first buffer yet (neither the pipeline nor the screen): give it back
    // rather than keep ~1.3 MiB for a component that has stopped.
    hm::ui::bulk_free(this->heat_pixels_, bytes);
    this->heat_pixels_ = nullptr;
    ESP_LOGE(TAG, "no memory for the second heat image buffer");
    this->phase_ = Phase::Failed;
    this->show_status_("hearthmap: not enough memory for the heat image");
    this->status_set_error(LOG_STR("no memory for the heat image"));
    return false;
  }
  clear(this->heat_back_);
  // More buffers, one per enabled layer plus one to draw into, while PSRAM stays comfortable:
  // then every layer keeps its image and a tab change shows it at once (D-055). Fewer is fine,
  // only slower on a tab change.
  std::vector<hm::Rgb565*> buffers{this->heat_pixels_, this->heat_back_};
  std::size_t enabled = 0;
  for (const auto& layer : this->pipeline_->config().layers) enabled += layer.enabled ? 1U : 0U;
  while (buffers.size() < enabled + 1 &&
         heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > bytes + kPsramReserve) {
    hm::Rgb565* extra = allocate();
    if (extra == nullptr) break;
    clear(extra);
    buffers.push_back(extra);
  }
  this->pipeline_->set_heat_buffers(buffers);
  ESP_LOGI(TAG, "boot: %u heat image buffers for %u layers", static_cast<unsigned>(buffers.size()),
           static_cast<unsigned>(enabled));
  this->heat_dsc_ =
      rgb565_dsc(reinterpret_cast<const uint8_t*>(this->heat_pixels_),
                 static_cast<uint32_t>(raster.width()), static_cast<uint32_t>(raster.height()));
  this->photos_.init();
  // Pulse sprites hold every frame of every pulse (D-053): `sprite_memory_share` percent (75 by
  // default, the fixed share before D-082) of the PSRAM left once kPsramReserve and the map bake
  // (3 bytes a map pixel) are set aside, at least 256 KiB. Past it they take fewer frames per
  // cycle, then fewer pulses animate (D-054).
  // The budget is set once, here: a theme switch (D-084) builds the next Screen against the same
  // figure, after the old one has given its sprites back.
  const std::size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  const std::size_t bake = raster.pixel_count() * 3U;
  this->pulse_budget_ =
      sprite_budget_bytes(free_psram, kPsramReserve, bake, this->sprite_memory_share_);
  ESP_LOGI(TAG, "boot: %u KiB for pulse sprites (%u%% of %u KiB PSRAM free less reserve and bake)",
           static_cast<unsigned>(this->pulse_budget_ / 1024U),
           static_cast<unsigned>(this->sprite_memory_share_),
           static_cast<unsigned>(free_psram / 1024U));
  this->screen_ = this->make_screen_(this->pulse_budget_);
  // With a presenter, pulse frames are shown from loop(), straight to the panel where they can be
  // (D-058); otherwise LVGL's timer invalidates them as before.
  this->attach_present_();
  // Rows of each new heat image get the walls and labels once the bake is ready (D-055).
  // With a worker the hook runs on it: it is used for a rebuild only when the bake was already
  // ready at hand-over, asked here on the main loop, and the bake never changes once ready.
  this->pipeline_->set_row_hook(
      [this](hm::Rgb565* image, std::int32_t stride, std::int32_t begin, std::int32_t end) {
        return this->screen_->bake_rows(image, stride, begin, end);
      },
      [this] { return this->screen_ != nullptr && this->screen_->bake_ready(); });
  ESP_LOGI(TAG, "boot: screen done in %u ms (heat image %dx%d, 2 x %u bytes; rasterizer %u bytes)",
           static_cast<unsigned>(millis() - start), static_cast<int>(raster.width()),
           static_cast<int>(raster.height()), static_cast<unsigned>(raster.pixel_count() * 2U),
           static_cast<unsigned>(raster.working_bytes()));
  return true;
}

std::unique_ptr<hm::ui::Screen> HearthmapComponent::make_screen_(std::size_t pulse_budget) {
  hm::ui::ScreenDeps deps;
  deps.fonts = hm::ui::builtin_fonts();
  deps.sink = this;
  deps.photos = &this->photos_;
  deps.micros = [] { return static_cast<std::uint32_t>(micros()); };
  deps.worker = this->worker_.get();
  deps.pulse_memory_bytes = pulse_budget;
  deps.present_table = this->present_table_.get();
  auto screen = std::make_unique<hm::ui::Screen>(this->lvgl_->get_screen_active(),
                                                 this->pipeline_->config(), &this->heat_dsc_, deps);
  screen->set_frames_deferred(this->presenting_);
  screen->set_pulse_mode(this->pulse_mode_);
  screen->set_sprite_builds_paused(this->sprites_paused_);
  return screen;
}

// The theme follows theme_follow_ (D-084), as ThemeSwitchPolicy decides each pass: before the
// Screen exists (booting) a select and the pipeline's palette only, after it a rebuild.
void HearthmapComponent::follow_theme_() {
  const hm::ui::theme::ThemeId wanted = this->theme_follow_.wanted();
  switch (this->theme_policy_.decide(wanted, hm::ui::theme::current().id, this->screen_ != nullptr,
                                     millis())) {
    case ThemeSwitchPolicy::Action::None: return;
    case ThemeSwitchPolicy::Action::Rebuild: this->apply_theme_(wanted); return;
    case ThemeSwitchPolicy::Action::Select: break;
  }
  const bool selected =
      select_before_screen(wanted, *this->pipeline_,
                           [](hm::ui::theme::ThemeId id) { return hm::ui::theme::select(id); });
  if (this->theme_policy_.attempted(ThemeSwitchPolicy::Action::Select, wanted, selected,
                                    millis())) {
    ESP_LOGE(TAG, "theme: %s refused before the screen was built; staying %s",
             hm::ui::theme::theme_for(wanted).name, hm::ui::theme::current().name);
    return;
  }
  this->style_status_();
  ESP_LOGI(TAG, "theme: %s (%s), before the screen is built", hm::ui::theme::current().name,
           this->theme_entity_);
}

// A change once the Screen exists (D-084): a full rebuild, never a palette swap, since everything
// baked (the map bake, heat images, sprite frames, graphs, round photos, widget styles) is in the
// old colours. On the main loop, outside any LVGL callback. The steps and their order are
// rebuild_in_theme()'s (theme_switch.h, host-tested): revoke every present-table piece, take the
// heat rebuild back from the worker, destroy the Screen, select the theme and rebuild the heat
// colour tables, build a new Screen against the boot's sprite budget. The new Screen shows the
// new background and widgets at once, hides the heat image until the shown layer is drawn again,
// and prepares its bake and sprites in loop() slices, as at boot.
// UiState (layer, selected pin), readings and history live here and in the pipeline: kept.
void HearthmapComponent::apply_theme_(hm::ui::theme::ThemeId want) {
  const uint32_t t0 = millis();
  const bool selected = rebuild_in_theme(
      want, this->present_table_.get(), *this->pipeline_, this->screen_, this->pulse_budget_,
      [this](std::size_t budget) { return this->make_screen_(budget); },
      [](hm::ui::theme::ThemeId id) { return hm::ui::theme::select(id); });
  if (this->theme_policy_.attempted(ThemeSwitchPolicy::Action::Rebuild, want, selected, millis())) {
    // Only if a Screen were still alive, which the steps rule out. Rebuilt in the old colours,
    // and not tried again until the wanted theme changes (ThemeSwitchPolicy): logged once.
    ESP_LOGE(TAG,
             "theme: %s refused (a Screen is alive); staying %s until the wanted theme changes",
             hm::ui::theme::theme_for(want).name, hm::ui::theme::current().name);
  }
  this->style_status_();
  this->attach_present_();  // the new Screen set the table up again, or could not
  // As at boot: the kept images come back with the walls once the new bake is ready, the next
  // image is revealed by the Screen rather than in bands, and the view is shown this pass.
  this->rebake_requested_ = false;
  this->band_row_ = 1 << 30;
  this->dimmed_ = false;
  this->heat_active_ = false;
  this->force_view_ = true;
  // The new Screen's counters start at zero.
  this->last_sprite_frames_ = 0;
  this->last_sprite_dropped_ = 0;
  this->last_sprite_frame_us_ = 0;
  this->last_sprite_prepare_us_ = 0;
  this->last_sprite_not_ready_ = 0;
  this->last_sets_built_ = 0;
  this->last_sets_kept_ = 0;
  this->last_sets_discarded_ = 0;
  this->logged_rate3_ = 0;
  this->captures_at_ok_ = 0;
  ESP_LOGI(TAG, "theme: %s (%s); Screen rebuilt in %u ms, heat image and sprites follow",
           hm::ui::theme::current().name,
           this->theme_follow_.mode() == ThemeMode::Auto ? this->theme_entity_ : "fixed",
           static_cast<unsigned>(millis() - t0));
}

// After every Screen is made (boot, theme switch): how its pulse frames reach the panel, from
// whether it could set the present table up (present_plan.h). Each Screen sets the table up
// afresh, so a switch can gain one the boot's Screen could not have, or lose it.
void HearthmapComponent::attach_present_() {
  // Screen::start_table() leaves the table without slots for any of these, and the component
  // cannot tell which: the memory port refused the table or the planner's buffers, LVGL's heap
  // refused one of its three display callbacks, or the house has no pulse piece at all.
  static constexpr const char* kNoTable =
      "no present table (its memory or LVGL's for its display callbacks refused, or no pulse "
      "pieces)";
  const PresentPlan plan =
      plan_present(this->presenting_, this->present_table_ ? this->present_table_->slots() : 0U,
                   this->player_ ? this->player_->slots() : 0U, this->presenter_task_ != nullptr);
  if (plan.start_player) this->start_player_();  // may turn presenting_ off
  const bool deferred = plan.deferred() && this->presenting_;
  switch (plan.route) {
    case PresentRoute::Off: break;
    case PresentRoute::Table: this->present_by_ = this->player_by_; break;
    case PresentRoute::OneByOne:
      // No player owns the presenter: the main loop checks and presents frames one by one, as
      // before D-082.
      ESP_LOGW(TAG, "present: %s; frames are checked one by one", kNoTable);
      this->present_by_ = "main (no present table)";
      break;
    case PresentRoute::Lvgl:
      if (this->present_table_ && this->present_table_->slots() != 0) {
        // A table larger than the player was made with (present_plan.h): it would never push
        // the pieces past its own slots, so LVGL draws every frame and nothing is admitted.
        ESP_LOGW(TAG,
                 "present: the present table (%u slots) is larger than the frame player's (%u); "
                 "pulse frames are drawn by LVGL",
                 static_cast<unsigned>(this->present_table_->slots()),
                 static_cast<unsigned>(this->player_->slots()));
        this->present_by_ = "LVGL (present table larger than the player)";
        break;
      }
      // The presenter belongs to the task, which would refuse the main loop's presents: LVGL draws
      // the frames, and the task ticks an empty table (it pushes nothing) until a Screen sets the
      // table up again.
      ESP_LOGW(TAG, "present: %s; pulse frames are drawn by LVGL, the presenter task idles",
               kNoTable);
      this->present_by_ = "LVGL (no present table; presenter task idle)";
      break;
  }
  this->screen_->set_frames_deferred(deferred);
}

// Only with a present table that has slots (attach_present_()): the Screen sized it, and the
// player copies its size.
void HearthmapComponent::start_player_() {
  // The Screen sized the table; the player copies it (both from the memory port).
  this->player_ = std::make_unique<hm::ui::FramePlayer>(*this->present_table_, *this->presenter_);
  if (!this->player_->ok()) {
    ESP_LOGW(TAG, "present: no memory for the frame player; frames are invalidated (D-082)");
    this->player_.reset();
    this->presenting_ = false;  // frames not deferred (attach_present_()): nothing stays admitted
    this->player_by_ = "off (no memory for the frame player)";
    return;
  }
  if (this->bus_mutex_ == nullptr) {
    this->player_by_ = "main";
    return;
  }
  // The task's stack is internal RAM, taken only if the floor plus its margin stays free (a
  // counter read, D-067), as the worker's is (D-069).
  const std::size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  auto task = std::make_unique<PresenterTask>(*this->player_);
  const int other = xPortGetCoreID() == 0 ? 1 : 0;
  if (this->ram_guard_.affords(internal, PresenterTask::kStackBytes) && task->start(other)) {
    this->display_presenter_->set_owner_task(task->handle());
    this->presenter_task_ = std::move(task);
    this->player_by_ = other == 0 ? "presenter core 0" : "presenter core 1";
    this->presenter_task_->go();
  } else {
    // Inline after all: the player runs from loop(), and LVGL's flushes need no lock.
    ESP_LOGW(TAG,
             "present: presenter task not started (internal RAM or FreeRTOS); frames are "
             "pushed from loop() (D-082)");
    this->bus_mutex_ = nullptr;
    this->player_by_ = "main (presenter task not started)";
  }
}

void HearthmapComponent::invalidate_band_() {
  // Repaint the newly swapped-in heat image a band at a time (kHeatBandRows), paced so LVGL
  // gets a refresh between bands. Every band shows the new image, consistent with the view
  // model already applied; bands not yet repainted keep the previous pixels on the glass until
  // their turn (well under a second).
  lv_obj_t* image = this->screen_->widgets().heat_image;
  const int32_t height = this->pipeline_->rasterizer().height();
  const uint32_t now = millis();
  if (image == nullptr || this->band_row_ >= height || now - this->last_band_ms_ < kBandIntervalMs)
    return;
  lv_area_t coords;
  lv_obj_get_coords(image, &coords);
  this->perf_.cause_heat();
  lv_area_t band = coords;
  band.y1 = coords.y1 + this->band_row_;
  band.y2 = std::min<int32_t>(coords.y1 + this->band_row_ + kHeatBandRows - 1, coords.y2);
  lv_obj_invalidate_area(image, &band);
  this->band_row_ += kHeatBandRows;
  this->last_band_ms_ = now;
}

void HearthmapComponent::refresh_view_(uint32_t start_ms, bool connected) {
  const hm::Timestamp now = this->clock_->timestamp_now();
  // R8: confirmed while the HA connection that subscribed to states is up; aging otherwise.
  hearthmap_device::restamp(this->readings_, connected, now);
  hm::HistorySource history;
  if (this->history_storage_ != nullptr && this->screen_ != nullptr) {
    history.history = &this->history_;
    // The graphs' columns in this config's detail placement (D-083).
    history.columns = this->screen_->history_columns();
    // Day ticks fall on local midnights (ESPHome's timezone; 0 without one).
    history.utc_offset_seconds = ESPTime::timezone_offset();
  }
  // The soil rule's plateau windows (D-086), each night in the offset in force that night: no
  // windows (so no plateau, and the live reading judged) until the clock is valid.
  if (this->pipeline_->config().soil.rule == hm::SoilRule::Plateau &&
      this->clock_->now().is_valid()) {
    history.mornings = hm::morning_windows(now, [](hm::Timestamp t) -> int32_t {
      const ESPTime lt = ESPTime::from_epoch_local(static_cast<time_t>(t));
      return utc_offset_from_local_fields(t, lt.year, lt.month, lt.day_of_month, lt.hour, lt.minute,
                                          lt.second);
    });
  }
  this->pipeline_->update(this->readings_, now, this->ui_state_, start_ms, history);
#ifdef HEARTHMAP_FEEDBACK
  // The button is offered on pots' details (D-086); core cleared it in the build.
  hm::show_feedback(this->pipeline_->config(), this->feedback_, start_ms,
                    this->pipeline_->embedder_view());
#endif
  this->connected_ = connected;
  this->dirty_ = false;
  this->force_view_ = false;
  this->last_view_ms_ = start_ms;
  if (!this->viewed_) ESP_LOGI(TAG, "first view model built");
  this->viewed_ = true;
}

void HearthmapComponent::show_view_() {
  hm::ui::HeaderText header;
  header.clock = this->clock_->now().strftime("%H:%M");
  header.summary = hm::ui::summary_text(this->pipeline_->view().summary);
  hm::ui::SourceStatus status;
  status.offline = !this->connected_;
  status.restamped = this->connected_;  // restamp() runs exactly while connected (D-046)
  status.heat_behind = this->pipeline_->heat_behind();
  status.heat_baked = this->pipeline_->front_baked();
  this->dimmed_ = status.heat_behind;
  this->screen_->update(this->pipeline_->view(), header, this->clock_->timestamp_now(), status);
}

void HearthmapComponent::frame_slice_() {
  // Pulse frames LVGL's timer chose since the last pass: presented, or invalidated (D-058).
  // LVGL paused: from this pass on nothing is pushed over it and nothing is admitted until it
  // resumes (present_gate.h; a push already in flight on the presenter task still completes).
  if (this->present_table_ && this->present_gate_.update(this->lvgl_->is_paused())) {
    this->present_table_->revoke_all();
  }
  if (this->present_gate_.open()) {
    const CrumbScope crumb(Crumb::HmFrames, millis());
    this->screen_->show_due_frames(*this->presenter_, &this->shown_frames_);
    if (this->player_ && !this->presenter_task_) {
      // No presenter task (one core, `presenter_task: false`, or it could not start): the same
      // player, inline, right after this pass's admissions (D-082). Counted as frames on main.
      const uint32_t t0 = micros();
      this->player_->tick(millis());
      this->shown_frames_.elapsed_us += micros() - t0;
    }
  }
  const uint32_t view_t0 = micros();
  this->invalidate_band_();
  const uint32_t start = millis();
  // The view model: taps, a change of connection state, new readings and the clock reach the
  // screen within this slice, whatever the heat image is doing (D-047).
  const bool touched = !this->pending_.empty();
  const bool connected = api::global_api_server->is_connected_with_state_subscription();
  for (const hm::UiEvent& e : this->pending_) {
#ifdef HEARTHMAP_FEEDBACK
    // The feedback button (D-086): the FeedbackButton's, not UiState's (apply() ignores it).
    if (e.type == hm::UiEvent::Type::Feedback) this->feedback_press_(start, connected);
#endif
    this->ui_state_ = hm::apply(this->pipeline_->config(), this->ui_state_, e);
  }
  this->pending_.clear();
#ifdef HEARTHMAP_FEEDBACK
  this->feedback_follow_(start, connected);
#endif
  diag_note_api(connected);
  const uint32_t since = start - this->last_view_ms_;
  const bool due = !this->viewed_ || this->force_view_ || touched ||
                   connected != this->connected_ || since >= this->refresh_interval_ms_ ||
                   (this->dirty_ && since >= this->min_redraw_interval_ms_);
  const std::size_t writes_before = this->screen_->writes();
  if (due) {
    const CrumbScope crumb(Crumb::HmView, millis());
    this->refresh_view_(start, connected);
    this->show_view_();
    this->handle_publish_();  // a tab change to a kept image is shown in this same call
  }
  this->observe_history_(connected);
  this->seed_history_step_();
  if (touched) {
    const bool changed = this->screen_->writes() != writes_before;
    this->perf_.events_applied(millis(), changed);
    if (changed) this->perf_.cause_tap();  // a tap that changed nothing draws nothing
  }
  const uint32_t heat_t0 = micros();
  // Counts this call's work when it returns, whichever way it returns.
  struct OwnTimer {
    hearthmap_device::PerfStats& perf;
    uint32_t view_us;
    uint32_t heat_t0;
    ~OwnTimer() { perf.own_work(view_us, micros() - heat_t0); }
  } own_timer{this->perf_, heat_t0 - view_t0, heat_t0};

  // The heat image, in the rest of the slice: rebuilt only when the pipeline says so, and not
  // just after a press.
  if (this->pressed_ && millis() - this->last_press_ms_ < kHeatHoldAfterPressMs) return;
  this->pressed_ = false;
  // The map bake and the pulse sprites first (one band or tile per step, a small software render
  // each), before the next heat work (D-053, D-055). When the bake becomes ready every kept
  // image is redrawn with the walls and labels in it.
  // One unit per slice, then heat work in what is left: a queue that keeps refilling (a value
  // near a pulse changing every pass) must not hold the heat image back.
  {
    const CrumbScope crumb(Crumb::HmPrepare, millis());
    this->screen_->prepare_step();
  }
  if (!this->rebake_requested_ && this->screen_->bake_ready()) {
    this->rebake_requested_ = true;
    this->pipeline_->request_rebuild_all();
  }
  // With a worker heat_step() only hands rebuilds over and adopts them, returning at once: this
  // loop then runs once and never waits on the worker.
  bool idle = false;
  do {
    {
      const CrumbScope crumb(Crumb::HmHeat, millis());
      idle = this->pipeline_->heat_step(kFieldRowsPerStep, millis());
    }
    if (this->pipeline_->heat_in_flight() && !this->heat_active_) {
      this->heat_active_ = true;
      this->heat_started_ms_ = millis();
    }
    // Until the first image is up there is nothing to animate: the boot budget applies.
  } while (!idle &&
           millis() - start < (this->first_heat_logged_ ? kHeatSliceBudgetMs : kSliceBudgetMs));
  if (!idle) return;
  this->handle_publish_();  // reads heat_started_ms_ for its timing line
  if (!this->pipeline_->heat_in_flight()) this->heat_active_ = false;
}

#ifdef HEARTHMAP_FEEDBACK
std::optional<std::size_t> HearthmapComponent::selected_index_() const {
  if (!this->ui_state_.selected_pin) return std::nullopt;
  const hm::Config& config = this->pipeline_->config();
  for (std::size_t i = 0; i < config.pins.size(); ++i) {
    if (config.pins[i].id == *this->ui_state_.selected_pin) return i;
  }
  return std::nullopt;
}

void HearthmapComponent::feedback_press_(uint32_t now_ms, bool connected) {
  const std::optional<std::size_t> pin = this->selected_index_();
  if (!pin) return;
  // The record is what the panel shows now, taken before anything changes (feedback_record.h),
  // stamped so that every record is unique: the press's number, the local time, the boot.
  char at[72] = "";  // room for any unsigned fields, so no truncation warning; 19 are used
  const ESPTime local = this->clock_->now();
  if (local.is_valid()) {
    std::snprintf(at, sizeof at, "%04u-%02u-%02uT%02u:%02u:%02u", static_cast<unsigned>(local.year),
                  static_cast<unsigned>(local.month), static_cast<unsigned>(local.day_of_month),
                  static_cast<unsigned>(local.hour), static_cast<unsigned>(local.minute),
                  static_cast<unsigned>(local.second));
  }
  const FeedbackStamp stamp{this->feedback_seq_ + 1, at, this->boot_id_};
  char record[kFeedbackRecordCapacity];
  const std::size_t len = format_feedback_record(this->pipeline_->config(), this->pipeline_->view(),
                                                 *pin, stamp, record, sizeof record);
  if (const std::optional<hm::FeedbackCommit> earlier =
          this->feedback_.press(*pin, now_ms, connected)) {
    this->feedback_commit_(*earlier, now_ms);  // another plant's press, cut short
  }
  if (this->feedback_.phase(*pin, now_ms) == hm::FeedbackPhase::Noted) {
    ++this->feedback_seq_;
    std::memcpy(this->feedback_record_, record, sizeof record);
    this->feedback_pin_ = *pin;
    this->feedback_held_ = len > 0;
  } else if (this->feedback_pin_ == *pin) {
    this->feedback_held_ = false;  // undone, or a repeat within the debounce
  }
}

void HearthmapComponent::feedback_commit_(const hm::FeedbackCommit& commit, uint32_t now_ms) {
  const bool held = this->feedback_held_ && this->feedback_pin_ == commit.pin;
  if (held) this->feedback_held_ = false;
  if (!commit.record) {
    ESP_LOGW(TAG, "feedback not saved: Home Assistant is not connected");
    return;
  }
  if (!held || this->feedback_event_ == nullptr || this->feedback_detail_ == nullptr) {
    // Nothing is sent, so the button must not say "Saved".
    this->feedback_.not_recorded(commit.pin, now_ms);
    ESP_LOGW(TAG, "feedback not saved: no record for it");
    return;
  }
  // The event's type is the pin's id (the codegen made the pot pins' ids its types). Published
  // record first, but the API sends the event at once and the text state with its next batch
  // (batch_delay later), so Home Assistant usually sees the event first: the record carries a
  // press number, time and boot id so a review pairs the two, not their order (feedback_record.h).
  this->feedback_detail_->publish_state(this->feedback_record_);
  this->feedback_event_->trigger(this->pipeline_->config().pins[commit.pin].id.c_str());
  ESP_LOGI(TAG, "feedback recorded (%s)", this->pipeline_->config().pins[commit.pin].id.c_str());
}

void HearthmapComponent::feedback_follow_(uint32_t now_ms, bool connected) {
  if (const std::optional<hm::FeedbackCommit> due = this->feedback_.tick(now_ms, connected)) {
    this->feedback_commit_(*due, now_ms);
  }
  // What the open detail's button should show now: a change (Noted, Saved, back to Wrong?) is
  // drawn at once rather than at the next refresh.
  std::optional<hm::FeedbackPhase> phase;
  if (const std::optional<std::size_t> pin = this->selected_index_()) {
    if (hm::primary_role(this->pipeline_->config().pins[*pin].kind) == hm::Role::Moisture) {
      phase = this->feedback_.phase(*pin, now_ms);
    }
  }
  if (phase != this->feedback_shown_) {
    this->feedback_shown_ = phase;
    this->force_view_ = true;
  }
}
#endif

void HearthmapComponent::handle_publish_() {
  if (!this->pipeline_->take_published()) return;
  // The new front image: point the screen's image at it. A layer change to a kept image is
  // repainted whole at once (D-055: one opaque blit of the map); an image that was hidden as
  // behind (the first, or a layer never kept) is revealed by the Screen a strip at a time
  // (D-052); a fresh image of the shown layer is repainted in bands here (invalidate_band_).
  const bool was_dimmed = this->dimmed_;
  this->heat_dsc_.data = reinterpret_cast<const uint8_t*>(this->pipeline_->front());
  if (this->pipeline_->published_switch()) {
    this->band_row_ = 1 << 30;
    this->screen_->invalidate_heat();
  } else if (was_dimmed) {
    this->band_row_ = 1 << 30;
  } else {
    this->band_row_ = 0;
    this->last_band_ms_ = 0;
  }
  this->show_view_();
  if (this->pipeline_->published_switch()) return;  // no new image was drawn
  const uint32_t took = millis() - this->heat_started_ms_;
  if (!this->first_heat_logged_) {
    ESP_LOGI(TAG, "first heat image done in %u ms", static_cast<unsigned>(took));
    this->first_heat_logged_ = true;
  } else {
    ESP_LOGD(TAG, "heat image done in %u ms (%u rebuilds); LVGL warnings %u, errors %u so far",
             static_cast<unsigned>(took), static_cast<unsigned>(this->pipeline_->heat_rebuilds()),
             static_cast<unsigned>(lvgl_warnings()), static_cast<unsigned>(lvgl_errors()));
  }
}

void HearthmapComponent::hook_perf_() {
  // LVGL's own events for the display this component draws on: every refresh, every flush and
  // every invalidation. The lvgl component registered its rounder before this, so the areas
  // counted here are the rounded ones it actually renders.
  lv_display_t* disp = lv_obj_get_display(this->lvgl_->get_screen_active());
  for (lv_event_code_t code : {LV_EVENT_INVALIDATE_AREA, LV_EVENT_REFR_START, LV_EVENT_REFR_READY,
                               LV_EVENT_FLUSH_START, LV_EVENT_FLUSH_FINISH}) {
    lv_display_add_event_cb(disp, on_display_event_, code, this);
  }
  // Presses and clicks, from every pointer input device on that display.
  for (lv_indev_t* indev = lv_indev_get_next(nullptr); indev != nullptr;
       indev = lv_indev_get_next(indev)) {
    if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER || lv_indev_get_display(indev) != disp)
      continue;
    lv_indev_add_event_cb(indev, on_indev_event_, LV_EVENT_PRESSED, this);
    lv_indev_add_event_cb(indev, on_indev_event_, LV_EVENT_CLICKED, this);
  }
#ifdef USE_TOUCHSCREEN
  if (this->touchscreen_ != nullptr) {
    this->touch_probe_ = std::make_unique<TouchProbe>(&this->perf_);
    this->touchscreen_->register_listener(this->touch_probe_.get());
  }
#endif
}

void HearthmapComponent::on_display_event_(lv_event_t* e) {
  auto* self = static_cast<HearthmapComponent*>(lv_event_get_user_data(e));
  const uint32_t now_us = micros();
  switch (lv_event_get_code(e)) {
    case LV_EVENT_INVALIDATE_AREA: {
      const auto* area = static_cast<const lv_area_t*>(lv_event_get_param(e));
      if (area != nullptr) self->perf_.invalidated(lv_area_get_size(area));
      break;
    }
    case LV_EVENT_REFR_START:
      self->crumb_before_refresh_ = mark_crumb(Crumb::LvglRefresh, millis());
      self->perf_.refresh_start(now_us);
      break;
    case LV_EVENT_REFR_READY:
      mark_crumb(self->crumb_before_refresh_, millis());
      self->perf_.refresh_ready(now_us, millis());
      break;
    case LV_EVENT_FLUSH_START:
      mark_crumb(Crumb::LvglFlush, millis());
      // One writer on the display bus: a presenter push in flight finishes first (D-082).
      if (self->presenter_task_ && self->bus_mutex_ != nullptr) self->bus_mutex_->lock();
      self->perf_.flush_start(now_us);
      break;
    case LV_EVENT_FLUSH_FINISH: {
      if (self->presenter_task_ && self->bus_mutex_ != nullptr) self->bus_mutex_->unlock();
      mark_crumb(Crumb::LvglRefresh, millis());
      const auto* area = static_cast<const lv_area_t*>(lv_event_get_param(e));
      self->perf_.flush_finish(now_us, area != nullptr ? lv_area_get_size(area) : 0);
      break;
    }
    default: break;
  }
}

void HearthmapComponent::on_indev_event_(lv_event_t* e) {
  auto* self = static_cast<HearthmapComponent*>(lv_event_get_user_data(e));
  if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
    self->perf_.lvgl_pressed(millis());
    self->pressed_ = true;
    self->last_press_ms_ = millis();
  }
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) self->perf_.lvgl_clicked(millis());
}

#ifdef USE_TOUCHSCREEN
void TouchProbe::touch(touchscreen::TouchPoint /*tp*/) {
  this->stats_->touch_read(millis());
}
#endif

// Once a second: every pulse frame set's guard words, so a write outside a set is reported where
// it happened rather than as a corrupt picture (D-053). A few words per set.
void HearthmapComponent::check_sprite_canaries_() {
  const uint32_t now = millis();
  if (!this->screen_ || now - this->last_canary_check_ms_ < 1000U) return;
  this->last_canary_check_ms_ = now;
  const uint32_t bad = this->screen_->pulse_canary_failures();
  if (bad == 0) return;
  this->canary_failures_ += bad;
  if (!this->canary_logged_) {
    this->canary_logged_ = true;
    ESP_LOGE(TAG, "pulse sprites: %u frame set(s) written outside their bounds",
             static_cast<unsigned>(bad));
  }
}

// Once a second: internal RAM against its floor (D-064). Below it, sprite builds pause (animation
// degrades, the Wi-Fi driver keeps its DMA frames) and a warning says how low, what failed, and
// what hearthmap did meanwhile; the UI's own bulk storage is in PSRAM, so it is a witness here,
// not a suspect, unless the port's counters say otherwise.
// It reads heap counters only (heap_probe: counters, D-067): a largest-block walk holds
// interrupts off on this core long enough to make the panel's frame DMA miss its restart, and
// once a second that flashed the whole screen blue. `heap_probe: walk` brings the walk back.
void HearthmapComponent::check_memory_() {
  if (this->heap_probe_ == HeapProbe::Off) return;
  const uint32_t now = millis();
  if (now - this->last_memory_check_ms_ < 1000U) return;
  this->last_memory_check_ms_ = now;
  const MemorySample m =
      this->heap_probe_ == HeapProbe::Walk ? sample_memory() : sample_memory_counters();
  this->last_memory_ = m;
  const InternalRamGuard::Verdict v = this->ram_guard_.update(now, m.internal_free);
  const uint32_t captures = this->screen_ ? this->screen_->pulse_counters().captures : 0U;
  if (v.pause != this->sprites_paused_) {
    this->sprites_paused_ = v.pause;
    if (this->screen_) this->screen_->set_sprite_builds_paused(v.pause);
  }
  if (v.warn) {
    const hm::ui::BulkStats b = hm::ui::bulk_stats();
    char dma[24] = "not probed";
    if (m.walked) {
      snprintf(dma, sizeof(dma), "%u KiB", static_cast<unsigned>(m.dma_largest / 1024U));
    }
    ESP_LOGW(TAG,
             "internal RAM low: %u KiB free, floor %u KiB (was %u KiB), lowest %u KiB, largest "
             "DMA-capable block %s; failed allocations %u, DMA %u (last %u B, caps 0x%x); "
             "hearthmap holds %u KiB in PSRAM (%u refused) and captured %u sprites since; "
             "pulse sprite builds paused (D-064)",
             static_cast<unsigned>(m.internal_free / 1024U),
             static_cast<unsigned>(this->ram_guard_.floor() / 1024U),
             static_cast<unsigned>(v.fell_from / 1024U),
             static_cast<unsigned>(m.internal_min / 1024U), dma,
             static_cast<unsigned>(m.failed_allocs), static_cast<unsigned>(m.failed_dma_allocs),
             static_cast<unsigned>(m.last_failed_size), static_cast<unsigned>(m.last_failed_caps),
             static_cast<unsigned>(b.in_use / 1024U), static_cast<unsigned>(b.failures),
             static_cast<unsigned>(captures - this->captures_at_ok_));
  }
  if (v.recovered) {
    ESP_LOGI(TAG, "internal RAM back to %u KiB: pulse sprite builds resumed",
             static_cast<unsigned>(m.internal_free / 1024U));
  }
  if (!this->ram_guard_.low()) this->captures_at_ok_ = captures;
}

void HearthmapComponent::log_perf_() {
  const uint32_t now = millis();
  if (!this->perf_.due(now)) return;
  // Timed whole (formatting and the three log calls), reported in the next window's work line.
  const uint32_t log_t0 = micros();
  hearthmap_device::PerfWindow w = this->perf_.take(now);
  // The present line's half from the Screen, read before the tally is reset below.
  hearthmap_device::PerfPresent pr;
  pr.checks = this->shown_frames_.checks;
  pr.check_us = this->shown_frames_.check_us;
  pr.frames_us = this->shown_frames_.elapsed_us;
  const uint32_t admitted = this->shown_frames_.admitted;
  const uint32_t batches = this->shown_frames_.batches;
  const uint32_t frozen = this->shown_frames_.frozen;
  if (this->screen_) {
    const hm::ui::PulseCounters c = this->screen_->pulse_counters();
    w.sprite_frames = c.frames - this->last_sprite_frames_;
    w.sprite_dropped = c.dropped - this->last_sprite_dropped_;
    w.sprite_kib = static_cast<uint32_t>(c.tile_bytes / 1024U);
    w.sprite_divisor = c.frame_divisor;
    w.sprite_rate3 = c.frame_rate3;
    if (c.frame_rate3 != this->logged_rate3_ && c.rings_shown + c.rooms_animated > 0) {
      // The rate step memory allows, and what each step needs, whenever it changes (D-053's
      // ladder): the figures to size the sprite budget by.
      this->logged_rate3_ = c.frame_rate3;
      ESP_LOGI(TAG,
               "pulse sprites: rate step %u/3 (%u ring frames a cycle), budget %u KiB; need /1 %u "
               "KiB, 4/3 %u KiB, /2 %u KiB, /4 %u KiB, /8 %u KiB; holding %u KiB",
               static_cast<unsigned>(c.frame_rate3),
               static_cast<unsigned>(48U * 3U / c.frame_rate3),
               static_cast<unsigned>(c.budget_bytes / 1024U),
               static_cast<unsigned>(c.need_bytes[0] / 1024U),
               static_cast<unsigned>(c.need_bytes[1] / 1024U),
               static_cast<unsigned>(c.need_bytes[2] / 1024U),
               static_cast<unsigned>(c.need_bytes[3] / 1024U),
               static_cast<unsigned>(c.need_bytes[4] / 1024U),
               static_cast<unsigned>(c.tile_bytes / 1024U));
    }
    w.sprite_canary = this->canary_failures_;
    w.sprite_not_ready = c.not_ready - this->last_sprite_not_ready_;
    this->last_sprite_not_ready_ = c.not_ready;
    w.sprite_frame_us = static_cast<uint32_t>(c.frame_us - this->last_sprite_frame_us_);
    w.sprite_prepare_us = static_cast<uint32_t>(c.prepare_us - this->last_sprite_prepare_us_);
    this->last_sprite_frame_us_ = c.frame_us;
    w.presented = this->shown_frames_.presented;
    w.present_fallbacks = this->shown_frames_.invalidated;
    std::size_t top = 0;
    for (std::size_t k = 1; k < this->shown_frames_.blocked.size(); ++k) {
      if (this->shown_frames_.blocked[k] > this->shown_frames_.blocked[top]) top = k;
    }
    w.present_block = this->shown_frames_.blocked[top] == 0
                          ? "none"
                          : present_block_name(static_cast<hm::ui::PresentBlock>(top));
    this->shown_frames_ = hm::ui::Screen::ShownFrames{};
    this->last_sprite_prepare_us_ = c.prepare_us;
    this->last_sprite_frames_ = c.frames;
    this->last_sprite_dropped_ = c.dropped;
  }
  // The once-a-second check's latest sample, at most a second old: no heap read of its own
  // (with `heap_probe: off`, the boot figures).
  const MemorySample& m = this->last_memory_;
  const hm::ui::BulkStats b = hm::ui::bulk_stats();
  w.internal_free_kib = static_cast<uint32_t>(m.internal_free / 1024U);
  w.internal_min_kib = static_cast<uint32_t>(m.internal_min / 1024U);
  w.dma_largest_kib = static_cast<uint32_t>(m.dma_largest / 1024U);
  w.dma_largest_probed = m.walked && this->heap_probe_ == HeapProbe::Walk;
  w.bulk_kib = static_cast<uint32_t>(b.in_use / 1024U);
  w.bulk_refused = b.failures;
  w.sprites_paused = this->sprites_paused_;
  w.psram_free_kib = static_cast<uint32_t>(m.psram_free / 1024U);
  w.psram_min_kib = static_cast<uint32_t>(m.psram_min / 1024U);
  w.heap_probe_max_us = take_heap_probe_max_us();
  char line[640];
  hearthmap_device::PerfStats::format(w, line, sizeof(line));
  ESP_LOGD(TAG, "%s", line);
  hearthmap_device::PerfStats::format_memory(w, line, sizeof(line));
  ESP_LOGD(TAG, "%s", line);
  // The worker and what sprite preparation did (D-069, D-071): a third line, so neither of the
  // first two grows past the logger's buffer.
  hearthmap_device::PerfWork k;
  k.worker = this->worker_name_;
  if (this->worker_) {
    const hm::ui::Worker::Stats ws = this->worker_->stats();
    k.worker_busy_us = ws.busy_us - this->last_worker_.busy_us;
    k.worker_jobs = ws.completed - this->last_worker_.completed;
    k.worker_cancelled = ws.cancelled - this->last_worker_.cancelled;
    k.worker_stack_free = this->worker_->stack_free();
    this->last_worker_ = ws;
  }
  if (this->screen_) {
    const hm::ui::PulseCounters c = this->screen_->pulse_counters();
    k.sets_built = c.sets_built - this->last_sets_built_;
    k.sets_kept = c.sets_kept - this->last_sets_kept_;
    k.sets_discarded = c.sets_discarded - this->last_sets_discarded_;
    k.sets_starved =
        static_cast<std::uint32_t>(c.starved_units);  // now, not a count since the last
    this->last_sets_built_ = c.sets_built;
    this->last_sets_kept_ = c.sets_kept;
    this->last_sets_discarded_ = c.sets_discarded;
  }
  k.window_ms = w.window_ms;
  k.log_us = this->last_log_us_;
  hearthmap_device::PerfStats::format_work(k, line, sizeof(line));
  ESP_LOGD(TAG, "%s", line);
  // Every push timed, and what the main loop did that no line accounts for: a fourth line,
  // since the first is already near the logger's 512 bytes.
  pr.window_ms = w.window_ms;
  pr.by = this->present_by_;
  if (this->display_presenter_ != nullptr) {
    // Written by the pushing task: read under the bus lock when that is another task.
    if (this->presenter_task_) this->bus_lock_->lock();
    const DisplayPresenter::PushStats ps = this->display_presenter_->take_stats();
    if (this->presenter_task_) this->bus_lock_->unlock();
    pr.pushes = ps.pushes;
    pr.px = ps.px;
    pr.rotate_us = ps.rotate_us;
    pr.draw_us = ps.draw_us;
    pr.max_us = ps.max_us;
  }
  if (this->player_) {
    const hm::ui::FramePlayer::Stats st = this->player_->stats();
    pr.player = true;
    pr.player_ticks = st.ticks - this->last_player_.ticks;
    pr.player_frames = st.frames - this->last_player_.frames;
    pr.player_skipped = st.skipped - this->last_player_.skipped;
    pr.player_refused = st.refused - this->last_player_.refused;
    pr.player_restarts = st.restarts - this->last_player_.restarts;
    this->last_player_ = st;
  }
  pr.admitted = admitted;
  pr.batches = batches;
  pr.frozen = frozen;
  pr.task_stack_free = this->presenter_task_ ? this->presenter_task_->stack_free() : 0U;
  pr.unaccounted_us =
      hearthmap_device::PerfStats::unaccounted_us(w, pr.frames_us, this->last_log_us_);
  hearthmap_device::PerfStats::format_present(pr, line, sizeof(line));
  ESP_LOGD(TAG, "%s", line);
  this->last_log_us_ = micros() - log_t0;
}

// ---- history (D-081) ----------------------------------------------------------------------------

namespace {
// The panel observes each plant's reading once a minute: a bucket's value is then the
// time-weighted mean of the reading as it stood (core's history.h).
constexpr uint32_t kHistoryObserveMs = 60000;
}  // namespace

// One ring per kept series (each plant's moisture, then each climate pin's temperature and
// humidity: core's history_series()), 674 bytes each (337 two-byte buckets), in one block from
// PSRAM, never internal
// RAM: an earlier build exhausted internal RAM with many sub-16 KiB buffers and killed the hosted
// Wi-Fi link (D-063, D-064). psram_memory() refuses rather than fall back, whatever `ui_storage`
// says. Without the block the panel runs on with no history (the detail says "No history yet").
// Seed targets follow the same order, so plants are asked for first.
void HearthmapComponent::start_history_() {
  const hm::Config& config = this->pipeline_->config();
  hm::history_series(config, this->history_.series);
  const std::size_t rings = this->history_.series.size();
  if (rings == 0) return;
  const std::size_t ring_codes = hm::HistoryRing::storage_size(hm::kDefaultHistoryBuckets);
  const std::size_t bytes = rings * ring_codes * sizeof(hm::HistoryCode);
  this->history_storage_ = static_cast<hm::HistoryCode*>(psram_memory().allocate(bytes, 4));
  if (this->history_storage_ == nullptr) {
    ESP_LOGW(TAG, "history: no PSRAM for %u bytes (%u series); the overlay will show no history",
             static_cast<unsigned>(bytes), static_cast<unsigned>(rings));
    this->history_.series.clear();
    return;
  }
  this->history_bytes_ = bytes;
  std::size_t plants = 0;
  for (std::size_t i = 0; i < rings; ++i) {
    hm::HistorySeries& s = this->history_.series[i];
    s.ring = hm::HistoryRing(this->history_storage_ + i * ring_codes, hm::kDefaultHistoryBuckets,
                             hm::kDefaultHistoryBucketSeconds,
                             hm::history_encoding(s.role, config.temperature_unit));
    plants += s.role == hm::Role::Moisture ? 1U : 0U;
    for (const hm::EntityBinding& b : config.pins[s.pin].entities) {
      if (b.role == s.role) this->seed_targets_.push_back({s.pin, s.role, b.entity_id.c_str()});
    }
  }
  ESP_LOGI(
      TAG,
      "history: %u series (%u plants, %u climate), 7 days of 30 min buckets, %u bytes in PSRAM",
      static_cast<unsigned>(rings), static_cast<unsigned>(plants),
      static_cast<unsigned>(rings - plants), static_cast<unsigned>(bytes));
#ifdef HEARTHMAP_HISTORY_SEED  // `history_seed: true`, the default
  this->seeder_ = std::make_unique<HistorySeeder>(this->seed_targets_.size());
  // The plateau rule (D-086): until a pot's history has arrived, its live reading alone does not
  // call it dry (core holds that verdict for a pending series); seed_history_step_() ends it.
  if (config.soil.rule == hm::SoilRule::Plateau && plants > 0) {
    this->seed_hold_ = SeedHold(true);
    for (hm::HistorySeries& s : this->history_.series) s.pending = s.role == hm::Role::Moisture;
  }
#endif
}

void HearthmapComponent::observe_history_(bool connected) {
  if (this->history_storage_ == nullptr) return;
  const uint32_t now_ms = millis();
  if (this->observed_once_ && now_ms - this->last_observe_ms_ < kHistoryObserveMs) return;
  this->observed_once_ = true;
  this->last_observe_ms_ = now_ms;
  // Observed only while Home Assistant confirms the readings; while it is away the rings only
  // advance, so the outage is a gap the next connection's seed fills (history_seed.h).
  record_history(this->pipeline_->config(), this->readings_, this->clock_->timestamp_now(),
                 connected, this->history_);
}

void HearthmapComponent::seed_history_step_() {
#ifdef HEARTHMAP_HISTORY_SEED
  if (!this->seeder_) return;
  const uint32_t now_ms = millis();
  const bool before = this->seeder_->in_round();
  const bool api_connected = api::global_api_server->is_connected_with_state_subscription();
  // No round without a valid clock: the request's times come from it.
  this->seeder_->set_connected(api_connected && this->clock_->now().is_valid(), now_ms);
  if (this->seeder_->in_round() && !before) {
    this->seed_ok_ = 0;
    this->seed_buckets_ = 0;
    this->seed_failed_ = 0;
    this->seed_empty_ = 0;
    this->seed_started_ms_ = now_ms;
  }
  const HistorySeeder::Step step = this->seeder_->step(now_ms);
  switch (step.kind) {
    case HistorySeeder::Step::Kind::Idle: break;
    case HistorySeeder::Step::Kind::Send: this->send_seed_request_(step); break;
    case HistorySeeder::Step::Kind::TimedOut:
      ESP_LOGW(TAG,
               "history: no reply from Home Assistant to recorder.get_statistics for %s within "
               "20 s; not asking for the other plants on this connection. Likely causes: the "
               "device option \"Allow the device to perform Home Assistant actions\" is off; Home "
               "Assistant had not yet subscribed to actions (ESPHome then logs the action as "
               "dropped); or the action failed in Home Assistant without a reply (see its log). "
               "Each plant's history fills from live readings meanwhile",
               this->seed_targets_[step.target].entity);
      break;
    case HistorySeeder::Step::Kind::Exhausted:
      ESP_LOGW(TAG,
               "history: %u requests to Home Assistant are still unanswered; not asking again "
               "until one is (each keeps a reply callback in ESPHome's API). Each series fills "
               "from live readings meanwhile",
               static_cast<unsigned>(this->seeder_->outstanding()));
      break;
    case HistorySeeder::Step::Kind::Done:
      ESP_LOGI(TAG,
               "history: asked Home Assistant for %u series in %u s: %u seeded (%u buckets), %u "
               "with no statistics, %u failed",
               static_cast<unsigned>(this->seed_targets_.size()),
               static_cast<unsigned>((now_ms - this->seed_started_ms_) / 1000U),
               static_cast<unsigned>(this->seed_ok_), static_cast<unsigned>(this->seed_buckets_),
               static_cast<unsigned>(this->seed_empty_), static_cast<unsigned>(this->seed_failed_));
      break;
  }
  // The hold on dry verdicts (D-086) ends with the first round, or kSeedHoldMs after the API
  // first connected: every pot is judged from then on, history or not.
  if (this->seed_hold_.update(api_connected,
                              this->seeder_->rounds() > 0 && !this->seeder_->in_round(), now_ms)) {
    for (hm::HistorySeries& s : this->history_.series) s.pending = false;
    this->dirty_ = true;
  }
#endif
}

#ifdef HEARTHMAP_HISTORY_SEED
// One recorder.get_statistics action for one plant. Its content is build_seed_request()'s
// (history_seed.h, tested on the host): this only copies it into ESPHome's message. Nothing
// large is allocated. The reply's JSON is parsed by ESPHome's API into a document in PSRAM
// (json_util.cpp's SpiRamAllocator, PSRAM first) from a receive buffer that is PSRAM first too
// (APIBuffer's RAMAllocator); parse_seed_reply() reads its one string in place.
void HearthmapComponent::send_seed_request_(const HistorySeeder::Step& step) {
  const SeedTarget& target = this->seed_targets_[step.target];
  SeedRequest built;
  if (!build_seed_request(target.entity, this->clock_->timestamp_now(), built)) {
    // Nothing is sent, so nothing is awaited.
    this->seeder_->stop();
    ESP_LOGW(TAG,
             "history: the clock's time cannot be written as a date; not asking Home Assistant");
    return;
  }
  auto ref = [](const char* s) { return ProgmemStringRef(s, strlen(s)); };
  api::HomeassistantActionRequest req;
  req.service = ref(built.action);
  req.is_event = false;
  req.data.init(built.fields.size());
  for (const SeedRequest::Field& kv : built.fields) {
    auto& f = req.data.emplace_back();
    f.key = ref(kv.key);
    f.value = ref(kv.value);
  }
  req.call_id = step.call_id;
  req.wants_response = true;
  req.response_template = StringRef(built.response_template, strlen(built.response_template));
  {
    // A fresh id per request; captures only the id (the target is the seeder's to know). The
    // seeder bounds how many such callbacks may wait unanswered (history_seed.h).
    const uint32_t call_id = step.call_id;
    api::global_api_server->register_action_response_callback(
        call_id, [this, call_id](const api::ActionResponse& response) {
          this->on_seed_reply_(call_id, response);
        });
  }
  ESP_LOGD(TAG, "history: asking Home Assistant for %s from %s to %s", target.entity, built.start,
           built.end);
  api::global_api_server->send_homeassistant_action(req);
}

void HearthmapComponent::on_seed_reply_(uint32_t call_id, const api::ActionResponse& response) {
  if (!this->seeder_) return;
  // A reply after its timeout, or after the connection dropped, is not awaited any more.
  const std::optional<std::size_t> target = this->seeder_->on_reply(call_id, millis());
  if (!target) return;
  const char* entity = this->seed_targets_[*target].entity;
  // Answered, whatever the answer: this series' dry verdict waits no longer (D-086).
  for (hm::HistorySeries& s : this->history_.series) {
    if (s.pin == this->seed_targets_[*target].pin && s.role == this->seed_targets_[*target].role &&
        s.pending) {
      s.pending = false;
      this->dirty_ = true;
    }
  }
  if (!response.is_success()) {
    ++this->seed_failed_;
    const StringRef& err = response.get_error_message();
    ESP_LOGW(TAG, "history: Home Assistant refused recorder.get_statistics for %s: %.*s", entity,
             static_cast<int>(err.size()), err.c_str());
    return;
  }
  const char* text = response.get_json()["response"].as<const char*>();
  if (text == nullptr) {
    ++this->seed_failed_;
    ESP_LOGW(TAG, "history: Home Assistant's reply for %s carries no text", entity);
    return;
  }
  const hm::Config& config = this->pipeline_->config();
  const std::size_t pin = this->seed_targets_[*target].pin;
  const hm::Role role = this->seed_targets_[*target].role;
  const hm::Timestamp now = this->clock_->timestamp_now();
  // Checked before any row is used: a reply naming another statistic seeds nothing.
  const SeedParse check = parse_seed_reply(text, [](const SeedRow&) {});
  if (check.ok && !check.entity.empty() && check.entity != std::string_view(entity)) {
    ++this->seed_failed_;
    ESP_LOGW(TAG, "history: a reply for %.*s arrived while asking for %s; ignored",
             static_cast<int>(check.entity.size()), check.entity.data(), entity);
    return;
  }
  std::size_t buckets = 0;
  const SeedParse p = parse_seed_reply(text, [&](const SeedRow& row) {
    buckets += hm::seed_history(config, pin, role, now, row.start, kSeedPeriodSeconds, row.mean,
                                this->history_);
  });
  if (!p.ok) {
    ++this->seed_failed_;
    ESP_LOGW(TAG, "history: unreadable reply for %s (%s)", entity, p.error);
  } else if (p.rows == 0) {
    // Answered, with nothing in it: the round goes on (an unknown entity, or one without a
    // state_class, gets {} from recorder.get_statistics, not an error).
    ++this->seed_empty_;
    ESP_LOGI(TAG,
             "history: Home Assistant has no statistics for %s (it keeps them only for sensors "
             "with a state_class); its history fills from live readings",
             entity);
  } else {
    ++this->seed_ok_;
    this->seed_buckets_ += static_cast<uint32_t>(buckets);
    ESP_LOGD(TAG, "history: %s: %u hours, %u buckets filled", entity, static_cast<unsigned>(p.rows),
             static_cast<unsigned>(buckets));
    this->dirty_ = true;  // the open detail's graphs may have changed
  }
}
#endif

void HearthmapComponent::show_status_(const char* text) {
  if (this->status_ == nullptr) {
    // The top layer of the display this component's LVGL instance drives (not LVGL's default
    // display, which can be another one when a device has two LVGL instances).
    this->status_ = lv_label_create(
        lv_display_get_layer_top(lv_obj_get_display(this->lvgl_->get_screen_active())));
    lv_obj_set_size(this->status_, lv_pct(100), lv_pct(100));
    this->style_status_();
    lv_obj_set_style_bg_opa(this->status_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(this->status_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_pad_all(this->status_, 48, 0);
    lv_obj_set_clickable(this->status_, true);  // swallow taps while shown
  }
  lv_label_set_text(this->status_, text);
  lv_obj_set_hidden(this->status_, false);
}

void HearthmapComponent::style_status_() {
  if (this->status_ == nullptr) return;
  lv_obj_set_style_bg_color(this->status_, lv_color_hex(hm::ui::theme::current().background), 0);
  lv_obj_set_style_text_color(this->status_, lv_color_hex(hm::ui::theme::current().text_primary),
                              0);
}

void HearthmapComponent::hide_status_() {
  if (this->status_ != nullptr) lv_obj_set_hidden(this->status_, true);
}

void HearthmapComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "hearthmap blitter: %s, present: %s", this->blitter_name_,
                this->presenter_name_);
  if (this->pulse_mode_ != hm::ui::PulseMode::Animated) {
    ESP_LOGCONFIG(TAG, "  Pulse sprites: %s (bisecting aid, D-063)",
                  this->pulse_mode_ == hm::ui::PulseMode::Still ? "still" : "off");
  }
#ifdef HEARTHMAP_DIAGNOSTICS
  ESP_LOGCONFIG(TAG, "  Diagnostics: hosted link report every 10 s on the UART (D-063)");
#endif
  ESP_LOGCONFIG(TAG, "  UI storage: %s; internal RAM floor %u KiB",
                this->ui_storage_psram_ ? "PSRAM through the memory port"
                                        : "malloc, as before D-064 (bisecting aid)",
                static_cast<unsigned>(this->ram_guard_.floor() / 1024U));
  ESP_LOGCONFIG(TAG, "  Worker: %s (heat rebuilds and sprite frames, D-069)", this->worker_name_);
  if (this->present_table_) {
    ESP_LOGCONFIG(TAG, "  Present: pushed by %s (frame player, D-082)", this->present_by_);
  }
  if (this->theme_follow_.mode() == ThemeMode::Auto) {
    ESP_LOGCONFIG(TAG, "  Theme: auto, following %s (dark until it is above the horizon, D-084)",
                  this->theme_entity_);
  } else {
    ESP_LOGCONFIG(TAG, "  Theme: %s",
                  this->theme_follow_.mode() == ThemeMode::Light ? "light" : "dark");
  }
#ifdef HEARTHMAP_FEEDBACK
  ESP_LOGCONFIG(TAG, "  Feedback button: on (an event and a detail text sensor, D-086)");
#endif
  ESP_LOGCONFIG(TAG, "  Sprite memory share: %u%% of spare PSRAM (D-082)",
                static_cast<unsigned>(this->sprite_memory_share_));
  ESP_LOGCONFIG(TAG, "  Heap probe: %s (D-067)",
                this->heap_probe_ == HeapProbe::Counters ? "counters"
                : this->heap_probe_ == HeapProbe::Walk   ? "walk, once a second (bisecting aid)"
                                                         : "off (internal RAM floor blind)");
#ifdef CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO
#ifdef CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL
  ESP_LOGCONFIG(TAG, "  Hosted SDIO packet pool: on (reserved when the link starts, D-064)");
#else
  ESP_LOGCONFIG(TAG, "  Hosted SDIO packet pool: off, frames come from the DMA heap (D-064)");
#endif
#endif
  ESP_LOGCONFIG(TAG,
                "hearthmap:\n"
                "  Config: %s\n"
                "  Entities subscribed: %u\n"
                "  Photo images (all sizes): %u\n"
                "  Refresh interval: %u ms\n"
                "  Min redraw interval: %u ms\n"
                "  Heat refresh interval: %u ms",
                hearthmap_gen::kConfigSourceName,
                static_cast<unsigned>(hearthmap_gen::kSubscribedEntityCount),
                hearthmap_gen::kPhotoCount, static_cast<unsigned>(this->refresh_interval_ms_),
                static_cast<unsigned>(this->min_redraw_interval_ms_),
                static_cast<unsigned>(this->heat_refresh_interval_ms_));
#ifdef HEARTHMAP_HISTORY_SEED
  ESP_LOGCONFIG(TAG,
                "  History: seeded from Home Assistant's statistics at each connection (needs "
                "\"Allow the device to perform Home Assistant actions\", D-081)");
#else
  ESP_LOGCONFIG(TAG, "  History: from live readings only (history_seed: false, D-081)");
#endif
  if (this->phase_ == Phase::Failed)
    ESP_LOGCONFIG(TAG, "  FAILED: config refused or out of memory, see errors above");
}

}  // namespace esphome::hearthmap_panel
