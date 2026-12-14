"""hearthmap: a house heatmap wall panel on LVGL, fed by Home Assistant.

YAML:

    hearthmap:
      config: hearthmap.json   # a schema-valid config (schema/hearthmap.schema.json)
      photos: photos           # directory holding <photo id>.png for plant pins
      time_id: ha_time         # an ESPHome time source; nothing is judged before it is valid
      # optional: lvgl_id, refresh_interval (30s), min_redraw_interval (500ms),
      #           heat_refresh_interval (15s), touchscreen_id (touch latency in the perf log),
      #           blitter (software | ppa; default software), present (false) with display_id
      #           internal_ram_floor (64kB; below it, warn and pause sprite builds; 0: off, D-064)
      #           heap_probe (counters | walk | off; default counters, D-067)
      #           history_seed (true; ask Home Assistant's recorder for each plant's past week at
      #           every API connection, D-081; needs the device option "Allow the device to
      #           perform Home Assistant actions", and does nothing harmful without it)
      # bisecting aids for the hosted Wi-Fi link (D-063), off by default:
      #           diagnostics (false), pulse_sprites (animated | still | off; default animated)
      # bisecting aids for the blue flash (D-067), default as shipped:
      #           heap_probe: walk, hosted_packet_pool (true), ui_storage (psram | system)
      # heat rebuilds and sprite frames on the other core (D-069), default true; false runs the
      # same jobs inline in loop() slices, a bisecting aid for the threading only (the jobs
      # themselves, kept sets, tile pieces and the step structure are the same either way):
      #           worker (true)
      # with present: true, pulse frames pushed by a task on the other core (D-082), default
      # true; false pushes them from loop() by the same player, as a single-core chip does:
      #           presenter_task (true)
      # the pulse sprites' share of spare PSRAM, percent 50..90 (D-082):
      #           sprite_memory_share (75)
      # the UI's colours (D-084): dark | light | auto; default dark. auto follows a Home Assistant
      # entity, light while it reads above_horizon and dark below (dark until it first answers):
      #           theme (dark), theme_entity (sun.sun; auto only)
      # the soil-rule pilot's feedback button on plant and soil details (D-086), default false;
      # true creates an event entity ("Plant feedback", one event type per plant or soil pin id)
      # and a text sensor ("Plant feedback detail", the record of what the panel showed), both
      # overridable like any ESPHome entity (name, icon, id...):
      #           feedback (false), feedback_event, feedback_detail

Build-time work lives in hearthmap_codegen.py (pure Python, unit-tested); this file is only the
ESPHome surface. See README.md for how core and ui_lvgl reach the build.
"""

from __future__ import annotations

import json
import logging
from pathlib import Path

import esphome.codegen as cg
from esphome.components import display, event, text_sensor
from esphome.components import time as time_
from esphome.components.touchscreen import Touchscreen
from esphome.components.lvgl.defines import CONF_LVGL_ID, add_lv_use, get_lv_fonts_used
from esphome.components.lvgl.lvcode import LvglComponent
import esphome.config_validation as cv
import esphome.final_validate as fv
from esphome.const import CONF_ID, CONF_NAME, CONF_TIME_ID, CONF_WATCHDOG_TIMEOUT
from esphome.core import CORE, coroutine_with_priority
from esphome.coroutine import CoroPriority

from . import hearthmap_codegen as gen

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = ["@abradner"]
DEPENDENCIES = ["api", "lvgl", "time"]


def _yaml_true(value) -> bool:
    try:
        return bool(cv.boolean(value))
    except cv.Invalid:
        return False


def AUTO_LOAD(config: dict | None) -> list[str]:
    """The history seed reads Home Assistant's action replies as JSON, which ESPHome's API parses
    with its json component (D-081); the feedback button records through an event and a text
    sensor (D-086). A falsy config is a tooling probe for the maximal set."""
    out = []
    if not config or config.get(CONF_HISTORY_SEED, True):
        out.append("json")
    if not config or _yaml_true(config.get(CONF_FEEDBACK, False)):
        out += ["event", "text_sensor"]
    return out


CONF_CONFIG = "config"
CONF_PHOTOS = "photos"
CONF_REFRESH_INTERVAL = "refresh_interval"
CONF_MIN_REDRAW_INTERVAL = "min_redraw_interval"
CONF_HEAT_REFRESH_INTERVAL = "heat_refresh_interval"
CONF_TOUCHSCREEN_ID = "touchscreen_id"
CONF_BLITTER = "blitter"
CONF_PRESENT = "present"
CONF_DISPLAY_ID = "display_id"
CONF_DIAGNOSTICS = "diagnostics"
CONF_PULSE_SPRITES = "pulse_sprites"
CONF_INTERNAL_RAM_FLOOR = "internal_ram_floor"
CONF_HEAP_PROBE = "heap_probe"
CONF_HOSTED_PACKET_POOL = "hosted_packet_pool"
CONF_UI_STORAGE = "ui_storage"
CONF_HISTORY_SEED = "history_seed"
CONF_WORKER = "worker"
CONF_PRESENTER_TASK = "presenter_task"
CONF_SPRITE_MEMORY_SHARE = "sprite_memory_share"
CONF_THEME = "theme"
CONF_THEME_ENTITY = "theme_entity"
CONF_FEEDBACK = "feedback"
CONF_FEEDBACK_EVENT = "feedback_event"
CONF_FEEDBACK_DETAIL = "feedback_detail"

# The component lives at <repo>/components/hearthmap; core/, ui_lvgl/ and schema/ are siblings
# of components/ in the same checkout. ESPHome clones the whole repo (depth 1) for a github://
# source, and a local source is a working tree, so they are present either way.
REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA_PATH = REPO_ROOT / "schema" / "hearthmap.schema.json"

hearthmap_panel_ns = cg.esphome_ns.namespace("hearthmap_panel")
HearthmapComponent = hearthmap_panel_ns.class_("HearthmapComponent", cg.Component)
BlitterKind = hearthmap_panel_ns.enum("BlitterKind", is_class=True)
# `blitter: ppa` routes large pixel moves to the ESP32-P4's PPA (ppa_blitter.h, D-057); any other
# target, or a refused driver, falls back to plain C++ at runtime, so it only ever costs speed.
BLITTER_KINDS = {"software": BlitterKind.Software, "ppa": BlitterKind.Ppa}
PulseMode = cg.global_ns.namespace("hearthmap").namespace("ui").enum("PulseMode", is_class=True)
# `pulse_sprites: still` composes the sprites but never animates them; `off` never builds them.
# For bisecting the hosted Wi-Fi link fault (docs/decisions.md D-063), not for normal use.
PULSE_MODES = {"animated": PulseMode.Animated, "still": PulseMode.Still, "off": PulseMode.Off}
HeapProbe = hearthmap_panel_ns.enum("HeapProbe", is_class=True)
# What the once-a-second memory check reads (heap_watch.h, D-067). `walk` restores the
# largest-free-block walks, which hold interrupts off long enough to flash the panel blue; it
# is there to reproduce that, not for normal use. `off` leaves the internal-RAM floor blind.
HEAP_PROBES = {"counters": HeapProbe.Counters, "walk": HeapProbe.Walk, "off": HeapProbe.Off}
UI_STORAGES = ("psram", "system")
ThemeMode = hearthmap_panel_ns.enum("ThemeMode", is_class=True)
THEME_MODES = {"dark": ThemeMode.Dark, "light": ThemeMode.Light, "auto": ThemeMode.Auto}


def _load_schema() -> dict:
    if not SCHEMA_PATH.is_file():
        raise cv.Invalid(
            f"hearthmap: {SCHEMA_PATH} not found. The component must be used from a checkout of "
            "the hearthmap repository (external_components: github://... or a local path to its "
            "components/ directory), not copied out on its own."
        )
    return json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))


def _load_document(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as e:
        raise cv.Invalid(f"hearthmap config {path.name}: not valid JSON: {e}") from e


def _validate_document(config: dict) -> dict:
    """Schema check and photo check at config time, so `esphome config` already fails on a bad
    config. The semantic rules are core's validate(), run at boot (README.md)."""
    path = Path(config[CONF_CONFIG])
    doc = _load_document(path)
    errors = gen.check_schema(_load_schema(), doc)
    if errors:
        listed = "\n".join(f"  {p or '/'}: {m}" for p, m in errors[:20])
        more = f"\n  ...and {len(errors) - 20} more" if len(errors) > 20 else ""
        raise cv.Invalid(f"hearthmap config {path.name} does not match the schema:\n{listed}{more}", [CONF_CONFIG])
    try:
        gen.check_photos(doc, Path(config[CONF_PHOTOS]) if CONF_PHOTOS in config else None)
    except gen.ConfigError as e:
        raise cv.Invalid(f"hearthmap config {path.name}: {e}", [CONF_PHOTOS]) from e
    try:
        # Anything C++ cannot hold (an integer outside its field's type) fails here, at config
        # time, rather than in to_code.
        gen.emit_config_source(doc, _load_schema(), path.name)
    except gen.ConfigError as e:
        raise cv.Invalid(f"hearthmap config {path.name}: {e}", [CONF_CONFIG]) from e
    return config


def _sprite_share(value):
    value = cv.int_(value)
    try:
        return gen.sprite_memory_share(value)
    except ValueError as err:
        raise cv.Invalid(str(err)) from err


def _validate_theme(config: dict) -> dict:
    try:
        gen.theme_settings(config[CONF_THEME], config.get(CONF_THEME_ENTITY))
    except ValueError as err:
        raise cv.Invalid(str(err), [CONF_THEME_ENTITY]) from err
    return config


def _validate_feedback(config: dict) -> dict:
    """D-086: with `feedback: true` the component creates its two entities, named by default; a
    `feedback_event` or `feedback_detail` block overrides the defaults (name, icon, id, ...).
    Without it, those blocks are refused rather than silently unused."""
    if not config[CONF_FEEDBACK]:
        for key in (CONF_FEEDBACK_EVENT, CONF_FEEDBACK_DETAIL):
            if key in config:
                raise cv.Invalid(f"{key} needs feedback: true", [key])
        return config
    doc = _load_document(Path(config[CONF_CONFIG]))
    try:
        gen.feedback_event_types(doc)
    except gen.ConfigError as e:
        raise cv.Invalid(str(e), [CONF_FEEDBACK]) from e
    if CONF_FEEDBACK_EVENT not in config:
        config[CONF_FEEDBACK_EVENT] = event.event_schema()({CONF_NAME: gen.FEEDBACK_EVENT_NAME})
    if CONF_FEEDBACK_DETAIL not in config:
        config[CONF_FEEDBACK_DETAIL] = text_sensor.text_sensor_schema()(
            {CONF_NAME: gen.FEEDBACK_DETAIL_NAME}
        )
    return config


def _validate_present(config: dict) -> dict:
    if config[CONF_PRESENT] and CONF_DISPLAY_ID not in config:
        raise cv.Invalid("present: true needs display_id (the display LVGL draws to)", [CONF_PRESENT])
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(HearthmapComponent),
            cv.GenerateID(CONF_LVGL_ID): cv.use_id(LvglComponent),
            cv.Required(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
            cv.Required(CONF_CONFIG): cv.file_,
            cv.Optional(CONF_PHOTOS): cv.directory,
            cv.Optional(CONF_REFRESH_INTERVAL, default="30s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(seconds=1), max=cv.TimePeriod(minutes=10)),
            ),
            cv.Optional(CONF_MIN_REDRAW_INTERVAL, default="500ms"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(milliseconds=50), max=cv.TimePeriod(seconds=10)),
            ),
            # How often changed readings may rebuild the heat image (about a second of work on the
            # panel). The first image and a layer change are never held back (README.md, "Cost").
            cv.Optional(CONF_HEAT_REFRESH_INTERVAL, default="15s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=cv.TimePeriod(seconds=1), max=cv.TimePeriod(minutes=10)),
            ),
            # Optional: lets the perf log time a touch from the touchscreen's read to LVGL's press.
            cv.Optional(CONF_TOUCHSCREEN_ID): cv.use_id(Touchscreen),
            cv.Optional(CONF_BLITTER, default="software"): cv.enum(BLITTER_KINDS, lower=True),
            # `present: true` lets small animated tiles reach the panel without an LVGL refresh
            # (display_presenter.h, D-058); needs the display LVGL draws to.
            cv.Optional(CONF_PRESENT, default=False): cv.boolean,
            cv.Optional(CONF_DISPLAY_ID): cv.use_id(display.Display),
            # A 10 s heap / SDIO / Wi-Fi / lwIP / task report on the UART (hosted_diag.h, D-063).
            cv.Optional(CONF_DIAGNOSTICS, default=False): cv.boolean,
            # A bare `off` is YAML false: read it as "off" (hearthmap_codegen.yaml_off).
            cv.Optional(CONF_PULSE_SPRITES, default="animated"): cv.All(
                gen.yaml_off, cv.enum(PULSE_MODES, lower=True)
            ),
            # Internal RAM below this: a rate-limited warning, and pulse sprite builds pause so
            # the hosted Wi-Fi driver keeps its DMA frames (internal_ram_guard.h, D-064). 0: off.
            cv.Optional(CONF_INTERNAL_RAM_FLOOR, default="64kB"): cv.All(
                cv.validate_bytes, cv.int_range(min=0, max=400_000)
            ),
            cv.Optional(CONF_HEAP_PROBE, default="counters"): cv.All(
                gen.yaml_off, cv.enum(HEAP_PROBES, lower=True)
            ),
            # Bisecting aids for the blue flash (D-067): `false` leaves esp-hosted's SDIO packet
            # pool at its own default (off); `system` keeps the UI's bulk storage on malloc.
            cv.Optional(CONF_HOSTED_PACKET_POOL, default=True): cv.boolean,
            cv.Optional(CONF_UI_STORAGE, default="psram"): cv.one_of(*UI_STORAGES, lower=True),
            # Each plant's past week from Home Assistant's recorder at API connect (D-081).
            cv.Optional(CONF_HISTORY_SEED, default=True): cv.boolean,
            # Heat rebuilds and sprite frames on a task on the other core (D-069); `false` runs
            # the same jobs inline in loop() slices. It bisects the threading only: what the
            # jobs do (kept sets D-071, tile pieces D-070, their steps) is the same either way.
            cv.Optional(CONF_WORKER, default=True): cv.boolean,
            # With `present: true`: pulse frames pushed by a task on the other core, which the
            # main loop never waits on (D-082); `false` pushes them from loop() by the same
            # frame player, as a single-core chip does (a bisecting aid).
            cv.Optional(CONF_PRESENTER_TASK, default=True): cv.boolean,
            # The pulse sprites' share of the PSRAM left past the 6 MiB reserve and the map bake,
            # percent (D-082): more frames per cycle for less headroom.
            cv.Optional(CONF_SPRITE_MEMORY_SHARE, default=gen.SPRITE_MEMORY_SHARE_DEFAULT): _sprite_share,
            # The UI's colour set (ui_lvgl's theme.h, D-084): dark, light, or auto, following
            # theme_entity (sun.sun by default): a full rebuild of the screen at each change.
            cv.Optional(CONF_THEME, default=gen.THEME_DEFAULT): cv.one_of(*gen.THEMES, lower=True),
            cv.Optional(CONF_THEME_ENTITY): cv.entity_id,
            # The soil-rule pilot's feedback button (D-086): an event entity and a text sensor,
            # created here, so Home Assistant needs no configuration of its own.
            cv.Optional(CONF_FEEDBACK, default=False): cv.boolean,
            cv.Optional(CONF_FEEDBACK_EVENT): event.event_schema(),
            cv.Optional(CONF_FEEDBACK_DETAIL): text_sensor.text_sensor_schema(),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _validate_document,
    _validate_present,
    _validate_theme,
    _validate_feedback,
)


# LVGL widgets (and the flex layout) ui_lvgl uses from C++, and the built-in fonts its builtin_fonts() names
# (ui_lvgl/include/hearthmap/ui/fonts.h). LVGL compiles only what a build declares.
UI_WIDGETS = ("label", "line", "image", "arc", "flex")
UI_FONTS = tuple(f"montserrat_{px}" for px in (20, 22, 24, 26, 28, 30, 34))


def _check_watchdog(full_config: dict) -> None:
    floor_ms = gen.hosted_watchdog_floor_ms(full_config)
    if floor_ms is None:
        return
    wdt = full_config.get("esp32", {}).get(CONF_WATCHDOG_TIMEOUT)
    wdt_ms = int(wdt.total_milliseconds) if wdt is not None else 5000
    if wdt_ms < floor_ms:
        raise cv.Invalid(
            f"hearthmap: esp32 watchdog_timeout is {wdt_ms // 1000}s, but each Wi-Fi call to the "
            f"esp32_hosted co-processor may wait up to its RPC timeout, and a main-loop pass can meet "
            f"{gen.HOSTED_RPCS_PER_PASS} of them while the link is failing, so a silent co-processor resets "
            f"the panel. Set `esp32: watchdog_timeout: {-(-floor_ms // 1000)}s` or more (D-061)."
        )


def _note_hidden_warnings(full_config: dict) -> None:
    if gen.hosted_warnings_hidden(full_config):
        _LOGGER.warning(
            "hearthmap: esp32 framework log_level is below WARN, so esp-hosted's out-of-memory "
            "warnings (a Wi-Fi link dropping packets) are compiled out. Consider "
            "`esp32: framework: log_level: WARN` (D-063, D-064)."
        )


def _final_validate(config: dict) -> dict:
    # Done at validation time so it precedes lvgl's to_code, which emits the LV_USE_* and
    # LV_FONT_* defines from these sets.
    add_lv_use(*UI_WIDGETS)
    get_lv_fonts_used().update(UI_FONTS)
    full = fv.full_config.get()
    _check_watchdog(full)
    if not config[CONF_DIAGNOSTICS]:  # diagnostics opens those warnings itself
        _note_hidden_warnings(full)
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


def _write_build_tree(config: dict) -> None:
    """Generate the tables and photos and copy core/ui_lvgl into the firmware's src/ tree."""
    doc_path = Path(config[CONF_CONFIG])
    doc = _load_document(doc_path)
    generated = gen.emit_config_source(doc, _load_schema(), doc_path.name)
    photos = gen.check_photos(doc, Path(config[CONF_PHOTOS]) if CONF_PHOTOS in config else None)
    photos_h, photos_cpp = gen.emit_photos(photos)

    lib = gen.library_files(REPO_ROOT)
    files: dict[str, bytes] = {rel: src.read_bytes() for rel, src in lib.items()}
    files[f"{gen.GEN_DIR}/generated_config.h"] = generated.header.encode()
    files[f"{gen.GEN_DIR}/generated_config.cpp"] = generated.source.encode()
    files[f"{gen.GEN_DIR}/photos.h"] = photos_h.encode()
    files[f"{gen.GEN_DIR}/photos.cpp"] = photos_cpp.encode()
    owned = {gen.LIB_DIR, gen.GEN_DIR} | gen.public_include_roots(lib)
    gen.sync_tree(Path(CORE.relative_src_path()), files, owned)


def _diagnostics_sdkconfig() -> None:
    """What `diagnostics: true` needs from ESP-IDF and esp-hosted (D-063): esp-hosted's SDIO
    packet counters (read by hosted_diag.cpp; their own periodic INFO line stays below the
    runtime log level), FreeRTOS run-time stats for the task table, and a compiled log ceiling
    of INFO, so that esp-hosted's WARN lines exist for hosted_diag.cpp to let through at runtime
    (ESPHome compiles ESP-IDF's log at ERROR by default)."""
    from esphome.components.esp32 import add_idf_sdkconfig_option

    add_idf_sdkconfig_option("CONFIG_ESP_HOSTED_HOST_PKT_STATS", True)
    add_idf_sdkconfig_option("CONFIG_ESP_HOSTED_HOST_PKT_STATS_INTERVAL_SEC", 600)
    add_idf_sdkconfig_option("CONFIG_FREERTOS_USE_TRACE_FACILITY", True)
    add_idf_sdkconfig_option("CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS", True)
    add_idf_sdkconfig_option("CONFIG_LOG_MAXIMUM_LEVEL_INFO", True)


def _hosted_mempool() -> None:
    """esp-hosted's SDIO packet pool (D-064): with it, every frame the P4 sends or reads comes
    from 31 blocks of 1536 bytes (about 47 KiB of DMA-capable internal RAM) reserved once when
    the link starts (the RX queue's 20 plus 11; esp-hosted 3.1.0, eh_host_bus_sdio.c), instead of
    a fresh heap_caps_malloc(1536, MALLOC_CAP_DMA) per frame that fails once internal RAM is
    short. A full pool drops a frame until one is freed; it never asks the heap. Set as a
    default, so a user's own sdkconfig_options value wins."""
    from esphome.components.esp32 import set_idf_sdkconfig_default

    set_idf_sdkconfig_default("CONFIG_ESP_HOSTED_HOST_SDIO_USE_MEMPOOL", True)


@coroutine_with_priority(CoroPriority.FINAL)
async def _psram_malloc() -> None:
    """Let plain malloc/new use PSRAM for large blocks. The psram component sets
    CONFIG_SPIRAM_USE_CAPS_ALLOC (PSRAM only through heap_caps_malloc), but ui_lvgl's
    core keeps its heat field and room mask in std::vectors (over 100 KiB on the panel), more than
    the P4's internal RAM can spare. With CONFIG_SPIRAM_USE_MALLOC, blocks above
    CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (16 KiB by default) go to PSRAM and small ones stay
    internal, which is why ui_lvgl's bulk storage does not rely on it: many small buffers would
    all land in internal RAM (D-064); they go through the memory port instead. Run at FINAL
    priority so it lands after the psram component's own setting."""
    from esphome.components.esp32 import add_idf_sdkconfig_option

    add_idf_sdkconfig_option("CONFIG_SPIRAM_USE_CAPS_ALLOC", False)
    add_idf_sdkconfig_option("CONFIG_SPIRAM_USE_MALLOC", True)


async def to_code(config: dict) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_lvgl(await cg.get_variable(config[CONF_LVGL_ID])))
    cg.add(var.set_time(await cg.get_variable(config[CONF_TIME_ID])))
    cg.add(var.set_refresh_interval_ms(config[CONF_REFRESH_INTERVAL].total_milliseconds))
    cg.add(var.set_min_redraw_interval_ms(config[CONF_MIN_REDRAW_INTERVAL].total_milliseconds))
    cg.add(var.set_heat_refresh_interval_ms(config[CONF_HEAT_REFRESH_INTERVAL].total_milliseconds))
    cg.add(var.set_blitter_kind(config[CONF_BLITTER]))
    wdt = CORE.config.get("esp32", {}).get(CONF_WATCHDOG_TIMEOUT)
    if wdt is not None:
        cg.add(var.set_watchdog_ms(int(wdt.total_milliseconds)))
    cg.add(var.set_pulse_mode(config[CONF_PULSE_SPRITES]))
    cg.add(var.set_internal_ram_floor(config[CONF_INTERNAL_RAM_FLOOR]))
    cg.add(var.set_heap_probe(config[CONF_HEAP_PROBE]))
    if config[CONF_UI_STORAGE] != "psram":
        cg.add(var.set_ui_storage_psram(False))
    if not config[CONF_WORKER]:
        cg.add(var.set_worker_enabled(False))
    presenter_task = config[CONF_PRESENTER_TASK]
    if presenter_task and config[CONF_PRESENT]:
        # The presenter task's bus lock covers LVGL's flushes only (D-082): with any other writer
        # to the display on the main loop, the frame player runs there too.
        writers = gen.display_writers_outside_lvgl(CORE.config, str(config[CONF_DISPLAY_ID]))
        if writers:
            _LOGGER.warning(
                "hearthmap: presenter_task off: %s draws to the display outside LVGL's flush, so "
                "pulse frames are pushed from loop() instead (D-082)",
                "; ".join(writers),
            )
            presenter_task = False
    if not presenter_task:
        cg.add(var.set_presenter_task_enabled(False))
    cg.add(var.set_sprite_memory_share(config[CONF_SPRITE_MEMORY_SHARE]))
    theme, theme_entity = gen.theme_settings(config[CONF_THEME], config.get(CONF_THEME_ENTITY))
    cg.add(var.set_theme_mode(THEME_MODES[theme]))
    if theme_entity is not None:
        # A string literal: the API keeps the pointer it subscribes with.
        cg.add(var.set_theme_entity(theme_entity))
    if config[CONF_FEEDBACK]:
        # D-086: the feedback button's two entities, through ESPHome's own event and text_sensor
        # codegen (2026.11.0: new_event() registers it with the API, USE_EVENT and
        # USE_TEXT_SENSOR follow from the registration); the event's types are the pot pins' ids.
        types = gen.feedback_event_types(_load_document(Path(config[CONF_CONFIG])))
        feedback_event = await event.new_event(config[CONF_FEEDBACK_EVENT], event_types=types)
        feedback_detail = await text_sensor.new_text_sensor(config[CONF_FEEDBACK_DETAIL])
        cg.add(var.set_feedback(feedback_event, feedback_detail))
        cg.add_define("HEARTHMAP_FEEDBACK")
    if config[CONF_DIAGNOSTICS]:
        cg.add_define("HEARTHMAP_DIAGNOSTICS")
        if CORE.using_toolchain_esp_idf:
            _diagnostics_sdkconfig()
    if config[CONF_PRESENT]:
        cg.add(var.set_present_display(await cg.get_variable(config[CONF_DISPLAY_ID])))
    if CONF_TOUCHSCREEN_ID in config:
        cg.add(var.set_touchscreen(await cg.get_variable(config[CONF_TOUCHSCREEN_ID])))
    # Subscribing to HA states from C++ needs the API's state-subscription code compiled in.
    cg.add_define("USE_API_HOMEASSISTANT_STATES")
    if config[CONF_HISTORY_SEED]:
        # The history seed sends recorder.get_statistics from C++ and reads its reply
        # (history_seed.h). These are the defines ESPHome 2026.11.0's api component sets for a
        # YAML homeassistant.action with capture_response (api/__init__.py): actions at all,
        # call ids with a reply callback, and the reply's JSON (wants_response,
        # response_template, response_data). The json component comes in through AUTO_LOAD.
        cg.add_define("USE_API_HOMEASSISTANT_SERVICES")
        cg.add_define("USE_API_HOMEASSISTANT_ACTION_RESPONSES")
        cg.add_define("USE_API_HOMEASSISTANT_ACTION_RESPONSES_JSON")
        cg.add_define("HEARTHMAP_HISTORY_SEED")

    _write_build_tree(config)
    if CORE.is_esp32 and "psram" in CORE.config:
        CORE.add_job(_psram_malloc)
    pool = config[CONF_HOSTED_PACKET_POOL]
    if pool and CORE.using_toolchain_esp_idf and gen.hosted_sdio(CORE.config):
        _hosted_mempool()

    if CORE.using_toolchain_esp_idf:
        from esphome.components.esp32 import add_src_cmake

        # Core is built with -ffp-contract=off on the host so float results match bit for bit;
        # give its copy in the firmware the same flag.
        add_src_cmake(
            'file(GLOB_RECURSE hearthmap_lib_sources "${CMAKE_CURRENT_SOURCE_DIR}/'
            + gen.LIB_DIR
            + '/*.cpp")\n'
            'set_source_files_properties(${hearthmap_lib_sources} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")'
        )
