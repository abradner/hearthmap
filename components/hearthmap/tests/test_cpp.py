"""C++ checks run from pytest: the device glue's pure parts, and generated tables against core.

Each test writes a small C++ program, compiles it with the host compiler under core's warning
flags, and runs it. The generated-config test links core's real validate(), so it proves the
generator's output (defaults, present bits, bindings) is a Config core accepts, and that a
schema-valid but semantically broken config is refused at load time, which is what the firmware
does at boot.
"""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

import pytest

COMPONENT = Path(__file__).resolve().parents[1]
REPO = COMPONENT.parents[1]
CORE_SRC = REPO / "core" / "src"
FLAGS = ["-std=c++17", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fno-exceptions", "-fno-rtti",
         "-ffp-contract=off"]


def _cxx() -> str:
    cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        pytest.fail("no C++ compiler found (set CXX)")
    return cxx


def _core_sources() -> list[str]:
    srcs = sorted(str(p) for p in CORE_SRC.glob("*.cpp")) if CORE_SRC.is_dir() else []
    if not srcs:
        if os.environ.get("HEARTHMAP_REQUIRE_CORE") == "1":
            pytest.fail("core/src has no implementation, and HEARTHMAP_REQUIRE_CORE=1")
        pytest.skip("core/src not present on this branch yet")
    return srcs


def _build_and_run(tmp_path: Path, sources: list[str], includes: list[Path]) -> str:
    exe = tmp_path / "t"
    cmd = [_cxx(), *FLAGS, *(f"-I{i}" for i in includes), *sources, "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-4000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0, run.stdout[-4000:] + run.stderr[-4000:]
    return run.stdout


GLUE_TEST = r"""
#include <clocale>
#include <cmath>
#include <cstdio>
#include "readings_ingest.h"
using namespace hearthmap;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static void value(const char* s, double v) {
  Reading r = hearthmap_device::parse_state(s, 100);
  if (r.state != ReadingState::Value || r.value != v || r.last_updated != 100) {
    std::printf("FAIL value '%s'\n", s); ++failures;
  }
}
static void state(const char* s, ReadingState want) {
  Reading r = hearthmap_device::parse_state(s, 100);
  if (r.state != want) { std::printf("FAIL state '%s'\n", s); ++failures; }
}

int main() {
  value("21.5", 21.5); value(" 7 ", 7.0); value("-0.5e2", -50.0); value("+3", 3.0);
  value("0", 0.0); value(".5", 0.5); value("5.", 5.0);
  state("unavailable", ReadingState::Unavailable);
  state("unknown", ReadingState::Unknown);
  for (const char* bad : {"", " ", "nan", "NaN", "inf", "-inf", "1e999", "21.5 C", "0x10", "1e",
                          ".", "-", "1,5", "Unavailable", "on"}) {
    state(bad, ReadingState::Unknown);
  }

  Readings rs;
  hearthmap_device::apply_unit(rs, "sensor.a", "\xC2\xB0" "C");
  CHECK(rs.find("sensor.a")->state == ReadingState::Unknown);
  CHECK(rs.find("sensor.a")->last_updated == 0);
  hearthmap_device::apply_state(rs, "sensor.a", "20.0", 50);
  CHECK(rs.find("sensor.a")->value == 20.0);
  CHECK(rs.find("sensor.a")->unit == "\xC2\xB0" "C");  // unit survives a state update
  hearthmap_device::apply_state(rs, "sensor.b", "unavailable", 50);
  CHECK(rs.find("sensor.b")->state == ReadingState::Unavailable);

  // R8: re-stamp Value readings only, and only while connected.
  CHECK(hearthmap_device::restamp(rs, false, 999) == 0);
  CHECK(rs.find("sensor.a")->last_updated == 50);
  CHECK(hearthmap_device::restamp(rs, true, 999) == 1);
  CHECK(rs.find("sensor.a")->last_updated == 999);
  CHECK(rs.find("sensor.b")->last_updated == 50);
  // Locale independence: a comma-decimal locale must not change how "21.5" parses.
  const char* comma_locales[] = {"de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8", "fr_FR.utf8", "de_DE"};
  const char* used = nullptr;
  for (const char* l : comma_locales) {
    if (std::setlocale(LC_NUMERIC, l) != nullptr) { used = l; break; }
  }
  if (used != nullptr) {
    value("21.5", 21.5); value("-0.25e1", -2.5);
    std::setlocale(LC_NUMERIC, "C");
    std::printf("comma locale checked: %s\n", used);
  } else {
    std::printf("no comma locale installed\n");
  }
  std::printf("glue checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_readings_ingest(tmp_path):
    (tmp_path / "glue_test.cpp").write_text(GLUE_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "glue_test.cpp"), str(COMPONENT / "readings_ingest.cpp")],
        [COMPONENT, REPO / "core" / "include"],
    )
    assert "0 failures" in out


PERF_TEST = r"""
#include <cstdio>
#include <cstring>
#include "perf_stats.h"
using hearthmap_device::PerfStats;
using hearthmap_device::PerfWindow;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
  PerfStats p(5000);
  CHECK(!p.due(1000));            // the first call starts the window
  CHECK(!p.due(5999));
  CHECK(p.due(6000));

  // Loop gaps, across a micros() wrap.
  p.loop_start(0xFFFFFF00u);
  p.loop_start(0x00000100u);      // 512 us later
  p.loop_start(0x00001100u);      // 4096 us later
  p.own_work(300, 1700);
  p.own_work(100, 0);

  // A refresh that flushed nothing does not count; one that flushed does.
  p.refresh_start(10000);
  p.refresh_ready(12000, 12);
  p.invalidated(100 * 50);
  p.refresh_start(20000);
  p.flush_start(21000);
  p.flush_finish(23000, 4000);
  p.flush_start(24000);
  p.flush_finish(25000, 1000);
  p.refresh_ready(70000, 70);
  // A REFR_READY without a start (registered mid-refresh) is ignored.
  p.refresh_ready(90000, 90);

  // Touch: read -> press latency, then click -> applied -> drawn.
  p.touch_read(100);              // a contact LVGL never saw pressed...
  p.touch_read(130);              // ...replaced by the next contact: timed from this one
  p.lvgl_pressed(180);
  p.lvgl_clicked(200);
  p.refresh_start(205000);        // a refresh before the click was applied: not its ack
  p.flush_start(205000); p.flush_finish(206000, 10);
  p.refresh_ready(207000, 207);
  p.events_applied(260, true);
  p.refresh_start(300000);
  p.flush_start(300000); p.flush_finish(301000, 10);
  p.refresh_ready(350000, 350);   // drawn 150 ms after the click

  PerfWindow w = p.take(6000);
  CHECK(w.window_ms == 5000);
  CHECK(w.loops == 3);
  CHECK(w.loop_gap_max == 4096);
  CHECK(w.own_view == 400 && w.own_heat == 1700 && w.own_max == 2000);
  CHECK(w.refreshes == 3);
  CHECK(w.refresh_max == 50000);
  CHECK(w.refresh_total == 50000 + 2000 + 50000);
  CHECK(w.flushes == 4 && w.flush_total == 2000 + 1000 + 1000 + 1000);
  CHECK(w.flushed_px == 5020);
  CHECK(w.invalidated_px == 5000);
  CHECK(w.touch_reads == 2 && w.presses == 1 && w.clicks == 1);
  CHECK(w.read_to_press_max_ms == 50);
  CHECK(w.acks == 1 && w.click_to_ack_max_ms == 150);

  // The next window starts empty; a click never applied is never acked; one drawn too late is
  // dropped rather than reported as a latency.
  CHECK(!p.due(10999));
  CHECK(p.due(11000));
  p.lvgl_clicked(7000);
  p.refresh_start(7100000); p.flush_start(7100000); p.flush_finish(7101000, 1);
  p.refresh_ready(7102000, 7102);
  p.lvgl_clicked(7500);           // a click that changed nothing on screen: not timed
  p.events_applied(7501, false);
  p.refresh_start(7600000); p.flush_start(7600000); p.flush_finish(7601000, 1);
  p.refresh_ready(7602000, 7602);
  p.lvgl_clicked(8000);
  p.events_applied(8001, true);
  p.refresh_start(11500000); p.flush_start(11500000); p.flush_finish(11501000, 1);
  p.refresh_ready(11502000, 11502);  // 3502 ms after the click: beyond kAckTimeoutMs
  w = p.take(11600);
  CHECK(w.loops == 0 && w.refreshes == 3);
  CHECK(w.acks == 0 && w.click_to_ack_max_ms == 0);

  // The longest refresh by cause: a tap's update, a heat repaint, else animation.
  p.take(12000);
  p.cause_tap();
  p.refresh_start(12000000); p.flush_start(12000000); p.flush_finish(12001000, 1);
  p.refresh_ready(12090000, 12090);  // 90 ms: a tap
  p.cause_heat();
  p.refresh_start(12100000); p.flush_start(12100000); p.flush_finish(12101000, 1);
  p.refresh_ready(12140000, 12140);  // 40 ms: heat
  p.refresh_start(12200000); p.flush_start(12200000); p.flush_finish(12201000, 1);
  p.refresh_ready(12210000, 12210);  // 10 ms: neither
  w = p.take(12300);
  CHECK(w.refresh_max_tap == 90000 && w.refresh_max_heat == 40000 && w.refresh_max_anim == 10000);

  // The log line: rates per second and the share of the window spent refreshing.
  PerfWindow f;
  f.window_ms = 5000;
  f.loops = 50;
  f.loop_gap_max = 412000;
  f.refreshes = 12;
  f.refresh_total = 2500000;  // 2.5 s of 5 s: 50 %
  f.refresh_max = 402000;
  f.flushed_px = 5000000;     // 1000 kpx/s
  f.sprite_frames = 1550;     // 310 a second
  f.sprite_divisor = 2;
  f.sprite_not_ready = 3;
  f.presented = 1500;
  f.present_fallbacks = 50;
  f.present_block = "covered";
  f.internal_free_kib = 180;
  f.internal_min_kib = 150;
  f.dma_largest_kib = 31;
  f.dma_largest_probed = true;
  f.bulk_kib = 9000;
  f.bulk_refused = 2;
  f.sprites_paused = true;
  f.heap_probe_max_us = 1840;
  f.psram_free_kib = 9216;
  f.psram_min_kib = 8800;
  char line[640];
  const std::size_t n = PerfStats::format(f, line, sizeof(line));
  std::printf("%s\n", line);
  CHECK(n == std::strlen(line));
  CHECK(std::strstr(line, "loop 10/s, gap max 412 ms") != nullptr);
  CHECK(std::strstr(line, "12 refr, 2500 ms (50%), max 402 ms") != nullptr);
  CHECK(std::strstr(line, "1000 kpx/s flushed") != nullptr);
  CHECK(std::strstr(line, "sprites 310 frames/s (rate /2), 0 dropped, 3 not ready, 0 canary") != nullptr);
  CHECK(std::strstr(line, "present 1500 / fallback 50 (covered)") != nullptr);
  CHECK(n < 512);  // ESPHome's logger buffer: one line at the schema's sizes
  {
    // The 4/3 step (36 ring frames a cycle): the rate field says /1.33, not a whole divisor.
    PerfWindow g = f;
    g.sprite_divisor = 1;
    g.sprite_rate3 = 4;
    char l2[640];
    PerfStats::format(g, l2, sizeof(l2));
    CHECK(std::strstr(l2, "frames/s (rate /1.33),") != nullptr);
    g.sprite_divisor = 2;
    g.sprite_rate3 = 6;
    PerfStats::format(g, l2, sizeof(l2));
    CHECK(std::strstr(l2, "frames/s (rate /2),") != nullptr);
  }
  const std::size_t m = PerfStats::format_memory(f, line, sizeof(line));
  std::printf("%s\n", line);
  CHECK(m == std::strlen(line));
  CHECK(std::strstr(line, "perf mem: internal 180 KiB (lowest 150 KiB), largest DMA block 31 KiB "
                          "| ui in psram 9000 KiB, refused 2 | sprite builds paused "
                          "| heap probe max 1840 us") != nullptr);
  // PSRAM free now and its lowest since boot (counters): what a larger sprite budget would use.
  CHECK(std::strstr(line, "| heap probe max 1840 us | psram free 9216 KiB (lowest 8800 KiB)") != nullptr);
  CHECK(m < 512);
  // Counters only: the line says the block was not probed, never a 0.
  f.dma_largest_probed = false;
  f.heap_probe_max_us = 4;
  PerfStats::format_memory(f, line, sizeof(line));
  std::printf("%s\n", line);
  CHECK(std::strstr(line, "largest DMA block not probed |") != nullptr);
  CHECK(std::strstr(line, "heap probe max 4 us") != nullptr);
  char tiny[8];
  {
    hearthmap_device::PerfWork k;
    k.window_ms = 5000;
    k.worker = "core 1";
    k.worker_busy_us = 812000;
    k.worker_jobs = 40;
    k.worker_cancelled = 2;
    k.worker_stack_free = 5120;
    k.sets_built = 12;
    k.sets_kept = 60;
    k.sets_discarded = 1;
    k.sets_starved = 2;
    k.log_us = 950;
    PerfStats::format_work(k, line, sizeof(line));
    std::printf("%s\n", line);
    CHECK(std::strstr(line, "perf work: worker core 1, busy 812 ms (16%), 40 jobs, 2 cancelled, "
                            "stack free 5120 B | sprite sets 12 built, 60 kept, 1 discarded, 2 starved | perf log 950 us") != nullptr);
    CHECK(PerfStats::format_work(k, tiny, sizeof(tiny)) == 7 && tiny[7] == '\0');
  }
  {
    // The present line: every push timed, rotate and draw apart, the checks, and what the
    // main loop spent that no line accounts for.
    hearthmap_device::PerfPresent pr;
    pr.window_ms = 5000;
    pr.by = "main";
    pr.pushes = 2736;
    pr.px = 11204000;
    pr.rotate_us = 257000;
    pr.draw_us = 208400;
    pr.max_us = 912;
    pr.checks = 2740;
    pr.check_us = 3900000;
    pr.frames_us = 4400000;
    pr.unaccounted_us = 120500;
    const std::size_t q = PerfStats::format_present(pr, line, sizeof(line));
    std::printf("%s\n", line);
    CHECK(q == std::strlen(line));
    CHECK(std::strstr(line, "perf present: by main, 2736 pushes, 465 ms, mean 170 us, max 912 us, "
                            "11204 kpx, rotate 257 ms, draw 208 ms | checks 2740, 3900 ms "
                            "| frames on main 4400 ms | unaccounted 120 ms") != nullptr);
    CHECK(q < 400);
    CHECK(std::strstr(line, "player") == nullptr);  // no player: nothing appended
    // With the frame player (D-082): its counters appended, the line still inside the logger.
    pr.player = true;
    pr.player_ticks = 625;
    pr.player_frames = 2900;
    pr.player_skipped = 12;
    pr.player_refused = 0;
    pr.player_restarts = 1;
    pr.admitted = 40;
    pr.batches = 9;
    pr.task_stack_free = 5120;
    pr.frozen = 450;
    pr.by = "presenter core 1";
    const std::size_t q2 = PerfStats::format_present(pr, line, sizeof(line));
    std::printf("%s\n", line);
    CHECK(q2 == std::strlen(line));
    CHECK(std::strstr(line, "perf present: by presenter core 1, 2736 pushes") != nullptr);
    CHECK(std::strstr(line, "| unaccounted 120 ms | player 625 ticks, 2900 frames, 12 skipped, "
                            "0 refused, 1 restarts | admitted 40, batches 9, stack free 5120 B "
                            "| frozen 450") != nullptr);
    CHECK(q2 < 470);
    char mid[200];
    CHECK(PerfStats::format_present(pr, mid, sizeof(mid)) == sizeof(mid) - 1);  // truncated, terminated
    pr.player = false;
    pr.by = "main";
    pr.pushes = 0;  // no division by zero
    PerfStats::format_present(pr, line, sizeof(line));
    CHECK(std::strstr(line, "0 pushes, 465 ms, mean 0 us") != nullptr);
    CHECK(PerfStats::format_present(pr, tiny, sizeof(tiny)) == 7 && tiny[7] == '\0');

    // Unaccounted: the window less everything the lines account for on the main loop.
    PerfWindow u;
    u.window_ms = 5000;
    u.own_view = 48000;
    u.own_heat = 22000;
    u.refresh_total = 300000;
    u.sprite_frame_us = 28000;
    CHECK(PerfStats::unaccounted_us(u, 4400000, 2000) ==
          5000000u - 48000u - 22000u - 300000u - 28000u - 4400000u - 2000u);
    CHECK(PerfStats::unaccounted_us(u, 6000000, 0) == 0);  // never negative
    u.window_ms = 0;
    CHECK(PerfStats::unaccounted_us(u, 0, 0) == 0);
  }
  CHECK(PerfStats::format(f, tiny, sizeof(tiny)) == 7 && tiny[7] == '\0');
  CHECK(PerfStats::format_memory(f, tiny, sizeof(tiny)) == 7 && tiny[7] == '\0');
  std::printf("perf checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_perf_stats(tmp_path):
    (tmp_path / "perf_test.cpp").write_text(PERF_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "perf_test.cpp"), str(COMPONENT / "perf_stats.cpp")],
        [COMPONENT],
    )
    assert "0 failures" in out


LOAD_TEST = r"""
#include <cstdio>
#include "hearthmap_gen/generated_config.h"
using namespace hearthmap;
int main() {
  ConfigLoadResult r = hearthmap_gen::GeneratedConfigSource{}.load();
  for (const ConfigIssue& i : r.issues)
    std::printf("%s %s: %s\n", i.severity == IssueSeverity::Error ? "ERROR" : "warning",
                i.path.c_str(), i.message.c_str());
  if (!r.config) { std::printf("REFUSED\n"); return 0; }
  const Config& c = *r.config;
  std::printf("LOADED rooms=%zu pins=%zu map=%d,%d,%d,%d hud=%d present_air=%u entities=%zu\n",
              c.rooms.size(), c.pins.size(), c.canvas.map_area.x, c.canvas.map_area.y,
              c.canvas.map_area.width, c.canvas.map_area.height, c.hud.max_items,
              unsigned(c.layer(Layer::Air).present), hearthmap_gen::kSubscribedEntityCount);
  std::printf("air.warn_above=%g air.scale_min=%g\n", *c.layer(Layer::Air).band.warn_above,
              c.layer(Layer::Air).band.scale_min);
  return 0;
}
"""


def _load(gen, schema, doc, tmp_path) -> str:
    core = _core_sources()
    tmp_path.mkdir(parents=True, exist_ok=True)
    out = gen.emit_config_source(doc, schema, "test.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "load_test.cpp").write_text(LOAD_TEST)
    return _build_and_run(
        tmp_path,
        [str(tmp_path / "load_test.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"), *core],
        [tmp_path, REPO / "core" / "include"],
    )


def test_generated_example_is_accepted_by_core(gen, schema, example, tmp_path):
    out = _load(gen, schema, example, tmp_path)
    assert "LOADED rooms=7 pins=18 map=40,76,864,720 hud=4 present_air=8 entities=33" in out, out
    # The written field took effect; the unwritten one came from core's default_band() (R9: 350).
    assert "air.warn_above=1000 air.scale_min=350" in out, out
    assert "ERROR" not in out


def test_schema_valid_but_semantically_broken_config_is_refused(gen, schema, example, tmp_path):
    example["rooms"][1]["id"] = example["rooms"][0]["id"]  # duplicate room id: validate() only
    assert gen.check_schema(schema, example) == []  # the schema cannot see it
    out = _load(gen, schema, example, tmp_path)
    assert "REFUSED" in out, out
    assert "ERROR /rooms/1" in out, out


def test_fahrenheit_with_defaulted_band_is_refused_by_core(gen, schema, minimal, tmp_path):
    # Present bits are what lets validate() see this: if the generator marked defaulted fields
    # present, core would take the Celsius defaults as Fahrenheit. The one written value keeps
    # the band ordered either way, so only the Fahrenheit rule can refuse it.
    minimal["layers"] = {"temperature": {"comfort_min": 20}}
    celsius = _load(gen, schema, minimal, tmp_path / "c")
    assert "LOADED" in celsius, celsius  # positive control: the same band is fine in Celsius
    minimal["temperature_unit"] = "F"
    out = _load(gen, schema, minimal, tmp_path / "f")
    assert "REFUSED" in out, out
    assert "ERROR /layers/temperature:" in out, out


ROTATION_DRIVER = r"""
#include <cstdio>
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Stage = hearthmap_device::PanelPipeline::Stage;
static void print(const char* tag, const Config& c) {
  std::printf("%s rotation=%d pin=%.17g,%.17g vertex1=%.17g,%.17g\n", tag, c.canvas.map_rotation,
              c.pins[0].position.x, c.pins[0].position.y, c.rooms[0].polygon[1].x,
              c.rooms[0].polygon[1].y);
}
int main() {
  hearthmap_gen::GeneratedConfigSource source;
  ConfigLoadResult r = source.load();
  if (!r.config) { std::printf("REFUSED\n"); return 1; }
  print("LOAD", *r.config);
  hearthmap_device::PanelPipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&](Config& c, std::size_t k) { source.build_step(c, k); };
  hearthmap_device::PanelPipeline p(builder, Palette{});
  while (p.stage() != Stage::Ready && p.stage() != Stage::Refused) p.boot_step(4);
  if (p.stage() != Stage::Ready) { std::printf("PIPELINE REFUSED\n"); return 1; }
  print("PIPELINE", p.config());
  return 0;
}
"""


@pytest.mark.parametrize("rotation, pin, vertex", [
    (0, "0.25,0.125", "1,0"),
    (90, "0.875,0.25", "1,1"),
    (180, "0.75,0.875", "0,1"),
    (270, "0.125,0.75", "0,0"),
])
def test_both_device_paths_hand_over_the_turned_config(gen, schema, minimal, tmp_path, rotation, pin,
                                                       vertex):
    """The generated load() and the stepped boot (PanelPipeline, which validates with
    ConfigValidator and never calls load()) both end with the rooms and pins in the panel's
    frame and map_rotation 0 (config.h, apply_map_rotation; D-080)."""
    core = _core_sources()
    minimal["canvas"]["map_rotation"] = rotation
    minimal["rooms"][0]["polygon"] = [[0, 0], [1, 0], [1, 1], [0, 1]]
    minimal["pins"] = [{"id": "t", "kind": "temperature", "name": "T", "position": [0.25, 0.125],
                        "room": "room", "entities": {"temperature": "sensor.example_t"}}]
    assert gen.check_schema(schema, minimal) == []
    out = gen.emit_config_source(minimal, schema, "rot.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "driver.cpp").write_text(ROTATION_DRIVER)
    sources = [str(tmp_path / "driver.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
               str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"),
               str(REPO / "ui_lvgl/src/worker.cpp"), str(REPO / "ui_lvgl/src/memory.cpp"), *core]
    stdout = _build_and_run(tmp_path, sources,
                            [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"])
    for tag in ("LOAD", "PIPELINE"):
        assert f"{tag} rotation=0 pin={pin} vertex1={vertex}" in stdout, stdout


# ---------------------------------------------------------------------------------------------
# The boot and frame pipeline at the schema's maximums (docs/decisions.md D-038).
#
# The first hardware run boot-looped: building the heat image's per-pixel room map called
# point_in_polygon() for every pixel and room, in software double precision on the ESP32-P4,
# inside setup(), for 7+ seconds, until the task watchdog fired. This test drives the same
# PanelPipeline the device does, on fictional configs at the schema's limits (64 rooms of 64
# vertices, 256 pins, a 256 x 256 grid, a 1280 x 800 map), and fails when any single step, the
# unit of work the device runs between yields, is slower than a host budget. The budget is set so
# that, scaled by the device's slowdown on this kind of code (README.md, "Cost"), a step stays
# well under the device's slice; the old per-pixel construction misses it by orders of magnitude.
# ---------------------------------------------------------------------------------------------


def _comb(x0: float, x1: float, teeth: int) -> list[list[float]]:
    """A comb inside [x0, x1]: a bar along the bottom and `teeth` teeth reaching up. 16 teeth is
    64 vertices (the schema's maximum), and every row through the teeth crosses 32 edges."""
    w = (x1 - x0) / (2 * teeth - 1)
    pts = [[x0, 1.0]]
    for t in range(teeth):
        left = x0 + 2 * t * w
        pts += [[left, 0.02], [left + w, 0.02]]
        if t + 1 < teeth:
            pts += [[left + w, 0.9], [left + 2 * w, 0.9]]
    pts.append([x1, 1.0])
    return [[round(x, 12), y] for x, y in pts]


def _max_config(one_big_room: bool) -> dict:
    rooms = []
    if one_big_room:  # every pin in one room: the heat field's worst case (256 samples per cell)
        rooms.append({"id": "hall", "name": "Hall", "polygon": [[0, 0], [1, 0], [1, 1], [0, 1]]})
    while len(rooms) < 64:
        i = len(rooms)
        rooms.append({"id": f"room_{i}", "name": f"Room {i}", "polygon": _comb(i / 64, (i + 1) / 64, 16)})
    pins = []
    for k in range(256):
        if one_big_room:
            room, x, y = "hall", (k % 16 + 0.5) / 16, (k // 16 + 0.5) / 16
        else:
            r = k // 4
            room, x, y = f"room_{r}", (r + (k % 4 + 0.5) / 4) / 64, 0.97
        pins.append({"id": f"pin_{k}", "kind": "temperature", "name": f"Sensor {k}",
                     "position": [x, y], "room": room,
                     "entities": {"temperature": f"sensor.example_max_{k}"}})
    return {
        "version": 1,
        "canvas": {"width": 1280, "height": 800, "orientation": "landscape",
                   "map_area": {"x": 0, "y": 0, "width": 1280, "height": 800}},
        "rooms": rooms, "pins": pins,
        "heat": {"grid_cols": 256, "grid_rows": 256, "idw_power": 3},
        "hud": {"max_items": 20},
    }


PIPELINE_DRIVER = r"""
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Stage = hearthmap_device::PanelPipeline::Stage;
// This thread's CPU time in ms: the driver is single-threaded and synchronous, so a step's CPU
// time is its work, and a runner pausing the process between instructions does not inflate it
// the way wall time does.
struct Clock {
  using time_point = double;
  static double now() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return double(ts.tv_sec) * 1e3 + double(ts.tv_nsec) / 1e6;
  }
};
static double ms(double a, double b) { return b - a; }
int main() {
  hearthmap_gen::GeneratedConfigSource source;
  hearthmap_device::PanelPipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&](Config& c, std::size_t k) { source.build_step(c, k); };
  // Boot three times and keep, per stage, the fastest run's total and worst step: timing on a
  // shared machine is noisy, and the work per step is the same every run.
  std::map<std::string, double> total, worst;
  std::map<std::string, int> steps;
  int all_steps = 0;
  std::unique_ptr<hearthmap_device::PanelPipeline> keep;
  for (int run = 0; run < 3; ++run) {
    auto p = std::make_unique<hearthmap_device::PanelPipeline>(builder, Palette{});
    std::map<std::string, double> t, w;
    std::map<std::string, int> n;
    int count = 0;
    while (p->stage() != Stage::Ready && p->stage() != Stage::Refused) {
      const std::string name = hearthmap_device::PanelPipeline::stage_name(p->stage());
      auto a = Clock::now();
      p->boot_step(4);  // the device's kBootRowsPerStep
      const double d = ms(a, Clock::now());
      t[name] += d;
      if (d > w[name]) w[name] = d;
      ++n[name];
      ++count;
    }
    if (p->stage() != Stage::Ready) {
      for (const auto& i : p->issues()) std::printf("ISSUE %s: %s\n", i.path.c_str(), i.message.c_str());
      std::printf("REFUSED\n");
      return 1;
    }
    for (const auto& kv : t) {
      if (run == 0 || kv.second < total[kv.first]) total[kv.first] = kv.second;
      if (run == 0 || w[kv.first] < worst[kv.first]) worst[kv.first] = w[kv.first];
    }
    steps = n;
    all_steps = count;
    keep = std::move(p);
  }
  hearthmap_device::PanelPipeline& p = *keep;
  std::printf("BOOT steps=%d\n", all_steps);
  for (const auto& kv : total) {
    std::printf("STAGE_%s steps=%d total_ms=%.4f worst_step_ms=%.4f\n", kv.first.c_str(), steps[kv.first],
                kv.second, worst[kv.first]);
  }
  std::vector<Rgb565> a(p.rasterizer().pixel_count()), b(p.rasterizer().pixel_count());
  p.set_heat_buffers(a.data(), b.data());
  Readings readings;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 18.0 + double(i % 9); r.last_updated = 1000;
    readings.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  // Frame worst step: each frame does the same kinds of step, so keep the smallest of the three
  // frames' worst steps (a shared runner's noise hits one frame, not every one).
  double fworst = 1e9, ftotal = 0; int fsteps = 0, published = 0;
  bool front_untouched = true;
  p.set_heat_refresh_interval_ms(0);  // every frame's changed readings rebuild: worst case
  for (int frame = 0; frame < 3; ++frame) {
    const Rgb565* shown = p.front();
    const std::vector<Rgb565> before(shown, shown + p.rasterizer().pixel_count());
    double this_worst = 0;
    const std::uint32_t mono = 1000U * std::uint32_t(frame + 1);
    auto t0 = Clock::now();
    p.update(readings, 1000, initial_ui_state(p.config()), mono);
    double d = ms(t0, Clock::now()); if (d > this_worst) this_worst = d; ++fsteps;
    ftotal += d;
    if (p.front() != shown) front_untouched = false;
    bool done = false;
    while (!done) {
      auto t = Clock::now();
      done = p.heat_step(1, mono);  // the device's kFieldRowsPerStep
      double e = ms(t, Clock::now()); if (e > this_worst) this_worst = e; ++fsteps;
      ftotal += e;  // only the pipeline calls are timed
      // The image on screen must not change until the rebuild publishes (Codex P1, D-038): the
      // front pointer stays put and its pixels unchanged. Checked outside the timed intervals.
      if (!done && (p.front() != shown || !std::equal(before.begin(), before.end(), shown))) {
        front_untouched = false;
      }
    }
    if (this_worst < fworst) fworst = this_worst;
    published += p.take_published() ? 1 : 0;
    readings.by_entity.begin()->second.value += 1.0;  // force a field change, so a redraw
  }
  std::printf("FRAME steps=%d total_ms=%.2f worst_step_ms=%.3f published=%d front_untouched=%d\n", fsteps,
              ftotal, fworst, published, int(front_untouched));
  return 0;
}
"""


def _pipeline(gen, schema, doc, tmp_path) -> dict:
    core = _core_sources()
    assert gen.check_schema(schema, doc) == [], gen.check_schema(schema, doc)[:3]
    out = gen.emit_config_source(doc, schema, "max.json")
    (tmp_path / "hearthmap_gen").mkdir(parents=True)
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "driver.cpp").write_text(PIPELINE_DRIVER)
    sources = [str(tmp_path / "driver.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
               str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"), str(REPO / "ui_lvgl/src/worker.cpp"),
         str(REPO / "ui_lvgl/src/memory.cpp"), *core]
    exe = tmp_path / "pipeline"
    cmd = [_cxx(), *FLAGS, "-O2", f"-I{tmp_path}", f"-I{COMPONENT}", f"-I{REPO / 'core/include'}",
           f"-I{REPO / 'ui_lvgl/include'}", *sources, "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-4000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    assert run.returncode == 0, run.stdout[-3000:] + run.stderr[-2000:]
    print(run.stdout)
    result = {}
    for line in run.stdout.splitlines():
        head, *fields = line.split()
        result[head] = dict(f.split("=", 1) for f in fields)
    return result


def _panel_like_config() -> dict:
    """A fictional house shaped like the first panel install that boot-looped: 18 rooms (mostly
    rectangles, a few L-shapes), 4 of them outdoor, 22 pins, a 131 x 105 grid, power 3, and a
    920 x 736 map."""
    rooms = []
    for i in range(18):
        cx, cy = i % 6, i // 6
        x0, y0, x1, y1 = cx / 6, cy / 3, (cx + 1) / 6, (cy + 1) / 3
        if i % 5 == 2:  # an L-shape
            mx, my = (x0 + x1) / 2, (y0 + y1) / 2
            poly = [[x0, y0], [x1, y0], [x1, my], [mx, my], [mx, y1], [x0, y1]]
        else:
            poly = [[x0, y0], [x1, y0], [x1, y1], [x0, y1]]
        rooms.append({"id": f"room_{i}", "name": f"Room {i}",
                      "polygon": [[round(x, 6), round(y, 6)] for x, y in poly],
                      "outdoor": i >= 14})
    pins = []
    for k in range(22):
        r = k % 18
        cx, cy = r % 6, r // 6
        pins.append({"id": f"pin_{k}", "kind": "temperature", "name": f"Sensor {k}",
                     "position": [round((cx + 0.25 + 0.5 * (k // 18)) / 6, 6), round((cy + 0.25) / 3, 6)],
                     "room": f"room_{r}", "entities": {"temperature": f"sensor.example_house_{k}"}})
    return {
        "version": 1,
        "canvas": {"width": 1280, "height": 800, "orientation": "landscape",
                   "map_area": {"x": 0, "y": 64, "width": 920, "height": 736}},
        "rooms": rooms, "pins": pins,
        "heat": {"grid_cols": 131, "grid_rows": 105, "idw_power": 3},
    }


def _boot_steps(doc: dict, rows_per_step: int = 4) -> int:
    """Steps the pipeline must take: build 2 + rooms + pins, validate 3 + rooms + pins, prepare 5
    (four colour tables and the scanner), then mask and rasterizer rows `rows_per_step` at a
    time."""
    grid_rows = doc["heat"]["grid_rows"]
    height = doc["canvas"]["map_area"]["height"]
    ceil = lambda n: -(-n // rows_per_step)  # noqa: E731
    units = len(doc["rooms"]) + len(doc["pins"])
    return (2 + units) + (3 + units) + 5 + ceil(grid_rows) + ceil(grid_rows + height)


CASES = {
    "64-combs": lambda: _max_config(False),
    "one-room-256-pins": lambda: _max_config(True),
    "panel-sized": _panel_like_config,
}

# Device calibration, from the second hardware run (ESP32-P4 at 360 MHz, a config shaped like
# the "panel-sized" case): its mask stage took 50 ms there against 0.24 ms here, its raster
# stage 229 ms against 1.25 ms, a redraw frame about 825 ms against about 15 ms. So boot work
# (double-heavy) runs about 200x slower on the panel and frame work (float and integer) about
# 55x. A step should stay under ~50 ms there (ESPHome warns past 50 ms per loop call). The
# bounds use the mean step per stage, robust to one cold-cache outlier, with headroom (300x and
# 100x), plus a cap on any single step, loose enough for a shared CI runner, that catches gross
# regressions (the pre-fix per-pixel construction took 37 ms per step). Whole-config units
# (the pre-fix load step) are caught by the step count, which assumes one room or pin per step.
BOOT_SLOWDOWN = 300
FRAME_SLOWDOWN = 100
DEVICE_STEP_MS = 50.0
HOST_STEP_CAP_MS = 2.0


@pytest.mark.parametrize("case", list(CASES))
def test_every_pipeline_step_is_bounded_at_schema_maximums(gen, schema, tmp_path, case):
    doc = CASES[case]()
    r = _pipeline(gen, schema, doc, tmp_path)
    boot, frame = r["BOOT"], r["FRAME"]
    assert int(boot["steps"]) == _boot_steps(doc), boot  # the work really is chunked
    stages = {k: v for k, v in r.items() if k.startswith("STAGE_")}
    assert set(stages) == {f"STAGE_{n}" for n in ("build", "validate", "prepare", "mask", "raster")}
    for key, stage in stages.items():
        mean = float(stage["total_ms"]) / int(stage["steps"])
        assert mean * BOOT_SLOWDOWN < DEVICE_STEP_MS, (key, stage)
        assert float(stage["worst_step_ms"]) < HOST_STEP_CAP_MS, (key, stage)
    frame_mean = float(frame["total_ms"]) / int(frame["steps"])
    assert frame_mean * FRAME_SLOWDOWN < DEVICE_STEP_MS, frame
    assert float(frame["worst_step_ms"]) < HOST_STEP_CAP_MS, frame
    assert frame["published"] == "3", frame
    assert frame["front_untouched"] == "1", frame  # the shown image never half-written


# ---------------------------------------------------------------------------------------------
# When the heat image is rebuilt, and that taps never wait for it (docs/decisions.md D-047).
#
# On the panel one rebuild takes about a second. Rebuilding for every changed reading kept the
# pipeline permanently mid-rebuild with chatty sensors, and taps, applied only between frames,
# waited behind it. The view model is now rebuilt at once on every update(); the heat image is
# rebuilt at once for the first draw and a layer change, at most once per interval for changed
# readings, and never for unchanged ones.
# ---------------------------------------------------------------------------------------------

HEAT_POLICY_TEST = r"""
#include <cstdio>
#include <vector>
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// Runs heat work to idle at `mono`; returns how many swaps happened.
static int drain(Pipeline& p, std::uint32_t mono) {
  int guard = 0;
  while (!p.heat_step(1, mono) && ++guard < 1000000) {}
  return p.take_published() ? 1 : 0;
}

int main() {
  hearthmap_gen::GeneratedConfigSource source;
  Pipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&](Config& c, std::size_t k) { source.build_step(c, k); };
  Pipeline p(builder, Palette{});
  while (p.stage() != Pipeline::Stage::Ready && p.stage() != Pipeline::Stage::Refused) p.boot_step(4);
  if (p.stage() != Pipeline::Stage::Ready) { std::printf("REFUSED\n"); return 2; }
  std::vector<Rgb565> a(p.rasterizer().pixel_count()), b(p.rasterizer().pixel_count());
  p.set_heat_buffers(a.data(), b.data());
  p.set_heat_refresh_interval_ms(15000);

  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 20.0 + double(i % 5) * 0.4; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  // A temperature entity: changing it changes the temperature layer's samples.
  Reading* temp = nullptr;
  for (const Pin& pin : p.config().pins) {
    for (const EntityBinding& bnd : pin.entities) {
      if (bnd.role == Role::Temperature && feeds_layer(pin.kind, Role::Temperature) && temp == nullptr) {
        temp = &rs.by_entity.find(bnd.entity_id)->second;
      }
    }
  }
  if (temp == nullptr) { std::printf("NO TEMPERATURE PIN\n"); return 2; }
  UiState st = initial_ui_state(p.config());
  st.active_layer = Layer::Temperature;

  // The first image is drawn at once, whatever the interval; the map is dimmed until it lands.
  p.update(rs, 1000, st, 0);
  CHECK(p.heat_behind());
  CHECK(drain(p, 0) == 1);
  CHECK(!p.heat_behind());

  // Unchanged readings never rebuild, even long after the interval.
  p.update(rs, 1000, st, 20000);
  CHECK(drain(p, 20000) == 0);
  p.update(rs, 1000, st, 40000);
  CHECK(drain(p, 40000) == 0);
  CHECK(p.heat_rebuilds() == 1);

  // A changed reading after the interval rebuilds at once (the last start was at 0).
  temp->value += 1.0;
  p.update(rs, 1000, st, 40000);
  CHECK(drain(p, 40000) == 1);
  // Readings changing every frame within the interval: no further rebuild, though the view
  // model (pins, HUD, overlay) follows every one of them.
  int extra = 0;
  for (std::uint32_t t = 40500; t < 55000; t += 500) {
    temp->value += 0.25;
    p.update(rs, 1000, st, t);
    extra += drain(p, t);
  }
  CHECK(extra == 0);
  CHECK(p.heat_rebuilds() == 2);
  // The held-back change lands once the interval has passed, with no new reading (heat_step
  // alone), and exactly once.
  CHECK(drain(p, 55000) == 1);
  CHECK(drain(p, 56000) == 0);
  CHECK(p.heat_rebuilds() == 3);

  // Only the layer changed, well inside the interval: rebuilt at once, dimmed until it lands.
  std::vector<Layer> others;
  for (Layer l : p.view().tabs) if (l != Layer::Temperature) others.push_back(l);
  if (others.size() < 2) { std::printf("NEED THREE LAYERS\n"); return 2; }
  UiState st2 = st;
  st2.active_layer = others[0];
  p.update(rs, 1000, st2, 56500);
  CHECK(p.view().active_layer == others[0]);
  CHECK(p.heat_behind());
  CHECK(drain(p, 56500) == 1);
  CHECK(!p.heat_behind());

  // Back to a layer whose image is still kept (temperature, in the other buffer): shown at once
  // as a layer switch, with no rebuild (D-055).
  {
    const std::uint32_t n = p.heat_rebuilds();
    UiState back = st2;
    back.active_layer = Layer::Temperature;
    p.update(rs, 1000, back, 56900);
    CHECK(!p.heat_behind());
    CHECK(p.take_published());
    CHECK(p.published_switch());
    CHECK(drain(p, 56900) == 0);
    CHECK(p.heat_rebuilds() == n);
  }

  // A tap during a rebuild is in the very next view model, without waiting for the image.
  UiState st3 = st2;
  st3.active_layer = others[1];  // never drawn
  p.update(rs, 1000, st3, 57000);
  for (int k = 0; k < 3; ++k) CHECK(!p.heat_step(1, 57000));  // rebuild in flight
  UiState st4 = apply(p.config(), st3, UiEvent::tap_hud_item(p.config().pins[0].id));
  CHECK(st4.selected_pin.has_value());
  p.update(rs, 1000, st4, 57010);
  CHECK(p.view().overlay.has_value());
  CHECK(p.view().active_layer == others[1]);
  CHECK(p.heat_behind());               // still another layer's image: veiled
  CHECK(!p.heat_step(1, 57010));        // the rebuild is still going
  CHECK(!p.take_published());

  // A layer change during a rebuild restarts it for the new layer (others[0], whose buffer the
  // rebuild in flight took), and that is what lands.
  UiState st5 = st4;
  st5.active_layer = others[0];
  p.update(rs, 1000, st5, 57020);
  CHECK(p.heat_behind());
  CHECK(drain(p, 57020) == 1);
  CHECK(!p.published_switch());
  CHECK(!p.heat_behind());
  CHECK(p.view().active_layer == others[0]);

  // Tabbing away and straight back cancels the rebuild: the shown image is current again.
  const std::uint32_t before = p.heat_rebuilds();
  UiState st6 = st5;
  st6.active_layer = others[1];
  p.update(rs, 1000, st6, 57100);
  CHECK(!p.heat_step(1, 57100));
  p.update(rs, 1000, st5, 57110);
  CHECK(!p.heat_behind());
  CHECK(drain(p, 57110) == 0);
  CHECK(p.heat_rebuilds() == before + 1);

  std::printf("heat policy checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_heat_rebuild_policy_and_immediate_taps(gen, schema, example, tmp_path):
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(HEAT_POLICY_TEST)
    text = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
         str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"), str(REPO / "ui_lvgl/src/worker.cpp"),
         str(REPO / "ui_lvgl/src/memory.cpp"), *core],
        [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"],
    )
    assert "0 failures" in text, text


POOL_TEST = r"""
#include <cstdio>
#include <vector>
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static int last_steps = 0;  // heat_step() calls the last drain() took
static int drain(Pipeline& p, std::uint32_t mono) {
  int guard = 0;
  while (!p.heat_step(1, mono) && ++guard < 1000000) {}
  last_steps = guard;
  return p.take_published() ? 1 : 0;
}

int main() {
  hearthmap_gen::GeneratedConfigSource source;
  Pipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&](Config& c, std::size_t k) { source.build_step(c, k); };
  Pipeline p(builder, Palette{});
  while (p.stage() != Pipeline::Stage::Ready && p.stage() != Pipeline::Stage::Refused) p.boot_step(4);
  if (p.stage() != Pipeline::Stage::Ready) return 2;
  const std::size_t n = p.rasterizer().pixel_count();
  std::vector<std::vector<Rgb565>> bufs(5, std::vector<Rgb565>(n));
  std::vector<Rgb565*> ptrs;
  for (auto& b : bufs) ptrs.push_back(b.data());
  p.set_heat_buffers(ptrs);
  p.set_heat_refresh_interval_ms(1000);
  // The row hook: everything after `bake_from` is baked.
  std::uint32_t bake_from = 1u << 30;
  std::uint32_t hook_calls = 0;
  std::uint32_t now_ms = 0;
  p.set_row_hook([&](Rgb565*, std::int32_t, std::int32_t, std::int32_t) {
    ++hook_calls;
    return now_ms >= bake_from;
  });

  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 20.0 + double(i % 5) * 0.4; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  UiState st = initial_ui_state(p.config());
  st.active_layer = Layer::Temperature;
  const std::size_t layers = p.config().layers.size();
  p.update(rs, 1000, st, now_ms);
  const std::size_t tabs = p.view().tabs.size();
  if (tabs + 1 > 5) { std::printf("TOO MANY LAYERS\n"); return 2; }

  // The shown layer first, then every other layer in the background, one per interval.
  CHECK(drain(p, now_ms) == 1);
  CHECK(!p.front_baked());
  CHECK(hook_calls > 0);
  for (int k = 0; k < 10; ++k) {
    now_ms += 1000;
    p.update(rs, 1000, st, now_ms);
    CHECK(drain(p, now_ms) == 0);  // background images are not shown
  }
  CHECK(p.cached_layers() == tabs);
  const std::uint32_t built = p.heat_rebuilds();
  CHECK(built == tabs);

  // Every other tab is shown at once, as a layer switch, with no rebuild.
  for (Layer l : p.view().tabs) {
    UiState s2 = st;
    s2.active_layer = l;
    p.update(rs, 1000, s2, now_ms);
    CHECK(!p.heat_behind());
    if (l != Layer::Temperature) {
      CHECK(p.take_published());
      CHECK(p.published_switch());
    }
    CHECK(drain(p, now_ms) == 0);
  }
  CHECK(p.heat_rebuilds() == built);
  p.update(rs, 1000, st, now_ms);
  (void)p.take_published();

  // The walls become available: every image is redrawn, the shown one at once.
  bake_from = now_ms;
  p.request_rebuild_all();
  CHECK(drain(p, now_ms) == 1);
  CHECK(p.front_baked());
  CHECK(!p.published_switch());
  for (int k = 0; k < 10; ++k) {
    now_ms += 1000;
    p.update(rs, 1000, st, now_ms);
    drain(p, now_ms);
  }
  CHECK(p.cached_layers() == tabs);
  for (Layer l : p.view().tabs) {
    UiState s2 = st;
    s2.active_layer = l;
    p.update(rs, 1000, s2, now_ms);
    CHECK(p.front_baked());  // the background copies were redrawn with the walls too
    drain(p, now_ms);
  }

  // Views arriving faster than a background rebuild finishes (sensor updates every 500 ms, a
  // third of a rebuild between them) must not restart it each time: every image still comes up.
  p.request_rebuild_all();
  CHECK(drain(p, now_ms) == 1);
  const int per_rebuild = last_steps;
  CHECK(per_rebuild > 3);
  const std::uint32_t before = p.heat_rebuilds();
  for (int k = 0; k < 40 * static_cast<int>(tabs); ++k) {
    now_ms += 500;
    p.update(rs, 1000, st, now_ms);
    for (int i = 0; i < per_rebuild / 3; ++i) (void)p.heat_step(1, now_ms);
  }
  CHECK(p.cached_layers() == tabs);
  std::printf("background rebuilds under frequent views: %u\n", p.heat_rebuilds() - before);
  CHECK(p.heat_rebuilds() - before <= tabs);  // one each for the other layers, none restarted
  (void)layers;
  std::printf("pool checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_layer_images_are_kept_and_shown_at_once(gen, schema, example, tmp_path):
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(POOL_TEST)
    text = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
         str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"), str(REPO / "ui_lvgl/src/worker.cpp"),
         str(REPO / "ui_lvgl/src/memory.cpp"), *core],
        [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"],
    )
    assert "0 failures" in text, text


WORKER_PIPELINE_TEST = r"""
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#include "hearthmap/ui/worker_thread.h"
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Rig {
  hearthmap_gen::GeneratedConfigSource source;
  std::unique_ptr<Pipeline> p;
  std::vector<std::vector<Rgb565>> bufs;
  std::atomic<std::uint32_t> on_main{0}, off_main{0};
  /// While `hold` is set, the next band on the worker waits in the hook until it is cleared, and
  /// says so with `held`: the test then acts while the job is known to be mid-way.
  std::atomic<bool> hold{false}, held{false};
  std::thread::id main_id = std::this_thread::get_id();
  explicit Rig(ui::Worker* worker) {
    Pipeline::Builder builder;
    builder.steps = source.build_steps();
    builder.step = [this](Config& c, std::size_t k) { source.build_step(c, k); };
    p = std::make_unique<Pipeline>(builder, Palette{});
    while (p->stage() != Pipeline::Stage::Ready && p->stage() != Pipeline::Stage::Refused) p->boot_step(4);
    const std::size_t n = p->rasterizer().pixel_count();
    bufs.assign(5, std::vector<Rgb565>(n, 0));
    std::vector<Rgb565*> ptrs;
    for (auto& b : bufs) ptrs.push_back(b.data());
    p->set_heat_buffers(ptrs);
    p->set_heat_refresh_interval_ms(1000);
    p->set_worker(worker);
    // The hook says where each band of rows was drawn: the main loop or another thread.
    p->set_row_hook([this](Rgb565*, std::int32_t, std::int32_t, std::int32_t) {
      (std::this_thread::get_id() == main_id ? on_main : off_main).fetch_add(1);
      if (hold.load() && std::this_thread::get_id() != main_id) {
        held.store(true);
        while (hold.load()) std::this_thread::yield();
      }
      return true;
    }, [] { return true; });
  }
  // The main loop until nothing is in flight: never waits on the worker, only polls it.
  int drain(std::uint32_t mono) {
    int published = 0, calls = 0;
    for (;;) {
      const bool idle = p->heat_step(1, mono);
      ++calls;
      published += p->take_published() ? 1 : 0;
      if (idle && !p->heat_in_flight()) break;
      if (calls > 50000000) { std::printf("NEVER SETTLED\n"); break; }
      std::this_thread::yield();
    }
    return published;
  }
};

int main() {
  ui::ThreadWorker worker;
  Rig inline_rig(nullptr), threaded(&worker);
  if (inline_rig.p->stage() != Pipeline::Stage::Ready) return 2;
  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 20.0 + double(i % 5) * 0.4; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  UiState st = initial_ui_state(inline_rig.p->config());
  st.active_layer = Layer::Temperature;
  const std::size_t n = inline_rig.p->rasterizer().pixel_count();
  auto same_front = [&] {
    return std::memcmp(inline_rig.p->front(), threaded.p->front(), n * sizeof(Rgb565)) == 0;
  };

  // 1. The first image: the same pixels either way; inline every band is drawn on the main
  //    loop, threaded none is.
  for (Rig* r : {&inline_rig, &threaded}) r->p->update(rs, 1000, st, 0);
  CHECK(inline_rig.drain(0) == 1);
  CHECK(threaded.drain(0) == 1);
  CHECK(same_front());
  CHECK(inline_rig.on_main > 0 && inline_rig.off_main == 0);
  CHECK(threaded.on_main == 0 && threaded.off_main > 0);
  CHECK(!threaded.p->heat_behind());

  // 2. Cancelled while building: humidity is chosen, and while its first image is on the
  //    worker soil is chosen (neither kept yet). The humidity rebuild is stopped, and soil's
  //    starts once it is back; what is published is soil's image, exactly as inline.
  UiState hum = st;
  hum.active_layer = Layer::Humidity;
  UiState soil = st;
  soil.active_layer = Layer::Soil;
  const std::uint32_t cancelled_before = worker.stats().cancelled;
  // The humidity rebuild is held in its first band on the worker, soil is chosen, and only then
  // is the band let go: the cancel lands on a running job whatever the scheduling.
  threaded.hold.store(true);
  threaded.p->update(rs, 1000, hum, 2000);
  (void)threaded.p->heat_step(1, 2000);  // handed over
  while (!threaded.held.load()) std::this_thread::yield();
  CHECK(threaded.p->heat_in_flight());
  threaded.p->update(rs, 1000, soil, 2000);  // mid-rebuild: cancelled, soil waits for it
  threaded.hold.store(false);
  (void)threaded.drain(2000);
  inline_rig.p->update(rs, 1000, soil, 2000);
  (void)inline_rig.drain(2000);
  CHECK(worker.stats().cancelled > cancelled_before);  // the humidity rebuild really was stopped
  CHECK(!threaded.p->heat_behind());
  CHECK(same_front());                                  // soil, exactly as inline

  // 3. A changed reading on the shown layer: rebuilt in the background of the main loop, the
  //    same pixels as inline.
  Readings rs2 = rs;
  rs2.by_entity.begin()->second.value = 31.0;
  for (Rig* r : {&inline_rig, &threaded}) {
    r->p->update(rs2, 1000, soil, 5000);
    (void)r->drain(5000);
  }
  CHECK(same_front());
  CHECK(inline_rig.off_main == 0);
  CHECK(threaded.on_main == 0);
  std::printf("worker pipeline: %u bands on the worker, %u cancelled; %d failures\n",
              threaded.off_main.load(), worker.stats().cancelled, failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_heat_rebuilds_on_a_worker_thread_match_inline_and_cancel_cleanly(gen, schema, example, tmp_path):
    """D-069: with a worker the heat image is built off the main loop, pixel for pixel what the
    inline path builds, and a rebuild cancelled mid-way is restarted for the layer now shown."""
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(WORKER_PIPELINE_TEST)
    sources = [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
               str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"),
               str(REPO / "ui_lvgl/src/worker.cpp"), str(REPO / "ui_lvgl/src/memory.cpp"), *core]
    exe = tmp_path / "t"
    # HEARTHMAP_TSAN=1 builds it under ThreadSanitizer (where the compiler has it).
    extra = ["-fsanitize=thread", "-g"] if os.environ.get("HEARTHMAP_TSAN") == "1" else []
    cmd = [_cxx(), *FLAGS, "-O1", "-pthread", *extra, f"-I{tmp_path}", f"-I{COMPONENT}",
           f"-I{REPO / 'core/include'}", f"-I{REPO / 'ui_lvgl/include'}", *sources, "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-4000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300,
                         env={**os.environ, "TSAN_OPTIONS": "halt_on_error=1"})
    assert run.returncode == 0, run.stdout[-4000:] + run.stderr[-4000:]
    assert "0 failures" in run.stdout, run.stdout


BAKE_LATE_TEST = r"""
#include <cstdio>
#include <vector>
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
  hearthmap_gen::GeneratedConfigSource source;
  Pipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&](Config& c, std::size_t k) { source.build_step(c, k); };
  Pipeline p(builder, Palette{});
  while (p.stage() != Pipeline::Stage::Ready && p.stage() != Pipeline::Stage::Refused) p.boot_step(4);
  if (p.stage() != Pipeline::Stage::Ready) return 2;
  const std::size_t n = p.rasterizer().pixel_count();
  std::vector<std::vector<Rgb565>> bufs(5, std::vector<Rgb565>(n));
  std::vector<Rgb565*> ptrs;
  for (auto& b : bufs) ptrs.push_back(b.data());
  p.set_heat_buffers(ptrs);
  // The bake becomes ready while the first image is being built (handed over without the hook).
  bool ready = false;
  p.set_row_hook([&](Rgb565*, std::int32_t, std::int32_t, std::int32_t) { return ready; },
                 [&] { return ready; });
  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 21.0; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  UiState st = initial_ui_state(p.config());
  p.update(rs, 1000, st, 0);
  CHECK(!p.heat_step(1, 0));  // the first image is under way, without the walls
  ready = true;
  p.request_rebuild_all();   // the component asks once, when the bake is ready
  for (int guard = 0; guard < 1000000 && !(p.heat_step(1, 0) && !p.heat_in_flight()); ++guard) {}
  // Same samples, nothing else to trigger a rebuild: the request alone must bring the walls in.
  for (int guard = 0; guard < 1000000 && !(p.heat_step(1, 0) && !p.heat_in_flight()); ++guard) {}
  CHECK(p.front_baked());
  std::printf("bake late: %u rebuilds, %d failures\n", p.heat_rebuilds(), failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_a_bake_request_during_the_first_image_is_not_lost(gen, schema, example, tmp_path):
    """The bake can become ready while the first image is out without it; the request must
    stay pending until a rebuild with the walls publishes (review of PR 36)."""
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(BAKE_LATE_TEST)
    text = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
         str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"),
         str(REPO / "ui_lvgl/src/worker.cpp"), str(REPO / "ui_lvgl/src/memory.cpp"), *core],
        [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"],
    )
    assert "0 failures" in text, text


UNKNOWN_TEST = r"""
#include <cstdio>
#include "hearthmap/ui/format.h"
#include "hearthmap/view_model.h"
#include "hearthmap_gen/generated_config.h"
#include "readings_ingest.h"
using namespace hearthmap;
int main() {
  ConfigLoadResult r = hearthmap_gen::GeneratedConfigSource{}.load();
  if (!r.config) return 2;
  const Config& c = *r.config;
  Readings readings;
  // HA says "unknown" for the plant's moisture and never sends a unit for it.
  hearthmap_device::apply_state(readings, "sensor.example_monstera_moisture", "unknown", 5000);
  hearthmap_device::restamp(readings, true, 6000);  // R8 must leave a non-value alone
  UiState state = initial_ui_state(c);
  state.selected_pin = std::string("plant_monstera");
  ViewModel vm;
  build_view_model(c, readings, 6000, state, vm);
  if (!vm.overlay) { std::printf("NO OVERLAY\n"); return 1; }
  for (const OverlayRow& row : vm.overlay->rows) {
    if (row.assessment.role != Role::Moisture) continue;
    std::printf("MOISTURE freshness=%d severity=%d has_value=%d has_raw=%d unit='%s' last=%lld verdict='%s'\n",
                int(row.assessment.freshness), int(row.assessment.severity),
                int(row.assessment.value.has_value()), int(row.assessment.raw.has_value()),
                row.unit.c_str(), row.last_updated ? (long long)*row.last_updated : -1LL,
                ui::thirst_verdict(row.assessment).c_str());
  }
  const PinView& pin = vm.pins[vm.overlay->pin_index];
  std::printf("PIN severity=%d hud_items=%zu\n", int(pin.primary.severity), vm.hud.items.size());
  return 0;
}
"""


def test_entity_that_stays_unknown_without_a_unit_renders_as_unknown(gen, schema, example, tmp_path):
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(UNKNOWN_TEST)
    text = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
         str(COMPONENT / "readings_ingest.cpp"), str(REPO / "ui_lvgl/src/format.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"), *core],
        [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"],
    )
    # Freshness::Unknown == 3, Severity::Stale == 3; no value, no raw, empty unit, time as given.
    assert "MOISTURE freshness=3 severity=3 has_value=0 has_raw=0 unit='' last=5000 verdict='no data'" in text, text
    assert "PIN severity=3 hud_items=0" in text, text


# A stand-in for lvgl.h: just the types GeneratedPhotos and ports.h touch.
LVGL_STUB = r"""
#pragma once
#include <cstdint>
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_COLOR_FORMAT_RGB565 0x12
typedef struct {
  uint32_t magic : 8; uint32_t cf : 8; uint32_t flags : 16;
  uint32_t w : 16; uint32_t h : 16; uint32_t stride : 16; uint32_t reserved_2 : 16;
} lv_image_header_t;
typedef struct { lv_image_header_t header; uint32_t data_size; const uint8_t* data; } lv_image_dsc_t;
"""

PHOTOS_TEST = r"""
#include <cstdio>
#include "generated_photos.h"
int main() {
  hearthmap_device::GeneratedPhotos photos;
  int fail = 0;
  if (photos.plant_photo("fern") != nullptr || photos.plant_photo_sized("fern", 8) != nullptr) {
    std::printf("FAIL before init\n"); ++fail;
  }
  photos.init();
  const lv_image_dsc_t* fern = photos.plant_photo("fern");
  const lv_image_dsc_t* moss = photos.plant_photo("moss");
  const lv_image_dsc_t* fern4 = photos.plant_photo_sized("fern", 4);
  if (!fern || !moss || fern->header.w != 8 || fern->header.stride != 16 || fern->data_size != 128 ||
      fern->header.magic != LV_IMAGE_HEADER_MAGIC || fern->header.cf != LV_COLOR_FORMAT_RGB565) {
    std::printf("FAIL largest descriptor\n"); ++fail;
  }
  if (photos.plant_photo_sized("fern", 8) != fern || !fern4 || fern4->header.w != 4 ||
      fern4->header.h != 4 || fern4->data_size != 32 || photos.plant_photo_sized("fern", 5) != nullptr) {
    std::printf("FAIL sized descriptors\n"); ++fail;
  }
  photos.init();  // must be a no-op: the Screen already holds these pointers
  if (photos.plant_photo("fern") != fern || photos.plant_photo("moss") != moss ||
      photos.plant_photo_sized("fern", 4) != fern4) {
    std::printf("FAIL pointers moved\n"); ++fail;
  }
  if (photos.plant_photo("cactus") != nullptr) { std::printf("FAIL unknown id\n"); ++fail; }
  std::printf("photos checks done, %d failures\n", fail);
  return fail;
}
"""


def test_generated_photos_init_once_keeps_descriptors_stable(gen, tmp_path):
    from PIL import Image

    files = {}
    for pid, colour in (("fern", (0, 255, 0)), ("moss", (0, 128, 0))):
        f = tmp_path / f"{pid}.png"
        Image.new("RGB", (8, 8), colour).save(f)
        files[pid] = f
    header, source = gen.emit_photos(files, sizes=(8, 4))
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/photos.h").write_text(header)
    (tmp_path / "hearthmap_gen/photos.cpp").write_text(source)
    (tmp_path / "lvgl.h").write_text(LVGL_STUB)
    (tmp_path / "t.cpp").write_text(PHOTOS_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/photos.cpp"),
         str(COMPONENT / "generated_photos.cpp"), str(REPO / "ui_lvgl/src/memory.cpp")],
        [tmp_path, COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"],
    )
    assert "0 failures" in out, out


NAME_TEST = r"""
#include <cstdio>
#include "hearthmap_gen/generated_config.h"
using namespace hearthmap;
int main() {
  ConfigLoadResult r = hearthmap_gen::GeneratedConfigSource{}.load();
  if (!r.config) { for (auto& i : r.issues) std::printf("ISSUE %s %s\n", i.path.c_str(), i.message.c_str()); return 1; }
  const std::string& n = r.config->rooms[0].name;
  std::printf("NAME size=%zu first=%d rest=%s\n", n.size(), int(n[0]), n.c_str() + 1);
  return 0;
}
"""


def test_names_with_an_embedded_nul_survive_generation(gen, schema, example, tmp_path):
    # Schema-valid, kept by the host's JSON source: the device must hold the same string.
    core = _core_sources()
    example["rooms"][0]["name"] = "\x00Room"
    assert gen.check_schema(schema, example) == []
    out = gen.emit_config_source(example, schema, "e.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(NAME_TEST)
    text = _build_and_run(
        tmp_path,
        [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"), *core],
        [tmp_path, REPO / "core/include"],
    )
    assert "NAME size=5 first=0 rest=Room" in text, text


BLITTER_SELECT_TEST = r"""
#include <cstdio>
#include <cstring>
#include "blitter_select.h"
using namespace esphome::hearthmap_panel;
int main() {
  int failures = 0;
  const char* name = nullptr;
  auto sw = make_blitter(BlitterKind::Software, &name);
  if (!sw || std::strcmp(name, "software") != 0) { std::printf("FAIL software: %s\n", name); ++failures; }
  auto ppa = make_blitter(BlitterKind::Ppa, &name);
  // Off the P4 the PPA request must still give a working blitter, and say it fell back.
  if (!ppa || std::strstr(name, "software") == nullptr) { std::printf("FAIL ppa fallback: %s\n", name); ++failures; }
  std::uint16_t px[4] = {0, 0, 0, 0};
  ppa->fill(hearthmap::ui::Surface565{px, 2, 2, 2}, 0, 0, 2, 2, 0x1234);
  if (px[3] != 0x1234) { std::printf("FAIL fallback does not draw\n"); ++failures; }
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_blitter_select_falls_back_to_software_off_the_p4(tmp_path):
    (tmp_path / "blitter_select_test.cpp").write_text(BLITTER_SELECT_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "blitter_select_test.cpp"), str(COMPONENT / "blitter_select.cpp"),
         str(REPO / "ui_lvgl" / "src" / "blitter.cpp")],
        [COMPONENT, REPO / "ui_lvgl" / "include"],
    )
    assert "0 failures" in out


PANEL_ROTATION_TEST = r"""
#include <cstdio>
#include <cstdint>
#include <vector>
#include "panel_rotation.h"
using namespace esphome::hearthmap_panel;

// The lvgl component's software rotation (ESPHome 2026.11.0, lvgl_esphome.cpp, draw_buffer_),
// copied as written, with draw_rounding 1. `width_`/`height_` are the native panel size.
static NativeBlock esphome_way(std::vector<uint16_t>& dst, const uint16_t* ptr, int x1, int y1, int width,
                               int height, int rotation, int width_, int height_) {
  const int height_rounded = height;
  const int ax1 = x1, ay1 = y1;
  if (rotation == 90) {
    for (int x = height; x-- != 0;)
      for (int y = 0; y != width; y++) dst[y * height_rounded + x] = *ptr++;
    y1 = ax1;
    x1 = width_ - ay1 - height;
    height = width;
    width = height_rounded;
  } else {  // 270
    for (int x = 0; x != height; x++)
      for (int y = width; y-- != 0;) dst[y * height_rounded + x] = *ptr++;
    x1 = ay1;
    y1 = height_ - ax1 - width;
    height = width;
    width = height_rounded;
  }
  return {x1, y1, width, height};
}

int main() {
  int failures = 0;
  const int nw = 800, nh = 1280, w = 13, h = 7, x = 101, y = 57;
  std::vector<uint16_t> src(w * h);
  for (int i = 0; i < w * h; ++i) src[i] = static_cast<uint16_t>(i * 37 + 5);
  for (int rot : {90, 270}) {
    std::vector<uint16_t> a(w * h), b(w * h);
    NativeBlock ea = esphome_way(a, src.data(), x, y, w, h, rot, nw, nh);
    NativeBlock eb = to_native(b.data(), src.data(), w, x, y, w, h, rot == 90 ? 1 : 3, nw, nh);
    if (ea.x != eb.x || ea.y != eb.y || ea.w != eb.w || ea.h != eb.h) {
      std::printf("FAIL rot %d block %d,%d %dx%d vs %d,%d %dx%d\n", rot, ea.x, ea.y, ea.w, ea.h, eb.x, eb.y, eb.w, eb.h);
      ++failures;
    }
    if (a != b) { std::printf("FAIL rot %d pixels differ\n", rot); ++failures; }
  }
  // A source stride wider than the tile is honoured.
  std::vector<uint16_t> wide(20 * h, 0xFFFF), out(w * h), ref(w * h);
  for (int r = 0; r < h; ++r)
    for (int c = 0; c < w; ++c) wide[r * 20 + c] = src[r * w + c];
  to_native(out.data(), wide.data(), 20, x, y, w, h, 1, nw, nh);
  to_native(ref.data(), src.data(), w, x, y, w, h, 1, nw, nh);
  if (out != ref) { std::printf("FAIL stride\n"); ++failures; }
  if (to_native(out.data(), src.data(), w, x, y, w, h, 2, nw, nh).w != 0) { std::printf("FAIL 180\n"); ++failures; }
  // A batch (D-082): three parts that tile the block, each from its own buffer at its own
  // stride, rotate to exactly the block rotated whole, at every handled rotation.
  for (int turns : {0, 1, 3}) {
    std::vector<uint16_t> whole(w * h), parts(w * h, 0);
    NativeBlock wb = to_native(whole.data(), src.data(), w, x, y, w, h, turns, nw, nh);
    NativeBlock pb = native_block(x, y, w, h, turns, nw, nh);
    if (wb.x != pb.x || wb.y != pb.y || wb.w != pb.w || wb.h != pb.h) { std::printf("FAIL block %d\n", turns); ++failures; }
    // Left 5 columns; the right 8 columns split at row 3; each copied out with its own stride.
    struct P { int ox, oy, pw, ph; } ps[] = {{0, 0, 5, h}, {5, 0, 8, 3}, {5, 3, 8, h - 3}};
    for (const P& p : ps) {
      std::vector<uint16_t> own((p.pw + 2) * p.ph, 0xEEEE);
      for (int r = 0; r < p.ph; ++r)
        for (int c = 0; c < p.pw; ++c) own[r * (p.pw + 2) + c] = src[(p.oy + r) * w + p.ox + c];
      if (!to_native_part(parts.data(), w, h, own.data(), p.pw + 2, p.ox, p.oy, p.pw, p.ph, turns)) {
        std::printf("FAIL part refused %d\n", turns); ++failures;
      }
    }
    if (parts != whole) { std::printf("FAIL parts differ from whole at %d turns\n", turns); ++failures; }
  }
  {
    std::vector<uint16_t> buf(w * h);
    if (to_native_part(buf.data(), w, h, src.data(), w, 9, 0, 5, h, 1)) { std::printf("FAIL outside\n"); ++failures; }
    if (to_native_part(buf.data(), w, h, src.data(), w, 0, 0, w, h, 2)) { std::printf("FAIL part 180\n"); ++failures; }
  }
  std::printf("%d failures\n", failures);
  return failures;
}
"""


PRESENT_GATE_TEST = r"""
#include <cstdio>
#include "present_gate.h"
using esphome::hearthmap_panel::PresentGate;
int main() {
  int failures = 0;
  PresentGate g;
  if (!g.open() || g.update(false) || !g.open()) { std::printf("FAIL running\n"); ++failures; }
  if (!g.update(true)) { std::printf("FAIL pause not reported\n"); ++failures; }  // revoke now
  if (g.open()) { std::printf("FAIL open while paused\n"); ++failures; }
  if (g.update(true)) { std::printf("FAIL pause reported twice\n"); ++failures; }
  if (g.update(false) || !g.open()) { std::printf("FAIL resume\n"); ++failures; }
  if (!g.update(true)) { std::printf("FAIL second pause\n"); ++failures; }
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_present_gate_revokes_once_on_pause_and_reopens(tmp_path):
    (tmp_path / "gate_test.cpp").write_text(PRESENT_GATE_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "gate_test.cpp")], [COMPONENT])
    assert "0 failures" in out


SPRITE_BUDGET_TEST = r"""
#include <cstdio>
#include <cstddef>
#include <initializer_list>
#include "sprite_budget.h"
using esphome::hearthmap_panel::sprite_budget_bytes;
int main() {
  int failures = 0;
  const std::size_t reserve = 6U * 1024U * 1024U, bake = 2030U * 1024U;
  // At 75 the budget is exactly what the fixed three quarters gave, for every spare size.
  for (std::size_t spare = 0; spare < 40000; spare += 7) {
    for (std::size_t big : {std::size_t{0}, std::size_t{13841U * 1024U}}) {
      const std::size_t free_psram = reserve + bake + big + spare;
      const std::size_t s = big + spare;
      const std::size_t old = s / 4U * 3U > 256U * 1024U ? s / 4U * 3U : 256U * 1024U;
      if (sprite_budget_bytes(free_psram, reserve, bake, 75) != old) {
        std::printf("FAIL 75 at spare %zu\n", s);
        ++failures;
        break;
      }
    }
  }
  // The panel (2026-12-03): 10,381 KiB at 75 means about 13,841 KiB spare; 85 gives about 11,765.
  const std::size_t free_psram = reserve + bake + 13841U * 1024U;
  const std::size_t at75 = sprite_budget_bytes(free_psram, reserve, bake, 75) / 1024U;
  const std::size_t at85 = sprite_budget_bytes(free_psram, reserve, bake, 85) / 1024U;
  if (at75 != 10380 && at75 != 10381) { std::printf("FAIL panel 75: %zu\n", at75); ++failures; }
  if (at85 < 11760 || at85 > 11770) { std::printf("FAIL panel 85: %zu\n", at85); ++failures; }
  // Nothing spare: the floor of 256 KiB, whatever the share.
  if (sprite_budget_bytes(reserve, reserve, bake, 90) != 256U * 1024U) { std::printf("FAIL floor\n"); ++failures; }
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_sprite_budget_share(tmp_path):
    (tmp_path / "budget_test.cpp").write_text(SPRITE_BUDGET_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "budget_test.cpp")], [COMPONENT])
    assert "0 failures" in out


def test_panel_rotation_matches_the_lvgl_component(tmp_path):
    (tmp_path / "rot_test.cpp").write_text(PANEL_ROTATION_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "rot_test.cpp")], [COMPONENT])
    assert "0 failures" in out


STALL_TEST = r"""
#include <atomic>
#include <cstdio>
#include <thread>
#include "loop_breadcrumb.h"
using namespace esphome::hearthmap_panel;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main() {
  using V = StallJudge::Verdict;
  StallJudge j(2000, 15500);
  uint32_t s = 0;
  CHECK(j.step(1000, 1000, &s) == V::None);
  CHECK(j.step(2999, 1000, &s) == V::None);        // 1999 ms: not yet
  CHECK(j.step(3000, 1000, &s) == V::Warn);         // 2000 ms: warn once
  CHECK(s == 2000);
  CHECK(j.step(9000, 1000, &s) == V::None);         // still stuck: no repeat
  CHECK(j.step(16500, 1000, &s) == V::Error);       // just under the watchdog
  CHECK(j.step(17000, 1000, &s) == V::None);        // error once
  CHECK(j.step(17100, 17050, &s) == V::Recovered);  // the loop turned
  CHECK(s == 16000);
  CHECK(j.step(17200, 17150, &s) == V::None);       // a normal turn after recovery
  CHECK(j.step(18000, 17900, &s) == V::None);       // short gaps never warn
  // Wrap of the millisecond clock.
  StallJudge w(2000, 15500);
  CHECK(w.step(0xFFFFFF00u, 0xFFFFFF00u, &s) == V::None);
  CHECK(w.step(0x00000800u, 0xFFFFFF00u, &s) == V::Warn);  // 2304 ms across the wrap
  // A heartbeat sampled after the clock (ahead of it) is no stall.
  StallJudge f(2000, 15500);
  CHECK(f.step(1000, 1000, &s) == V::None);
  CHECK(f.step(1000, 1001, &s) == V::None);
  CHECK(s == 0);
  // Crumbs nest and restore.
  CHECK(breadcrumb().crumb.load() == static_cast<uint8_t>(Crumb::Elsewhere));
  {
    CrumbScope a(Crumb::Hearthmap, 10);
    CHECK(breadcrumb().crumb.load() == static_cast<uint8_t>(Crumb::Hearthmap));
    {
      CrumbScope b(Crumb::PpaFill, 20);
      CHECK(breadcrumb().crumb.load() == static_cast<uint8_t>(Crumb::PpaFill));
      CHECK(breadcrumb().since_ms.load() == 20);
    }
    CHECK(breadcrumb().crumb.load() == static_cast<uint8_t>(Crumb::Hearthmap));
    CHECK(breadcrumb().since_ms.load() == 10);
    CHECK(mark_crumb(Crumb::LvglFlush, 30) == Crumb::Hearthmap);
  }
  CHECK(breadcrumb().crumb.load() == static_cast<uint8_t>(Crumb::Elsewhere));
  for (int c = 0; c <= static_cast<int>(Crumb::HmBoot); ++c)
    CHECK(crumb_name(static_cast<Crumb>(c))[0] != 'u');  // every crumb has a name
  // Ages: a stamp stored after the clock was read is no age at all, not 49 days.
  CHECK(elapsed_ms(10002, 10000) == 2);
  CHECK(elapsed_ms(10000, 10002) == 0);
  CHECK(elapsed_ms(0x00000010u, 0xFFFFFFF0u) == 0x20u);  // across the wrap
  // The monitor reads a crumb and its time from another task while the loop marks them: the
  // pair must be one the loop wrote together. Here each time's low nibble names its crumb.
  {
    std::atomic<bool> stop{false};
    std::thread loop([&stop]() {
      for (uint32_t k = 1; !stop.load(std::memory_order_relaxed); ++k) {
        const auto c = static_cast<Crumb>(k % 4U);
        mark_crumb(c, (k << 4) | static_cast<uint32_t>(c));
        CrumbScope inner(static_cast<Crumb>(4U + k % 4U), (k << 4) | (4U + k % 4U));
      }
    });
    int torn = 0, paired = 0;
    for (int i = 0; i < 2000000; ++i) {
      const CrumbSample s = read_crumb();
      if (!s.paired) continue;  // the loop out-wrote every try: reported as unpaired
      ++paired;
      if ((s.since_ms & 0xFU) != static_cast<uint32_t>(s.crumb) && s.since_ms != 0) ++torn;
    }
    stop.store(true);
    loop.join();
    if (torn != 0) std::printf("torn crumb/time pairs: %d\n", torn);
    CHECK(torn == 0);
    CHECK(paired > 0);  // the check above judged something
    const CrumbSample quiet = read_crumb();  // nothing writing: always a pair
    CHECK(quiet.paired);
  }
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_stall_judge_and_breadcrumbs(tmp_path):
    (tmp_path / "stall_test.cpp").write_text(STALL_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "stall_test.cpp"), str(COMPONENT / "loop_breadcrumb.cpp")],
                         [COMPONENT])
    assert "0 failures" in out


DIAG_TEST = r"""
#include <cstdio>
#include <cstring>
#include "diag_report.h"
using namespace esphome::hearthmap_panel;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main() {
  // A counter's age: the first sample starts the clock, a change restarts it.
  CounterAge a;
  CHECK(a.update(1000, 5) == 0);
  CHECK(a.update(11000, 5) == 10000);  // never seen to move: time since the first sample
  CHECK(a.update(21000, 6) == 0);      // moved
  CHECK(a.update(31000, 6) == 10000);
  CHECK(a.update(41000, 6) == 20000);
  CHECK(a.update(51000, 7) == 0);
  // Across the millisecond clock's wrap.
  CounterAge w;
  CHECK(w.update(0xFFFFF000u, 1) == 0);
  CHECK(w.update(0x00001000u, 1) == 0x2000u);
  // A counter that wraps to the same value it held is the one blind spot: it reads as stalled.
  // Shares of one core, in tenths of a percent.
  CHECK(share_permille(0, 0) == 0);
  CHECK(share_permille(50, 100) == 500);
  CHECK(share_permille(1, 3) == 333);
  CHECK(share_permille(200, 100) == 2000);  // not clamped: a counter jump shows as such
  // The lines.
  char line[384];
  MemorySample m;
  m.internal_free = 40 * 1024; m.internal_min = 12 * 1024; m.dma_largest = 1500;
  m.failed_allocs = 3; m.failed_dma_allocs = 2; m.last_failed_size = 1536; m.last_failed_caps = 0x8;
  const int n = format_memory_line(42, m, line, sizeof(line));
  CHECK(n > 0 && n < static_cast<int>(sizeof(line)));
  CHECK(std::strstr(line, "t=42s internal free 40K min 12K") != nullptr);
  CHECK(std::strstr(line, "dma largest 1K") != nullptr);
  CHECK(std::strstr(line, "failed allocs 3, dma 2 (last 1536 B caps 0x8)") != nullptr);
  LinkSample l;
  l.hosted_stats = true; l.rx_in = 100; l.rx_in_age_ms = 65000; l.rx_out = 99; l.tx_drop = 7;
  l.rpc_err = 0x107; l.rpc_ms = 5003; l.ping_running = true; l.ping_lost = 6; l.ping_age_ms = 60000;
  l.loop_age_ms = 33;
  const int k = format_link_line(l, "ESP_ERR_TIMEOUT", line, sizeof(line));
  CHECK(k > 0 && k < static_cast<int>(sizeof(line)));
  CHECK(std::strstr(line, "rx in 100 (65s ago)") != nullptr);
  CHECK(std::strstr(line, "drop 7") != nullptr);
  CHECK(std::strstr(line, "rssi call ESP_ERR_TIMEOUT (5003 ms)") != nullptr);
  CHECK(std::strstr(line, "lost 6 (reply 60s ago)") != nullptr);
  CHECK(std::strstr(line, "api down | loop 33 ms ago") != nullptr);
  l = LinkSample{};
  l.rssi = -61; l.rpc_ms = 12;
  format_link_line(l, "ESP_OK", line, sizeof(line));
  CHECK(std::strstr(line, "sdio counters not built") != nullptr);
  CHECK(std::strstr(line, "rssi -61 (12 ms)") != nullptr);
  CHECK(std::strstr(line, "ping gw not started") != nullptr);
  // The widest values still fit the device's buffer.
  LinkSample big;
  big.hosted_stats = true; big.ping_running = true;
  big.tx_in = big.tx_out = big.tx_drop = big.credit_stalls = big.rx_in = big.rx_out = 0xFFFFFFFFu;
  big.rx_in_age_ms = big.rx_out_age_ms = big.tx_out_age_ms = big.ping_age_ms = 0xFFFFFFFFu;
  big.ping_ok = big.ping_lost = big.rpc_ms = big.loop_age_ms = 0xFFFFFFFFu; big.rpc_err = 0x7FFFFFFF;
  const int wide = format_link_line(big, "ESP_ERR_WIFI_NOT_STARTED", line, sizeof(line));
  CHECK(wide > 0 && wide < static_cast<int>(sizeof(line)));
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_hosted_diagnostics_report(tmp_path):
    (tmp_path / "diag_test.cpp").write_text(DIAG_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "diag_test.cpp"), str(COMPONENT / "diag_report.cpp")],
                         [COMPONENT])
    assert "0 failures" in out


GUARD_TEST = r"""
#include <cstdio>
#include "internal_ram_guard.h"
using namespace esphome::hearthmap_panel;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main() {
  constexpr std::size_t K = 1024;
  InternalRamGuard g(64 * K, 60000);
  CHECK(g.margin() == 16 * K);
  // Above the floor: nothing to do.
  auto v = g.update(1000, 200 * K);
  CHECK(!v.pause && !v.warn && !v.recovered && !g.low());
  v = g.update(2000, 120 * K);
  CHECK(!v.pause && !v.warn);
  // Below: pause and warn at once, naming what it fell from.
  v = g.update(3000, 50 * K);
  CHECK(v.pause && v.warn && !v.recovered && g.low());
  CHECK(v.fell_from == 120 * K);
  CHECK(g.spells() == 1);
  // Still low: paused, warned again only after the interval.
  v = g.update(4000, 10 * K);
  CHECK(v.pause && !v.warn);
  v = g.update(62999, 10 * K);
  CHECK(v.pause && !v.warn);
  v = g.update(63000, 10 * K);
  CHECK(v.pause && v.warn);
  // Back above the floor but inside the margin: still paused (no flapping at the line).
  v = g.update(64000, 70 * K);
  CHECK(v.pause && !v.recovered && g.low());
  // Above floor + margin: resumed, said once.
  v = g.update(65000, 80 * K);
  CHECK(!v.pause && v.recovered && !g.low());
  v = g.update(66000, 80 * K);
  CHECK(!v.pause && !v.recovered);
  // A second spell is counted, and warns at once whatever the interval.
  v = g.update(67000, 30 * K);
  CHECK(v.pause && v.warn && g.spells() == 2 && v.fell_from == 80 * K);
  // The rate limit holds across the millisecond clock's wrap.
  InternalRamGuard w(64 * K, 60000);
  v = w.update(0xFFFFF000u, 1 * K);
  CHECK(v.warn);
  v = w.update(0x00001000u, 1 * K);  // 8 s later
  CHECK(!v.warn && v.pause);
  // Floor 0: off.
  InternalRamGuard off(0);
  v = off.update(1000, 0);
  CHECK(!v.pause && !v.warn && !off.low());
  // A small floor still needs a real margin.
  InternalRamGuard small(16 * K);
  CHECK(small.margin() == 8 * K);
  // A fixed internal allocation at boot (the worker's 16 KiB stack) is taken only if free RAM
  // stays above floor + margin after it, so the guard is not low from the first sample.
  CHECK(g.affords(200 * K, 16 * K));               // 184 K left >= 64 + 16
  CHECK(g.affords(96 * K, 16 * K));                // 80 K left: exactly floor + margin
  CHECK(!g.affords(95 * K, 16 * K));               // one K short
  CHECK(!g.affords(8 * K, 16 * K));                // more than there is (no wrap)
  CHECK(off.affords(17 * K, 16 * K));              // floor off: only that it exists
  CHECK(!off.affords(15 * K, 16 * K));
  std::printf("guard checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_internal_ram_guard(tmp_path):
    (tmp_path / "guard_test.cpp").write_text(GUARD_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "guard_test.cpp"), str(COMPONENT / "internal_ram_guard.cpp")],
        [COMPONENT],
    )
    assert "0 failures" in out


# ---- history seeding (history_seed.h, D-081) -----------------------------------------------------

SEED_TEST = r"""
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include "history_seed.h"
#include "hearthmap/history.h"
#include "readings_ingest.h"
using namespace esphome::hearthmap_panel;
namespace hm = ::hearthmap;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static std::vector<SeedRow> parse(const char* text, SeedParse* out = nullptr) {
  std::vector<SeedRow> rows;
  const SeedParse p = parse_seed_reply(text, [&](const SeedRow& r) { rows.push_back(r); });
  if (out != nullptr) *out = p;
  return rows;
}

int main() {
  const hm::Timestamp now = 1768467600;  // 2026-01-15T09:00:00Z
  // --- the request: exactly these fields and nothing else (R-005)
  CHECK(seed_start(now, 336, 1800) == now - 7 * 86400);
  CHECK(seed_start(now + 1799, 336, 1800) == now - 7 * 86400);  // rounded down to the hour
  CHECK(seed_start(now + 3600, 336, 1800) == now - 7 * 86400 + 3600);
  {
    SeedRequest req;
    CHECK(build_seed_request("sensor.example_a_moisture", now + 60, req));
    CHECK(std::strcmp(req.action, "recorder.get_statistics") == 0);
    CHECK(req.response_template == kSeedResponseTemplate);
    CHECK(req.fields.size() == 5);
    const char* want[5][2] = {{"statistic_ids", "sensor.example_a_moisture"},
                              {"start_time", "2026-01-08T09:00:00+00:00"},
                              {"end_time", "2026-01-15T10:00:00+00:00"},  // window + an hour
                              {"period", "hour"},
                              {"types", "mean"}};
    for (std::size_t i = 0; i < 5; ++i) {
      CHECK(std::strcmp(req.fields[i].key, want[i][0]) == 0);
      CHECK(std::strcmp(req.fields[i].value, want[i][1]) == 0);
      if (std::strcmp(req.fields[i].value, want[i][1]) != 0)
        std::printf("field %zu: %s\n", i, req.fields[i].value);
    }
    SeedRequest bad;  // a clock beyond what format_utc can write: no request at all
    CHECK(!build_seed_request("sensor.example_a_moisture", 400000000000LL, bad));
  }
  char buf[32];
  CHECK(format_utc(951782400 + 86399, buf, sizeof(buf)));  // 2000-02-29, a leap day
  CHECK(std::strcmp(buf, "2000-02-29T23:59:59+00:00") == 0);
  CHECK(format_utc(0, buf, sizeof(buf)));
  CHECK(std::strcmp(buf, "1970-01-01T00:00:00+00:00") == 0);
  CHECK(!format_utc(now, buf, 25));  // 26 bytes needed
  CHECK(!format_utc(-1, buf, sizeof(buf)));

  // --- the reply, shaped as kSeedResponseTemplate renders HA's response
  SeedParse p;
  std::vector<SeedRow> rows =
      parse("hm1 sensor.example_a 1768456800:31.25 1768460400:30.5 1768464000:2000", &p);
  CHECK(p.ok && p.rows == 3 && rows.size() == 3);
  CHECK(p.entity == "sensor.example_a");
  CHECK(rows[0].start == 1768456800 && std::fabs(rows[0].mean - 31.25) < 1e-12);
  CHECK(rows[2].start == 1768464000 && rows[2].mean == 2000.0);
  rows = parse("hm1", &p);  // no statistics for the entity: well formed, empty, no entity
  CHECK(p.ok && p.rows == 0 && rows.empty() && p.entity.empty());
  rows = parse("hm1 sensor.example_a 1768456800:1e-05 1768460400:-3.5", &p);
  CHECK(p.ok && rows.size() == 2 && rows[1].mean == -3.5);
  // Malformed: nothing is delivered, not even the rows before the fault.
  for (const char* bad : {"", "hm2 1:2", "hm12 1:2", "hm1 1768456800:31.25 1768460400:dry",
                          "hm1 1768456800", "hm1 1768456800:", "hm1 :5", "hm1 17684x:5",
                          "hm1 1768456800:31.25x", "hm1 1768456800:nan", "hm1 1:inf",
                          "{\"response\": 1}", "hm1 1768456800:31.25,1768460400:30",
                          "hm1 1768456800:2.5-1768460400:3",
                          // single spaces, as the header says: not two, not trailing
                          "hm1  sensor.example_a 1:2", "hm1 sensor.example_a  1:2",
                          "hm1 sensor.example_a 1:2 ", "hm1 ",
                          // one entity, first
                          "hm1 sensor.example_a sensor.example_b 1:2",
                          "hm1 sensor.example_a 1:2 sensor.example_b 3:4",
                          // an entity id, not any text
                          "hm1 Sensor.Example 1:2", "hm1 sensor 1:2", "hm1 sensor.a.b 1:2"}) {
    rows = parse(bad, &p);
    if (p.ok || !rows.empty() || p.error == nullptr) std::printf("accepted: '%s'\n", bad);
    CHECK(!p.ok && rows.empty() && p.error != nullptr);
  }
  std::string many = "hm1 sensor.example_a";
  for (int i = 0; i < 401; ++i) many += " " + std::to_string(1768456800 + 3600 * i) + ":1";
  rows = parse(many.c_str(), &p);
  CHECK(!p.ok && rows.empty());

  // --- rows into core's ring: each hour fills its two half-hour buckets; extremes fill nothing
  hm::Config config;
  hm::Pin plant;
  plant.id = "plant_a";
  plant.kind = hm::PinKind::Plant;
  plant.calibration = hm::Calibration{0.0, 100.0, std::nullopt, std::nullopt};
  plant.entities = {{hm::Role::Moisture, "sensor.example_a_moisture"}};
  config.pins.push_back(plant);
  std::vector<hm::HistoryCode> storage(hm::HistoryRing::storage_size(336));
  hm::History history;
  history.series.push_back(hm::HistorySeries{0, hm::Role::Moisture, hm::HistoryRing(storage.data(), 336, 1800)});
  std::size_t filled = 0;
  auto seed_into = [&](const SeedRow& r) {
    filled += hm::seed_history(config, 0, hm::Role::Moisture, now, r.start, kSeedPeriodSeconds, r.mean, history);
  };
  p = parse_seed_reply("hm1 sensor.example_a_moisture 1768456800:40 1768460400:50 1768464000:60",
                       seed_into);
  CHECK(p.ok && filled == 6);
  const hm::HistoryRing& ring = history.series[0].ring;
  CHECK(ring.code_at(6) == hm::encode_moisture(0.4) && ring.code_at(5) == hm::encode_moisture(0.4));
  CHECK(ring.code_at(4) == hm::encode_moisture(0.5) && ring.code_at(3) == hm::encode_moisture(0.5));
  CHECK(ring.code_at(2) == hm::encode_moisture(0.6) && ring.code_at(1) == hm::encode_moisture(0.6));
  CHECK(ring.code_at(7) == hm::kHistoryMissing);
  filled = 0;
  p = parse_seed_reply("hm1 9223372036854775807:50 -9223372036854775808:50", seed_into);
  CHECK(p.ok && filled == 0);

  // --- live: observed while connected; while disconnected only advanced, so a seed can fill it
  {
    hm::Readings readings;
    hearthmap_device::apply_state(readings, "sensor.example_a_moisture", "40", now - 60);
    std::vector<hm::HistoryCode> st(hm::HistoryRing::storage_size(8));
    hm::History h;
    h.series.push_back(hm::HistorySeries{0, hm::Role::Moisture, hm::HistoryRing(st.data(), 8, 1800)});
    record_history(config, readings, now, true, h);
    CHECK(h.series[0].ring.code_at(0) == hm::encode_moisture(0.4));
    // The API drops; the reading is still within stale_after, so it would look fresh.
    record_history(config, readings, now + 1800, false, h);
    record_history(config, readings, now + 3600, false, h);
    CHECK(h.series[0].ring.code_at(1) == hm::kHistoryMissing);  // the outage is a gap
    CHECK(h.series[0].ring.code_at(0) == hm::kHistoryMissing);
    // Reconnected: the seed fills the outage.
    CHECK(hm::seed_history(config, 0, hm::Role::Moisture, now + 3600, now + 1800, kSeedPeriodSeconds, 70, h) == 2);
    CHECK(h.series[0].ring.code_at(1) == hm::encode_moisture(0.7));
  }

  // --- sequencing
  HistorySeeder::Timing t;
  t.start_delay_ms = 15000;
  t.timeout_ms = 20000;
  t.spacing_ms = 250;
  using K = HistorySeeder::Step::Kind;
  const std::uint32_t first = HistorySeeder::kFirstCallId;
  HistorySeeder s(3, t);
  CHECK(s.step(500).kind == K::Idle);  // not connected
  s.set_connected(true, 1000);
  CHECK(s.in_round() && s.rounds() == 1);
  CHECK(s.step(15999).kind == K::Idle);  // HA subscribes to actions after it connects
  HistorySeeder::Step st = s.step(16000);
  CHECK(st.kind == K::Send && st.target == 0 && st.call_id == first);
  CHECK(s.step(16001).kind == K::Idle);  // one at a time
  CHECK(!s.on_reply(first + 1, 16100).has_value());  // not ours
  std::optional<std::size_t> got = s.on_reply(first, 16200);
  CHECK(got.has_value() && *got == 0);
  CHECK(!s.on_reply(first, 16201).has_value());  // already finished
  CHECK(s.step(16449).kind == K::Idle);         // spacing
  st = s.step(16450);
  CHECK(st.kind == K::Send && st.target == 1 && st.call_id == first + 1);
  // No reply: the round ends at the timeout. Its callback stays registered in ESPHome.
  CHECK(s.step(16450 + 19999).kind == K::Idle);
  HistorySeeder::Step to = s.step(16450 + 20000);
  CHECK(to.kind == K::TimedOut && to.target == 1);
  CHECK(!s.in_round());
  CHECK(s.step(16450 + 20001).kind == K::Idle);  // target 2 is never asked
  // A reconnect starts a new round with a fresh call id: Home Assistant may still deliver the
  // old request's reply on the new connection (its client object survives the reconnect), and a
  // reused id would let that late reply be taken for the new request (PR 37 review).
  s.set_connected(true, 50000);  // still up: no new round
  CHECK(s.rounds() == 1);
  s.set_connected(false, 50001);
  s.set_connected(true, 60000);
  CHECK(s.rounds() == 2);
  st = s.step(75000);
  CHECK(st.kind == K::Send && st.target == 0 && st.call_id == first + 2);
  CHECK(s.outstanding() == 2);  // first + 1 (never answered) and first + 2
  // The old reply arrives late, on the new connection: not the request in flight; it only frees
  // its own registration.
  CHECK(!s.on_reply(first + 1, 75050).has_value());
  CHECK(s.outstanding() == 1);
  got = s.on_reply(first + 2, 75100);  // the new request's own reply still counts
  CHECK(got.has_value() && *got == 0);
  CHECK(s.outstanding() == 0);
  // Dropping the connection mid-request leaves that one outstanding; the next round asks afresh.
  st = s.step(75350);
  CHECK(st.kind == K::Send && st.target == 1 && st.call_id == first + 3);
  s.set_connected(false, 75400);
  CHECK(!s.in_round());
  s.set_connected(true, 80000);
  st = s.step(95000);
  CHECK(st.kind == K::Send && st.target == 0 && st.call_id == first + 4);
  got = s.on_reply(first + 4, 95100);
  CHECK(got.has_value() && *got == 0);
  // stop(): the request could not be built and was never registered: it is not outstanding.
  st = s.step(95350);
  CHECK(st.kind == K::Send && st.target == 1 && st.call_id == first + 5);
  const std::size_t before_stop = s.outstanding();
  s.stop();
  CHECK(!s.in_round());
  CHECK(s.outstanding() == before_stop - 1);
  CHECK(s.step(200000).kind == K::Idle);
  // Bounded: unanswered registrations are never removed by ESPHome, so the seeder holds at most
  // kMaxOutstanding; once that many wait, it asks nothing more (the round ends at once).
  HistorySeeder b(1, t);
  std::uint32_t at = 0;
  for (std::size_t r = 0; r < HistorySeeder::kMaxOutstanding; ++r) {
    b.set_connected(true, at);
    st = b.step(at + 15000);
    CHECK(st.kind == K::Send);
    CHECK(b.step(at + 15000 + 20000).kind == K::TimedOut);
    b.set_connected(false, at + 40000);
    at += 50000;
  }
  CHECK(b.outstanding() == HistorySeeder::kMaxOutstanding);
  b.set_connected(true, at);
  CHECK(b.step(at + 15000).kind == K::Exhausted);
  CHECK(!b.in_round());
  // A late reply frees one, and the next round may ask again.
  CHECK(!b.on_reply(HistorySeeder::kFirstCallId, at + 16000).has_value());
  b.set_connected(false, at + 17000);
  b.set_connected(true, at + 18000);
  CHECK(b.step(at + 33000).kind == K::Send);
  // A whole round: every target answered, then Done once.
  HistorySeeder d(2, t);
  d.set_connected(true, 0);
  st = d.step(15000);
  CHECK(st.kind == K::Send && st.target == 0);
  CHECK(d.on_reply(st.call_id, 15010).has_value());
  st = d.step(15260);
  CHECK(st.kind == K::Send && st.target == 1);
  CHECK(d.on_reply(st.call_id, 15300).has_value());
  CHECK(d.step(15550).kind == K::Done);
  CHECK(d.step(15551).kind == K::Idle);
  CHECK(!d.in_round());
  // The millisecond clock wraps during the start delay and the timeout.
  HistorySeeder w(1, t);
  w.set_connected(true, 0xFFFFF000u);
  CHECK(w.step(0xFFFFFFFFu).kind == K::Idle);
  st = w.step(0xFFFFF000u + 15000u);
  CHECK(st.kind == K::Send);
  CHECK(w.step(0xFFFFF000u + 15000u + 19999u).kind == K::Idle);
  CHECK(w.step(0xFFFFF000u + 15000u + 20000u).kind == K::TimedOut);
  // No targets: a round that is done at once.
  HistorySeeder none(0, t);
  none.set_connected(true, 0);
  CHECK(none.step(15000).kind == K::Done);
  // SeedHold (D-086): held from boot; ends when the first round is over, or kSeedHoldMs after the
  // API first connected, whichever comes first; reports the end once; never holds again.
  {
    SeedHold off(false);
    CHECK(!off.holding() && !off.update(true, false, 0));
    SeedHold h(true);
    CHECK(h.holding());
    CHECK(!h.update(false, false, 0xFFFFF000u));  // not connected: no clock runs
    CHECK(!h.update(false, false, 0xFFFFF000u + kSeedHoldMs * 2));
    CHECK(h.holding());
    CHECK(!h.update(true, false, 0xFFFFFF00u));  // connected: the wait starts (and wraps)
    CHECK(!h.update(false, false, 0xFFFFFF00u + kSeedHoldMs - 1));  // a disconnect stops nothing
    CHECK(h.holding());
    CHECK(h.update(true, false, 0xFFFFFF00u + kSeedHoldMs));
    CHECK(!h.holding());
    CHECK(!h.update(true, false, 0xFFFFFF00u + kSeedHoldMs + 1));  // once
    SeedHold r(true);
    CHECK(!r.update(true, false, 1000));
    CHECK(r.update(true, true, 5000));  // the first round is over
    CHECK(!r.holding());
    CHECK(!r.update(true, false, 6000));
  }
  std::printf("seed checks done, %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_history_seed_request_reply_and_sequencing(tmp_path):
    core = _core_sources()
    (tmp_path / "seed_test.cpp").write_text(SEED_TEST)
    out = _build_and_run(
        tmp_path,
        [str(tmp_path / "seed_test.cpp"), str(COMPONENT / "history_seed.cpp"),
         str(COMPONENT / "readings_ingest.cpp"), *core],
        [COMPONENT, REPO / "core" / "include"],
    )
    assert "0 failures" in out


def _seed_template() -> str:
    """kSeedResponseTemplate as the compiler sees it: the header's adjacent string literals."""
    import re

    header = (COMPONENT / "history_seed.h").read_text(encoding="utf-8")
    m = re.search(r"kSeedResponseTemplate\s*=\s*((?:\s*\"(?:[^\"\\]|\\.)*\")+)\s*;", header)
    assert m, "kSeedResponseTemplate not found in history_seed.h"
    return "".join(bytes(s, "utf-8").decode("unicode_escape") for s in re.findall(r"\"((?:[^\"\\]|\\.)*)\"", m.group(1)))


def _render_like_home_assistant(template: str, response: dict) -> object:
    """Renders as Home Assistant 2026.11.3's ESPHome integration does (manager.py,
    _handle_service_call_with_response: Template(...).async_render(variables={"response": ...},
    strict=True)): Jinja2 3.1.6 (HA's pin) in an immutable sandbox with StrictUndefined, with
    HA's as_timestamp, then HA's result parsing (a Python literal becomes that value, anything
    else stays a string)."""
    import ast
    from datetime import datetime

    from jinja2 import StrictUndefined
    from jinja2.sandbox import ImmutableSandboxedEnvironment

    def as_timestamp(value):
        return datetime.fromisoformat(value).timestamp()

    env = ImmutableSandboxedEnvironment(undefined=StrictUndefined)
    env.globals["as_timestamp"] = as_timestamp
    env.filters["as_timestamp"] = as_timestamp
    out = env.from_string(template).render(response=response)
    try:
        return ast.literal_eval(out)
    except (ValueError, SyntaxError):
        return out


def _hour_rows(count: int, first_start: int) -> list[dict]:
    """Rows as recorder.get_statistics builds them (HA 2026.11.3, recorder/services.py: "start"
    and "end" as ISO strings, "mean" only when not None)."""
    from datetime import datetime, timezone

    return [{"start": datetime.fromtimestamp(first_start + 3600 * k, timezone.utc).isoformat(),
             "end": datetime.fromtimestamp(first_start + 3600 * (k + 1), timezone.utc).isoformat(),
             "mean": 30.0 + k / 8} for k in range(count)]


# For a fictional entity; the second hour has no mean (a sensor unavailable all hour).
SEED_RESPONSE = {
    "statistics": {
        "sensor.example_basil_moisture": [
            {"start": "2026-01-15T06:00:00+00:00", "end": "2026-01-15T07:00:00+00:00", "mean": 31.25},
            {"start": "2026-01-15T07:00:00+00:00", "end": "2026-01-15T08:00:00+00:00"},
            {"start": "2026-01-15T08:00:00+00:00", "end": "2026-01-15T09:00:00+00:00", "mean": 30.123456},
        ]
    }
}

PARSE_MAIN = r"""
#include <cstdio>
#include <string>
#include "history_seed.h"
using namespace esphome::hearthmap_panel;
int main(int argc, char** argv) {
  if (argc < 2) return 2;
  std::FILE* f = std::fopen(argv[1], "rb");
  if (f == nullptr) return 2;
  std::string text;
  for (int c; (c = std::fgetc(f)) != EOF;) text.push_back(static_cast<char>(c));
  std::fclose(f);
  int n = 0;
  const SeedParse p = parse_seed_reply(text, [&](const SeedRow&) { ++n; });
  std::printf("%d %d %.*s\n", p.ok ? 1 : 0, n, static_cast<int>(p.entity.size()), p.entity.data());
  return 0;
}
"""


def _parse_on_device(tmp_path: Path, text: str) -> str:
    """The device's parser, compiled on the host, run over `text`."""
    exe = tmp_path / "parse"
    if not exe.exists():
        (tmp_path / "parse.cpp").write_text(PARSE_MAIN)
        build = subprocess.run(
            [_cxx(), *FLAGS, f"-I{COMPONENT}", f"-I{REPO / 'core' / 'include'}",
             str(tmp_path / "parse.cpp"), str(COMPONENT / "history_seed.cpp"),
             str(COMPONENT / "readings_ingest.cpp"), *_core_sources(), "-o", str(exe)],
            capture_output=True, text=True)
        assert build.returncode == 0, build.stderr[-4000:]
    (tmp_path / "reply.txt").write_text(text, encoding="utf-8")
    run = subprocess.run([str(exe), str(tmp_path / "reply.txt")], capture_output=True, text=True,
                         timeout=60)
    assert run.returncode == 0, run.stderr
    return run.stdout.strip()


def test_seed_response_template_renders_what_the_parser_reads(tmp_path):
    template = _seed_template()
    out = _render_like_home_assistant(template, SEED_RESPONSE)
    assert out == "hm1 sensor.example_basil_moisture 1768456800:31.25 1768464000:30.123"
    assert _parse_on_device(tmp_path, out) == "1 2 sensor.example_basil_moisture"
    # No statistics for the entity (no state_class, or never recorded): well formed and empty.
    assert _render_like_home_assistant(template, {"statistics": {}}) == "hm1"
    assert _parse_on_device(tmp_path, "hm1") == "1 0"


def test_seed_response_template_keeps_only_the_newest_rows(tmp_path):
    # A clock off by months could make Home Assistant return thousands of hours. The request has
    # an end_time, and the template keeps only the newest kSeedTemplateRows rows, so the reply
    # stays far below ESPHome's 32 KiB message limit whatever Home Assistant returns.
    import re

    header = (COMPONENT / "history_seed.h").read_text(encoding="utf-8")
    keep = int(re.search(r"kSeedTemplateRows\s*=\s*(\d+)", header).group(1))
    assert 169 <= keep <= 200  # a week of hours (168) plus the extra hour, with little spare
    assert f"rows[-{keep}:]" in _seed_template()  # the template slices by the same number
    first = 1767225600  # 2026-01-01T00:00:00Z
    out = _render_like_home_assistant(
        _seed_template(), {"statistics": {"sensor.example_basil_moisture": _hour_rows(5000, first)}})
    tokens = out.split(" ")
    assert tokens[:2] == ["hm1", "sensor.example_basil_moisture"]
    assert len(tokens) - 2 == keep
    assert tokens[2].startswith(f"{first + 3600 * (5000 - keep)}:")  # the newest ones
    assert len(out.encode()) < 8 * 1024
    assert _parse_on_device(tmp_path, out) == f"1 {keep} sensor.example_basil_moisture"


THEME_PIPELINE_TEST = r"""
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker_thread.h"
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
using ui::theme::ThemeId;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Rig {
  hearthmap_gen::GeneratedConfigSource source;
  std::unique_ptr<Pipeline> p;
  std::vector<std::vector<Rgb565>> bufs;
  std::atomic<std::uint32_t> hooked{0};
  std::atomic<bool> hold{false}, held{false};
  std::atomic<bool> returned{false};  ///< a held hook call has left the hold and returned
  std::thread::id main_id = std::this_thread::get_id();
  /// Boots until `stop_in_prepare` colour tables are built (-1: to Ready).
  Rig(ui::Worker* worker, const Palette& palette, int stop_in_prepare = -1) {
    Pipeline::Builder builder;
    builder.steps = source.build_steps();
    builder.step = [this](Config& c, std::size_t k) { source.build_step(c, k); };
    p = std::make_unique<Pipeline>(builder, palette);
    while (p->stage() != Pipeline::Stage::Ready && p->stage() != Pipeline::Stage::Refused) {
      if (p->stage() == Pipeline::Stage::Prepare && p->stage_done() == stop_in_prepare) return;
      p->boot_step(4);
    }
    finish(worker);
  }
  void boot_rest(ui::Worker* worker) {
    while (p->stage() != Pipeline::Stage::Ready && p->stage() != Pipeline::Stage::Refused) p->boot_step(4);
    finish(worker);
  }
  void finish(ui::Worker* worker) {
    const std::size_t n = p->rasterizer().pixel_count();
    bufs.assign(5, std::vector<Rgb565>(n, 0));
    std::vector<Rgb565*> ptrs;
    for (auto& b : bufs) ptrs.push_back(b.data());
    p->set_heat_buffers(ptrs);
    p->set_heat_refresh_interval_ms(15000);
    p->set_worker(worker);
    p->set_row_hook([this](Rgb565*, std::int32_t, std::int32_t, std::int32_t) {
      hooked.fetch_add(1);
      if (hold.load() && std::this_thread::get_id() != main_id) {
        held.store(true);
        while (hold.load()) std::this_thread::yield();
        returned.store(true);
      }
      return true;
    }, [] { return true; });
  }
  int drain(std::uint32_t mono) {
    int published = 0, calls = 0;
    for (;;) {
      const bool idle = p->heat_step(1, mono);
      ++calls;
      published += p->take_published() ? 1 : 0;
      if (idle && !p->heat_in_flight()) break;
      if (calls > 50000000) { std::printf("NEVER SETTLED\n"); break; }
      std::this_thread::yield();
    }
    return published;
  }
  std::vector<Rgb565> front() const {
    const Rgb565* f = p->front();
    return std::vector<Rgb565>(f, f + p->rasterizer().pixel_count());
  }
};

int main() {
  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 20.0 + double(i % 5) * 1.7; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  CHECK(ui::theme::current().id == ThemeId::Dark);
  // References: each theme's humidity image from a fresh, inline pipeline.
  std::vector<Rgb565> dark_ref, light_ref;
  UiState hum;
  {
    Rig ref(nullptr, ui::theme::kDark.heat_palette);
    hum = initial_ui_state(ref.p->config());
    hum.active_layer = Layer::Humidity;
    ref.p->update(rs, 1000, hum, 0);
    ref.drain(0);
    dark_ref = ref.front();
  }
  CHECK(ui::theme::select(ThemeId::Light));
  {
    Rig ref(nullptr, ui::theme::kLight.heat_palette);
    ref.p->update(rs, 1000, hum, 0);
    ref.drain(0);
    light_ref = ref.front();
  }
  CHECK(ui::theme::select(ThemeId::Dark));
  CHECK(dark_ref != light_ref);  // the two palettes really draw differently

  ui::ThreadWorker worker;
  Rig rig(&worker, ui::theme::kDark.heat_palette);
  UiState temp = hum;
  temp.active_layer = Layer::Temperature;
  rig.p->update(rs, 1000, temp, 0);
  CHECK(rig.drain(0) == 1);
  CHECK(!rig.p->heat_behind());

  // 1. quiesce() with a rebuild held mid-way on the worker: it is cancelled and waited for, and
  //    afterwards nothing of it runs (the hook is never called again) until the next heat_step().
  rig.hold.store(true);
  rig.p->update(rs, 1000, hum, 2000);
  (void)rig.p->heat_step(1, 2000);  // handed over
  while (!rig.held.load()) std::this_thread::yield();
  CHECK(rig.p->heat_in_flight());
  const std::uint32_t cancelled = worker.stats().cancelled;
  // The hook is released from another thread while quiesce() waits, and what is checked is the
  // state at the moment quiesce() returns, before that thread is joined: the hook must already
  // have returned (this is what lets apply_theme_() destroy the Screen whose bake it reads). A
  // quiesce() that did not wait returns while the hook is still held: `returned` is false.
  std::atomic<bool> released{false};
  std::thread release([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    released.store(true);
    rig.hold.store(false);
  });
  rig.p->quiesce();
  const bool hook_returned = rig.returned.load();
  const bool was_released = released.load();
  release.join();
  CHECK(was_released);   // quiesce() really waited for the release
  CHECK(hook_returned);  // and returned only once the hook had
  CHECK(!rig.p->heat_in_flight());
  CHECK(worker.poll(ui::WorkLane::Heat) == ui::Worker::Poll::Idle);
  CHECK(worker.stats().cancelled == cancelled + 1);
  const std::uint32_t hooked = rig.hooked.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(rig.hooked.load() == hooked);

  // 2. set_palette(): every kept image forgotten (the map is behind until it is drawn again), the
  //    shown layer's rebuilt at the next update() without waiting for the refresh interval, in
  //    the new colours: exactly a fresh light pipeline's.
  CHECK(ui::theme::select(ThemeId::Light));
  rig.p->set_palette(ui::theme::kLight.heat_palette);
  CHECK(rig.p->heat_behind());
  CHECK(rig.p->cached_layers() == 0);
  CHECK(!rig.p->take_published());
  rig.p->update(rs, 1000, hum, 2001);
  CHECK(rig.p->heat_in_flight());
  CHECK(rig.drain(2001) == 1);
  CHECK(!rig.p->heat_behind());
  CHECK(rig.front() == light_ref);
  // And the temperature layer, kept before, is drawn again too (not shown from the dark copy).
  rig.p->update(rs, 1000, temp, 2002);
  CHECK(rig.p->heat_behind());

  // 3. Mid-boot: two colour tables built in dark, then the palette changes; the rest are built
  //    from the new one and the image is exactly a fresh light pipeline's.
  {
    Rig mid(nullptr, ui::theme::kDark.heat_palette, 2);
    CHECK(mid.p->stage() == Pipeline::Stage::Prepare);
    CHECK(mid.p->stage_done() == 2);
    mid.p->set_palette(ui::theme::kLight.heat_palette);
    mid.boot_rest(nullptr);
    mid.p->update(rs, 1000, hum, 0);
    mid.drain(0);
    CHECK(mid.front() == light_ref);
  }
  CHECK(ui::theme::select(ThemeId::Dark));
  std::printf("theme pipeline: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_a_theme_switch_quiesces_the_heat_job_and_redraws_in_the_new_palette(gen, schema, example, tmp_path):
    """D-084: quiesce() takes a rebuild back from the worker thread and nothing of it runs after;
    set_palette() forgets every kept image and redraws in the new colours, pixel for pixel a fresh
    pipeline's, also when it lands mid-boot."""
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(THEME_PIPELINE_TEST)
    sources = [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
               str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"),
               str(REPO / "ui_lvgl/src/theme.cpp"), str(REPO / "ui_lvgl/src/worker.cpp"),
               str(REPO / "ui_lvgl/src/memory.cpp"), *core]
    exe = tmp_path / "t"
    extra = ["-fsanitize=thread", "-g"] if os.environ.get("HEARTHMAP_TSAN") == "1" else []
    cmd = [_cxx(), *FLAGS, "-O1", "-pthread", *extra, f"-I{tmp_path}", f"-I{COMPONENT}",
           f"-I{REPO / 'core/include'}", f"-I{REPO / 'ui_lvgl/include'}", *sources, "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-4000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300,
                         env={**os.environ, "TSAN_OPTIONS": "halt_on_error=1"})
    assert run.returncode == 0, run.stdout[-4000:] + run.stderr[-4000:]
    assert "0 failures" in run.stdout, run.stdout


THEME_FOLLOW_TEST = r"""
#include <cstdio>
#include "theme_follow.h"
using esphome::hearthmap_panel::ThemeFollower;
using esphome::hearthmap_panel::ThemeMode;
using hearthmap::ui::theme::ThemeId;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main() {
  // auto: dark until a state is understood (never received: dark).
  ThemeFollower f(ThemeMode::Auto);
  CHECK(f.mode() == ThemeMode::Auto);
  CHECK(f.wanted() == ThemeId::Dark);
  CHECK(!f.heard());
  // Not understood before any sun state: still dark, still nothing heard.
  CHECK(!f.on_state("unavailable"));
  CHECK(!f.on_state("unknown"));
  CHECK(f.wanted() == ThemeId::Dark && !f.heard());
  CHECK(f.on_state("above_horizon"));
  CHECK(f.wanted() == ThemeId::Light && f.heard());
  // unavailable / unknown / anything else keep the last theme.
  for (const char* s : {"unavailable", "unknown", "", "Above_Horizon", "above_horizon ", "on", "day"}) {
    CHECK(!f.on_state(s));
    CHECK(f.wanted() == ThemeId::Light);
  }
  CHECK(f.on_state("below_horizon"));
  CHECK(f.wanted() == ThemeId::Dark);
  CHECK(!f.on_state("unavailable"));
  CHECK(f.wanted() == ThemeId::Dark);
  CHECK(f.on_state("above_horizon"));
  CHECK(f.wanted() == ThemeId::Light);
  // Fixed modes ignore the entity.
  ThemeFollower dark(ThemeMode::Dark), light(ThemeMode::Light), def;
  CHECK(def.mode() == ThemeMode::Dark && def.wanted() == ThemeId::Dark);
  dark.on_state("above_horizon");
  light.on_state("below_horizon");
  CHECK(dark.wanted() == ThemeId::Dark);
  CHECK(light.wanted() == ThemeId::Light);
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_theme_follows_the_sun_entity(tmp_path):
    """D-084: above_horizon is light, below_horizon dark; unavailable, unknown and anything else
    keep the last theme; dark before any state; fixed modes ignore the entity."""
    (tmp_path / "follow_test.cpp").write_text(THEME_FOLLOW_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "follow_test.cpp")],
                         [COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"])
    assert "0 failures" in out, out


LOCAL_OFFSET_TEST = r"""
#include <cstdio>
#include <ctime>
#include "hearthmap/mornings.h"
#include "local_offset.h"
using namespace esphome::hearthmap_panel;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
// The fields a zone gives at instant t (what ESPTime::from_epoch_local() fills on the panel),
// computed here with the C library's UTC breakdown of t + offset.
static int offset_via_fields(long long t, int offset) {
  std::time_t shifted = static_cast<std::time_t>(t + offset);
  std::tm f{};
  gmtime_r(&shifted, &f);
  return utc_offset_from_local_fields(t, f.tm_year + 1900, f.tm_mon + 1, f.tm_mday, f.tm_hour,
                                      f.tm_min, f.tm_sec);
}
int main() {
  CHECK(days_from_civil(1970, 1, 1) == 0);
  CHECK(days_from_civil(2000, 3, 1) == 11017);
  CHECK(days_from_civil(2026, 1, 15) == 20468);
  CHECK(days_from_civil(1969, 12, 31) == -1);
  // Every offset a real zone uses, across a leap day and a year end, comes back exactly.
  for (long long t : {1768435200LL, 1772236800LL, 1798675199LL, 951782400LL}) {
    for (int off : {0, 3600, -18000, 19800, 20700, 36000, 39600, 46800, 50400, -43200}) {
      CHECK(offset_via_fields(t, off) == off);
    }
  }
  // Out-of-range fields give 0, never a guess.
  CHECK(utc_offset_from_local_fields(0, 1970, 13, 1, 0, 0, 0) == 0);
  CHECK(utc_offset_from_local_fields(0, 1970, 1, 1, 24, 0, 0) == 0);
  CHECK(utc_offset_from_local_fields(0, 1971, 1, 1, 0, 0, 0) == 0);  // a year away: broken
  // Through core's morning_windows(): a zone at +10 h puts last night's 03:00 at 17:00 UTC.
  const long long now = 1768435200LL + 22 * 3600;  // 08:00 local on the 16th
  const hearthmap::MorningWindows m = hearthmap::morning_windows(
      now, [](hearthmap::Timestamp t) { return offset_via_fields(t, 36000); });
  CHECK(m.count == 2);
  CHECK(m.windows[0].start == 1768435200LL + 17 * 3600);
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_local_offset_from_the_zone_fields(tmp_path):
    """D-086: the panel's time zone reaches core's morning windows as an offset computed from the
    local fields ESPHome gives for an instant; every real offset round-trips, nonsense gives 0."""
    (tmp_path / "offset_test.cpp").write_text(LOCAL_OFFSET_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "offset_test.cpp")],
                         [COMPONENT, REPO / "core/include"])
    assert "0 failures" in out, out


FEEDBACK_RECORD_TEST = r"""
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "feedback_record.h"
#include "hearthmap/view_model.h"
using namespace hearthmap;
using esphome::hearthmap_panel::FeedbackStamp;
using esphome::hearthmap_panel::format_feedback_record;
using esphome::hearthmap_panel::kFeedbackRecordCapacity;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
static const std::string kLongId = "p" + std::string(47, 'x');  // the schema's longest id: 48
constexpr Timestamp kNow = 1768489200;  // 2026-01-15T15:00:00Z
int main() {
  Config c;
  c.rooms.push_back(Room{"kitchen", "Kitchen", {{0, 0}, {1, 0}, {1, 1}}, false});
  Pin pot;
  pot.id = kLongId;
  pot.name = "Pot";
  pot.kind = PinKind::Plant;
  pot.room_id = "kitchen";
  pot.position = {0.5, 0.5};
  pot.entities.push_back({Role::Moisture, "sensor.example_pot"});
  pot.calibration = Calibration{0.0, 100.0, std::nullopt, std::nullopt};
  c.pins.push_back(pot);
  Pin clim;
  clim.id = "clim";
  clim.name = "Clim";
  clim.kind = PinKind::Temperature;
  clim.room_id = "kitchen";
  clim.position = {0.4, 0.4};
  clim.entities.push_back({Role::Temperature, "sensor.example_t"});
  c.pins.push_back(clim);
  // A week of 55 % in the ring, then 18 % live: last night's plateau is 55 %.
  std::vector<HistoryCode> storage(HistoryRing::storage_size(kDefaultHistoryBuckets));
  History h;
  history_series(c, h.series);
  h.series[0].ring = HistoryRing(storage.data(), kDefaultHistoryBuckets, kDefaultHistoryBucketSeconds);
  for (Timestamp t = kNow - 3 * 86400; t < kNow - kNow % 1800; t += 1800) h.series[0].ring.observe(t, 0.55);
  h.series[0].ring.observe(kNow, 0.18);
  Readings r;
  r.by_entity["sensor.example_pot"] = Reading{ReadingState::Value, 18.0, "%", kNow};
  r.by_entity["sensor.example_t"] = Reading{ReadingState::Value, 21.0, "C", kNow};
  HistorySource src;
  src.history = &h;
  src.mornings = morning_windows_fixed(kNow, 0);
  UiState ui{Layer::Soil, kLongId};
  char out[kFeedbackRecordCapacity];
  // Press 7 since boot 0x0badf00d, at 15:00:00 local.
  FeedbackStamp stamp{7, "2026-01-15T15:00:00", 0x0badf00dU};
  const std::string head = "pin=" + kLongId + ";seq=7;at=2026-01-15T15:00:00;boot=0badf00d";
  auto record = [&](SoilRule rule, std::size_t pin) {
    c.soil.rule = rule;
    ViewModel vm;
    build_view_model(c, r, kNow, ui, vm, src);
    const std::size_t n = format_feedback_record(c, vm, pin, stamp, out, sizeof out);
    CHECK(n == std::strlen(out));
    return std::string(out);
  };
  const std::string plateau = record(SoilRule::Plateau, 0);
  std::printf("%s (%zu)\n", plateau.c_str(), plateau.size());
  CHECK(plateau == head +
                       ";rule=plateau-1;verdict=ok;e=55;now=18;p=55;happy_min=40;soon=30;dry=10;watered=0");
  CHECK(plateau.size() < 255);  // Home Assistant's state limit, with the longest id
  CHECK(record(SoilRule::Raw, 0) ==
        head + ";rule=raw;verdict=soon;e=18;now=18;p=-;happy_min=40;soon=30;dry=10;watered=0");
  r.by_entity["sensor.example_pot"].value = 4.0;
  CHECK(record(SoilRule::Raw, 0).find(";verdict=now;e=4;") != std::string::npos);
  // History still arriving after a reboot (no plateau yet): the dry verdict is held, and says so.
  r.by_entity["sensor.example_pot"].value = 18.0;
  h.series[0].pending = true;
  src.mornings = MorningWindows{};
  CHECK(record(SoilRule::Plateau, 0).find(";verdict=held;e=18;now=18;p=-;") != std::string::npos);
  h.series[0].pending = false;
  CHECK(record(SoilRule::Plateau, 0).find(";verdict=soon;e=18;now=18;p=-;") != std::string::npos);
  src.mornings = morning_windows_fixed(kNow, 0);
  r.by_entity["sensor.example_pot"].state = ReadingState::Unavailable;
  CHECK(record(SoilRule::Plateau, 0) ==
        head + ";rule=plateau-1;verdict=stale;e=-;now=-;p=55;happy_min=40;soon=30;dry=10;watered=0");
  // Too old (the value still there, raw): stale all the same, nothing of the value shown.
  r.by_entity["sensor.example_pot"] = Reading{ReadingState::Value, 18.0, "%", kNow - 4 * 3600};
  CHECK(record(SoilRule::Plateau, 0) ==
        head + ";rule=plateau-1;verdict=stale;e=-;now=-;p=55;happy_min=40;soon=30;dry=10;watered=0");
  CHECK(record(SoilRule::Raw, 0).find(";verdict=stale;e=-;now=-;p=-;") != std::string::npos);
  r.by_entity["sensor.example_pot"].last_updated = kNow;
  // The widest record any pin can make stays well under the limit: every field at its widest.
  c.layers[index_of(Layer::Soil)].enabled = false;
  r.by_entity["sensor.example_pot"].state = ReadingState::Value;
  r.by_entity["sensor.example_pot"].value = 100.0;
  const std::string widest = record(SoilRule::Plateau, 0);
  CHECK(widest.find(";verdict=unjudged;e=100;now=100;") != std::string::npos);
  stamp = FeedbackStamp{4294967295U, "2026-01-15T15:00:00", 0xffffffffU};  // every stamp at its widest
  const std::string widest_stamped = record(SoilRule::Plateau, 0);
  std::printf("widest %zu\n", widest_stamped.size());
  CHECK(widest_stamped.find(";seq=4294967295;at=2026-01-15T15:00:00;boot=ffffffff;") != std::string::npos);
  CHECK(widest_stamped.size() < 220);
  // Two presses with the same readings differ in seq (Home Assistant records a text state only when
  // it changes), and a clock not yet valid writes "-", never a made-up time.
  stamp = FeedbackStamp{8, nullptr, 0x0badf00dU};
  const std::string later = record(SoilRule::Plateau, 0);
  CHECK(later.find(";seq=8;at=-;boot=0badf00d;") != std::string::npos);
  CHECK(later != widest_stamped);
  stamp = FeedbackStamp{9, "", 1};
  CHECK(record(SoilRule::Plateau, 0).find(";seq=9;at=-;boot=00000001;") != std::string::npos);
  stamp = FeedbackStamp{9, "2026-01-15T15:00:00 and then some", 1};  // never longer than a time
  CHECK(record(SoilRule::Plateau, 0).find(";at=2026-01-15T15:00:00;boot=") != std::string::npos);
  // A climate pin records nothing; a buffer too small for the record gives nothing partial.
  CHECK(record(SoilRule::Plateau, 1).empty());
  ViewModel vm;
  build_view_model(c, r, kNow, ui, vm, src);
  char small[40];
  CHECK(format_feedback_record(c, vm, 0, stamp, small, sizeof small) == 0 && small[0] == '\0');
  std::printf("%d failures\n", failures);
  return failures;
}
"""


def test_feedback_record_format_and_bound(tmp_path):
    """D-086: the record a committed press sends to the detail text sensor, exactly, for the
    plateau and raw rules and a stale reading, and under Home Assistant's 255 characters with the
    schema's longest pin id; climate pins and short buffers give nothing."""
    core = _core_sources()
    (tmp_path / "record_test.cpp").write_text(FEEDBACK_RECORD_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "record_test.cpp"), *core],
                         [COMPONENT, REPO / "core/include"])
    assert "0 failures" in out, out


THEME_SWITCH_TEST = r"""
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/theme.h"
#include "hearthmap/ui/worker_thread.h"
#include "hearthmap_gen/generated_config.h"
#include "panel_pipeline.h"
#include "theme_switch.h"
using namespace hearthmap;
using Pipeline = hearthmap_device::PanelPipeline;
using ui::theme::ThemeId;
namespace panel = esphome::hearthmap_panel;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr std::uint16_t kLive = 0x1234, kFreed = 0xDEAD;
constexpr std::size_t kPieces = 4, kFrames = 2, kSide = 8, kFramePx = kSide * kSide;
constexpr std::size_t kBootBudget = 5U * 1024U * 1024U + 123U;  // the figure set at boot

std::uint32_t now_ms() {
  static const auto t0 = std::chrono::steady_clock::now();
  return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - t0).count());
}

template <class F> bool wait_for(F done, int ms = 5000) {
  const std::uint32_t end = now_ms() + static_cast<std::uint32_t>(ms);
  while (!done()) {
    if (now_ms() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

/// The panel's bus lock is a recursive mutex (presenter_task.h).
struct MutexLock final : ui::BusLock {
  std::recursive_mutex m;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
};

/// Counts pushes; those made in the gap (from step 2's start until the new Screen is being made)
/// and those of a freed Screen's pixels are what a switch must never cause.
struct Recorder final : ui::Presenter {
  std::atomic<std::uint32_t> pushes{0}, in_gap{0}, freed{0};
  std::atomic<bool> gap{false};
  bool present(int, int, const ui::View565& t) override {
    pushes.fetch_add(1);
    if (gap.load()) in_gap.fetch_add(1);
    if (t.px != nullptr && t.px[0] == kFreed) freed.fetch_add(1);
    return true;
  }
};

struct World {
  MutexLock lock;
  ui::PresentTable table{lock};
  Recorder rec;
  /// One pixel arena per Screen made, never freed: a destroyed Screen poisons its own.
  std::vector<std::vector<std::uint16_t>> arenas =
      std::vector<std::vector<std::uint16_t>>(8, std::vector<std::uint16_t>(kPieces * kFrames * kFramePx, 0));
  int made = 0;
  std::vector<std::string> events;  // the main thread's
  std::size_t budget_seen = 0;
  ThemeId theme_at_make = ThemeId::Dark;
  int live_at_make = -1;
  int destroyed_with_hook_in = 0, destroyed_with_heat_out = 0;
  std::atomic<int> in_hook{0};
  std::atomic<bool> hold{false}, held{false};
  Pipeline* pipeline = nullptr;
};

std::size_t admitted(const ui::PresentTable& t) {
  std::size_t n = 0;
  for (std::size_t i = 0; i < t.slots(); ++i) n += t.published(i) ? 1U : 0U;
  return n;
}

/// The Screen's stand-in: counts itself as a Screen (so select() is refused while it lives),
/// admits pieces that play frames from its arena, and on destruction poisons the arena WITHOUT
/// revoking anything: the switch's own step 1 is all that stands between the player and the
/// freed pixels here (the real Screen also revokes as it goes: a second guard).
struct FakeScreen {
  World& w;
  int id;
  FakeScreen(World& world, std::size_t budget) : w(world), id(world.made++) {
    w.events.push_back("make");
    w.rec.gap.store(false);
    w.budget_seen = budget;
    w.theme_at_make = ui::theme::current().id;
    w.live_at_make = ui::theme::live_screens();
    ui::theme::detail::screen_born();
    std::vector<std::uint16_t>& a = w.arenas[static_cast<std::size_t>(id)];
    for (auto& px : a) px = kLive;
    if (!w.table.reserve(kPieces, kPieces)) return;
    for (std::size_t k = 0; k < kPieces; ++k) {
      ui::AnimPiece p;
      p.x = static_cast<std::int32_t>(k * 20); p.y = 0;
      p.w = p.h = static_cast<std::int32_t>(kSide);
      p.px = a.data() + k * kFrames * kFramePx;
      p.stride = static_cast<std::int32_t>(kSide);
      p.frame_px = kFramePx;
      p.count = kFrames;
      p.frame_ms = 10;
      p.cycle_ms = 20;
      w.table.publish(k, p);
    }
  }
  ~FakeScreen() {
    w.events.push_back("destroy");
    if (w.in_hook.load() != 0) ++w.destroyed_with_hook_in;
    if (w.pipeline->heat_in_flight()) ++w.destroyed_with_heat_out;
    for (auto& px : w.arenas[static_cast<std::size_t>(id)]) px = kFreed;
    ui::theme::detail::screen_died();
  }
};

/// The real pipeline, its two calls logged.
struct Logged {
  World& w;
  Pipeline& p;
  bool table_empty_at_quiesce = false;
  void quiesce() {
    w.events.push_back("quiesce");
    w.rec.gap.store(true);
    table_empty_at_quiesce = admitted(w.table) == 0;
    p.quiesce();
  }
  void set_palette(const Palette& palette) {
    w.events.push_back("palette");
    p.set_palette(palette);
  }
};

int main() {
  CHECK(ui::theme::current().id == ThemeId::Dark);
  Readings rs;
  for (std::size_t i = 0; i < hearthmap_gen::kSubscribedEntityCount; ++i) {
    Reading r; r.state = ReadingState::Value; r.value = 20.0 + double(i % 5) * 1.7; r.last_updated = 1000;
    rs.by_entity.emplace(hearthmap_gen::kSubscribedEntities[i].entity_id, r);
  }
  World w;
  ui::ThreadWorker worker;
  hearthmap_gen::GeneratedConfigSource source;
  Pipeline::Builder builder;
  builder.steps = source.build_steps();
  builder.step = [&source](Config& c, std::size_t k) { source.build_step(c, k); };
  Pipeline p(builder, ui::theme::current().heat_palette);
  w.pipeline = &p;
  while (p.stage() != Pipeline::Stage::Ready && p.stage() != Pipeline::Stage::Refused) p.boot_step(4);
  CHECK(p.stage() == Pipeline::Stage::Ready);
  std::vector<std::vector<Rgb565>> bufs(5, std::vector<Rgb565>(p.rasterizer().pixel_count(), 0));
  std::vector<Rgb565*> ptrs;
  for (auto& b : bufs) ptrs.push_back(b.data());
  p.set_heat_buffers(ptrs);
  p.set_heat_refresh_interval_ms(15000);
  p.set_worker(&worker);
  const std::thread::id main_id = std::this_thread::get_id();
  p.set_row_hook([&w, main_id](Rgb565*, std::int32_t, std::int32_t, std::int32_t) {
    w.in_hook.fetch_add(1);
    if (w.hold.load() && std::this_thread::get_id() != main_id) {
      w.held.store(true);
      while (w.hold.load()) std::this_thread::yield();
    }
    w.in_hook.fetch_sub(1);
    return true;
  }, [] { return true; });
  auto drain = [&p](std::uint32_t mono) {
    int published = 0;
    for (int calls = 0; calls < 50000000; ++calls) {
      const bool idle = p.heat_step(1, mono);
      published += p.take_published() ? 1 : 0;
      if (idle && !p.heat_in_flight()) break;
      std::this_thread::yield();
    }
    return published;
  };

  // Boot: the first Screen (dark), then the player over its table on its own thread, as the
  // presenter task runs it.
  std::unique_ptr<FakeScreen> screen = std::make_unique<FakeScreen>(w, kBootBudget);
  ui::FramePlayer player(w.table, w.rec);
  CHECK(player.ok());
  std::atomic<bool> stop{false};
  std::thread presenter([&] {
    while (!stop.load()) {
      player.tick(now_ms());
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  UiState temp = initial_ui_state(p.config());
  temp.active_layer = Layer::Temperature;
  UiState hum = temp;
  hum.active_layer = Layer::Humidity;
  p.update(rs, 1000, temp, 0);
  CHECK(drain(0) == 1);
  // Positive control: the player is pushing the first Screen's pieces.
  CHECK(wait_for([&] { return w.rec.pushes.load() > 8; }));

  // A heat rebuild held mid-way on the worker, released from another thread while the switch
  // waits for it.
  w.hold.store(true);
  p.update(rs, 1000, hum, 2000);
  (void)p.heat_step(1, 2000);
  CHECK(wait_for([&] { return w.held.load(); }));
  CHECK(p.heat_in_flight());
  std::thread release([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    w.hold.store(false);
  });
  w.events.clear();
  Logged logged{w, p};
  const bool selected = panel::rebuild_in_theme(
      ThemeId::Light, &w.table, logged, screen, kBootBudget,
      [&w](std::size_t budget) { return std::make_unique<FakeScreen>(w, budget); },
      [&w](ThemeId id) { w.events.push_back("select"); return ui::theme::select(id); });
  release.join();

  // The order, and each step's effect.
  const std::vector<std::string> order{"quiesce", "destroy", "select", "palette", "make"};
  CHECK(w.events == order);
  if (w.events != order) {
    for (const auto& e : w.events) std::printf("  event %s\n", e.c_str());
  }
  CHECK(logged.table_empty_at_quiesce);  // 1 before 2: nothing admitted once step 1 returned
  CHECK(w.rec.in_gap.load() == 0);       // and nothing pushed from then until the new Screen
  CHECK(w.destroyed_with_hook_in == 0);  // 2 before 3: the hook had returned
  CHECK(w.destroyed_with_heat_out == 0); // and the job was collected
  CHECK(selected);                       // 3 before 4: select() was not refused
  CHECK(ui::theme::current().id == ThemeId::Light);
  CHECK(w.live_at_make == 0);            // the old Screen was gone before the new one was made
  CHECK(w.theme_at_make == ThemeId::Light);
  CHECK(w.budget_seen == kBootBudget);   // against the boot's sprite budget
  CHECK(w.made == 2);
  CHECK(p.heat_behind());                // set_palette(): every kept image forgotten
  CHECK(p.cached_layers() == 0);
  // The new Screen's pieces are pushed again; never a freed one's.
  const std::uint32_t after = w.rec.pushes.load();
  CHECK(wait_for([&] { return w.rec.pushes.load() > after + 8; }));
  CHECK(w.rec.freed.load() == 0);

  stop.store(true);
  presenter.join();
  screen.reset();
  CHECK(ui::theme::select(ThemeId::Dark));
  std::printf("theme switch: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_theme_switch_steps_with_a_presenter_and_worker_thread(gen, schema, example, tmp_path):
    """D-084: rebuild_in_theme(), the sequence apply_theme_() runs, with the real pipeline on a
    thread worker (a rebuild held mid-way), a real PresentTable and a FramePlayer pushing on its
    own thread: nothing admitted or pushed once step 1 returns, the heat job back before the Screen
    is destroyed, the old Screen gone before select(), select() taken, the new Screen built in the
    new theme with the boot's budget. HEARTHMAP_TSAN=1 builds it under ThreadSanitizer (CI's tsan
    job selects it by `worker_thread`)."""
    core = _core_sources()
    out = gen.emit_config_source(example, schema, "example.json")
    (tmp_path / "hearthmap_gen").mkdir()
    (tmp_path / "hearthmap_gen/generated_config.h").write_text(out.header)
    (tmp_path / "hearthmap_gen/generated_config.cpp").write_text(out.source)
    (tmp_path / "t.cpp").write_text(THEME_SWITCH_TEST)
    sources = [str(tmp_path / "t.cpp"), str(tmp_path / "hearthmap_gen/generated_config.cpp"),
               str(COMPONENT / "panel_pipeline.cpp"), str(REPO / "ui_lvgl/src/heat_image.cpp"),
               str(REPO / "ui_lvgl/src/theme.cpp"), str(REPO / "ui_lvgl/src/worker.cpp"),
               str(REPO / "ui_lvgl/src/memory.cpp"), str(REPO / "ui_lvgl/src/frame_player.cpp"), *core]
    exe = tmp_path / "t"
    extra = ["-fsanitize=thread", "-g"] if os.environ.get("HEARTHMAP_TSAN") == "1" else []
    cmd = [_cxx(), *FLAGS, "-O1", "-pthread", *extra, f"-I{tmp_path}", f"-I{COMPONENT}",
           f"-I{REPO / 'core/include'}", f"-I{REPO / 'ui_lvgl/include'}", *sources, "-o", str(exe)]
    build = subprocess.run(cmd, capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-4000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300,
                         env={**os.environ, "TSAN_OPTIONS": "halt_on_error=1"})
    assert run.returncode == 0, run.stdout[-4000:] + run.stderr[-4000:]
    assert "0 failures" in run.stdout, run.stdout


THEME_POLICY_TEST = r"""
#include <cstdio>
#include <memory>
#include "hearthmap/ui/theme.h"
#include "theme_switch.h"
using hearthmap::ui::theme::ThemeId;
namespace theme = hearthmap::ui::theme;
using Policy = esphome::hearthmap_panel::ThemeSwitchPolicy;
using Action = Policy::Action;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

/// What loop() drives: a Screen (counted as one), a pipeline that records its palette.
struct Panel {
  struct Screen {
    explicit Screen(Panel& p) : panel(p) {
      ++panel.built;
      panel.built_in = theme::current().id;
      theme::detail::screen_born();
    }
    ~Screen() { theme::detail::screen_died(); }
    Panel& panel;
  };
  struct Pipeline {
    const hearthmap::Palette* palette = &theme::kDark.heat_palette;
    void quiesce() {}
    void set_palette(const hearthmap::Palette& p) { palette = &p; }
  };
  Policy policy;
  Pipeline pipeline;
  std::unique_ptr<Screen> screen;
  int built = 0, rebuilds = 0, selects = 0, refusals_logged = 0;
  ThemeId built_in = ThemeId::Dark;
  bool refuse = false;  ///< the injected select() refuses
  std::uint32_t now = 0;  ///< the injected millisecond clock
  bool select_ok(ThemeId id) { return refuse ? false : theme::select(id); }
  /// One loop() pass, as HearthmapComponent::follow_theme_() runs it.
  void pass(ThemeId wanted) {
    const Action a = policy.decide(wanted, theme::current().id, screen != nullptr, now);
    if (a == Action::None) return;
    if (a == Action::Select) {
      ++selects;
      const bool selected = esphome::hearthmap_panel::select_before_screen(
          wanted, pipeline, [this](ThemeId id) { return select_ok(id); });
      if (policy.attempted(Action::Select, wanted, selected, now)) ++refusals_logged;
      return;
    }
    ++rebuilds;
    const bool selected = esphome::hearthmap_panel::rebuild_in_theme(
        wanted, nullptr, pipeline, screen, 1024,
        [this](std::size_t) { return std::make_unique<Screen>(*this); },
        [this](ThemeId id) { return select_ok(id); });
    if (policy.attempted(Action::Rebuild, wanted, selected, now)) ++refusals_logged;
  }
  /// The end of boot: the first Screen.
  void boot_done() { screen = std::make_unique<Screen>(*this); }
};

int main() {
  // M3: a refused select() is tried once, logged once, and not again until the wanted theme
  // changes; then it is tried again.
  {
    Panel p;
    p.screen = std::make_unique<Panel::Screen>(p);
    p.refuse = true;
    for (int i = 0; i < 100; ++i) p.pass(ThemeId::Light);
    CHECK(p.rebuilds == 1);
    CHECK(p.refusals_logged == 1);
    CHECK(theme::current().id == ThemeId::Dark);
    CHECK(p.built_in == ThemeId::Dark);  // rebuilt in the old colours
    // The wanted theme goes back to the current one (nothing to do), then to light again: one more
    // attempt, now taken.
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Dark);
    CHECK(p.rebuilds == 1);
    p.refuse = false;
    p.now += esphome::hearthmap_panel::kThemeRebuildIntervalMs;  // past the rate limit (L2)
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Light);
    CHECK(p.rebuilds == 2);
    CHECK(p.refusals_logged == 1);
    CHECK(theme::current().id == ThemeId::Light);
    CHECK(p.built_in == ThemeId::Light);
    CHECK(p.pipeline.palette == &theme::kLight.heat_palette);
    p.screen.reset();
    CHECK(theme::select(ThemeId::Dark));
  }
  // M4, the entity's state before the first Screen (booting): selected, the pipeline's palette
  // set, and the first Screen built light; never a dark one built and torn down.
  {
    Panel p;
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Light);  // booting: no Screen
    CHECK(p.selects == 1);
    CHECK(p.rebuilds == 0);
    CHECK(p.built == 0);
    CHECK(theme::current().id == ThemeId::Light);
    CHECK(p.pipeline.palette == &theme::kLight.heat_palette);
    p.boot_done();
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Light);
    CHECK(p.built == 1);
    CHECK(p.built_in == ThemeId::Light);
    CHECK(p.rebuilds == 0);
    p.screen.reset();
    CHECK(theme::select(ThemeId::Dark));
  }
  // M4, the state after the first Screen: built dark (dark until Home Assistant answers), then
  // the switch rebuilds it light.
  {
    Panel p;
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Dark);  // nothing heard yet: auto is dark
    CHECK(p.selects == 0);
    p.boot_done();
    CHECK(p.built_in == ThemeId::Dark);
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Light);
    CHECK(p.selects == 0);
    CHECK(p.rebuilds == 1);
    CHECK(p.built == 2);
    CHECK(p.built_in == ThemeId::Light);
    CHECK(p.pipeline.palette == &theme::kLight.heat_palette);
    p.screen.reset();
    CHECK(theme::select(ThemeId::Dark));
  }
  // L2: at most one rebuild per kThemeRebuildIntervalMs; a change inside it waits, and the theme
  // wanted when it has passed is applied; a change and its reversal inside it rebuild nothing.
  {
    constexpr std::uint32_t kI = esphome::hearthmap_panel::kThemeRebuildIntervalMs;
    static_assert(kI == 10000, "the interval D-084 names");
    constexpr std::uint32_t kT0 = 0xFFFFF000U;  // the clock wraps inside the first interval
    Panel p;
    p.now = kT0;
    p.boot_done();
    p.pass(ThemeId::Light);  // the first rebuild is not held back
    CHECK(p.rebuilds == 1);
    CHECK(theme::current().id == ThemeId::Light);
    // Flapping every pass for the rest of the interval: nothing rebuilt.
    for (std::uint32_t t = 1; t < kI; t += 7) {
      p.now = kT0 + t;
      p.pass(t % 2 == 0 ? ThemeId::Light : ThemeId::Dark);
    }
    CHECK(p.rebuilds == 1);
    // Just before the interval, wanting dark: still held; at it, applied once.
    p.now = kT0 + kI - 1;
    p.pass(ThemeId::Dark);
    CHECK(p.rebuilds == 1);
    p.now = kT0 + kI;
    p.pass(ThemeId::Dark);
    CHECK(p.rebuilds == 2);
    CHECK(theme::current().id == ThemeId::Dark);
    for (int i = 0; i < 10; ++i) p.pass(ThemeId::Dark);
    CHECK(p.rebuilds == 2);
    // A change and its reversal inside the next interval: nothing, then or after.
    p.now += 100;
    p.pass(ThemeId::Light);
    p.now += 100;
    p.pass(ThemeId::Dark);
    p.now += kI;
    p.pass(ThemeId::Dark);
    CHECK(p.rebuilds == 2);
    p.screen.reset();
    // The interval is the policy's constructor argument.
    Panel q;
    q.policy = Policy(500);
    q.boot_done();
    q.pass(ThemeId::Light);
    q.now = 499;
    q.pass(ThemeId::Dark);
    CHECK(q.rebuilds == 1);
    q.now = 500;
    q.pass(ThemeId::Dark);
    CHECK(q.rebuilds == 2);
    q.screen.reset();
    CHECK(theme::select(ThemeId::Dark));
  }
  std::printf("theme policy: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_theme_switch_policy(tmp_path):
    """D-084: when loop() switches. A refused select() is tried once and logged once, then left
    until the wanted theme changes. While booting (no Screen) the theme is selected without a
    rebuild, so the first Screen is built in it; once a Screen exists, a change rebuilds, at most
    once per kThemeRebuildIntervalMs (injected clock, across its wrap)."""
    (tmp_path / "policy_test.cpp").write_text(THEME_POLICY_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "policy_test.cpp"), str(REPO / "ui_lvgl/src/theme.cpp"),
                                    str(REPO / "ui_lvgl/src/frame_player.cpp"),
                                    str(REPO / "ui_lvgl/src/memory.cpp")],
                         [COMPONENT, REPO / "core/include", REPO / "ui_lvgl/include"])
    assert "0 failures" in out, out


PRESENT_PLAN_TEST = r"""
#include <cstdio>
#include <cstdlib>
#include "hearthmap/ui/frame_player.h"
#include "hearthmap/ui/memory.h"
#include "present_plan.h"
using namespace esphome::hearthmap_panel;
namespace ui = hearthmap::ui;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

/// The memory port, refusing while `refuse` is set (PSRAM run dry).
struct Refusing final : ui::BulkMemory {
  bool refuse = false;
  void* allocate(std::size_t bytes, std::size_t align) override {
    if (refuse) return nullptr;
    return ui::system_bulk_memory().allocate(bytes, align);
  }
  void deallocate(void* p, std::size_t bytes) override { ui::system_bulk_memory().deallocate(p, bytes); }
};

struct Pushes final : ui::Presenter {
  int n = 0;
  bool present(int, int, const ui::View565&) override { ++n; return true; }
};

/// The component's bookkeeping across Screens, as attach_present_() and start_player_() keep it.
struct Component {
  ui::NoBusLock lock;
  ui::PresentTable table{lock};
  Pushes presenter;
  ui::FramePlayer* player = nullptr;
  bool task = false;      ///< the player runs on its task (which then owns the presenter)
  bool threaded = true;   ///< a task is made with the player
  bool deferred = false;  ///< what the Screen was told
  PresentRoute route = PresentRoute::Off;
  ui::BulkBuffer<std::uint32_t> planner;  ///< the Screen's own planner buffers, freed with it
  /// A new Screen: it sets the table up as Screen::start_table() does (the table, then its own
  /// planner buffers, all or nothing: release() on any refusal), then the component plans. A
  /// table of the same size keeps its buffers, so a later Screen is refused by its planner's.
  void new_screen(bool port_refuses, Refusing& port, std::size_t slots = 8) {
    table.revoke_all();  // rebuild_in_theme()'s step 1 (a no-op at boot)
    planner.release();   // the old Screen's, gone with it
    port.refuse = port_refuses;
    if (!(table.reserve(slots, slots) && planner.resize(slots))) {
      table.release();
      planner.release();
    }
    port.refuse = false;
    const PresentPlan plan =
        plan_present(true, table.slots(), player != nullptr ? player->slots() : 0U, task);
    if (plan.start_player) {
      player = new ui::FramePlayer(table, presenter);
      task = threaded;
    }
    route = plan.route;
    deferred = plan.deferred();
  }
};

int main() {
  // The pure plan.
  CHECK(plan_present(false, 8, 0, false).route == PresentRoute::Off);
  CHECK(!plan_present(false, 8, 0, false).start_player);
  CHECK(!plan_present(false, 8, 0, false).deferred());
  CHECK(plan_present(true, 8, 0, false).start_player);
  CHECK(plan_present(true, 8, 0, false).route == PresentRoute::Table);
  CHECK(plan_present(true, 8, 0, false).deferred());
  CHECK(!plan_present(true, 8, 8, true).start_player);  // already up: not made twice
  CHECK(plan_present(true, 8, 8, true).route == PresentRoute::Table);
  CHECK(plan_present(true, 4, 8, true).route == PresentRoute::Table);  // smaller: read in full
  CHECK(plan_present(true, 0, 0, false).route == PresentRoute::OneByOne);
  CHECK(plan_present(true, 0, 0, false).deferred());
  CHECK(!plan_present(true, 0, 0, false).start_player);
  CHECK(plan_present(true, 0, 8, false).route == PresentRoute::OneByOne);  // inline player
  CHECK(plan_present(true, 0, 8, true).route == PresentRoute::Lvgl);
  CHECK(!plan_present(true, 0, 8, true).deferred());
  CHECK(!plan_present(true, 0, 8, true).start_player);
  // A table larger than the running player holds: LVGL draws, on its task or inline, and no
  // second player is made over it.
  for (const bool task : {true, false}) {
    CHECK(plan_present(true, 16, 8, task).route == PresentRoute::Lvgl);
    CHECK(!plan_present(true, 16, 8, task).deferred());
    CHECK(!plan_present(true, 16, 8, task).start_player);
  }

  Refusing port;
  CHECK(ui::set_bulk_memory(&port));
  // Boot's Screen refused its table: no player, frames one by one. Then a switch's Screen gets
  // one: the player is started then (before, nothing would ever have pushed its pieces).
  {
    Component c;
    c.new_screen(true, port);
    CHECK(c.table.slots() == 0);
    CHECK(c.player == nullptr);
    CHECK(c.route == PresentRoute::OneByOne);
    CHECK(c.deferred);
    c.new_screen(false, port);
    CHECK(c.table.slots() == 8);
    CHECK(c.player != nullptr);
    CHECK(c.player != nullptr && c.player->ok());
    CHECK(c.task);
    CHECK(c.route == PresentRoute::Table);
    CHECK(c.deferred);
    // It pushes the new Screen's pieces.
    static std::uint16_t px[2 * 16] = {};
    ui::AnimPiece p;
    p.w = p.h = 4; p.px = px; p.stride = 4; p.frame_px = 16; p.count = 2; p.frame_ms = 10; p.cycle_ms = 20;
    c.table.publish(0, p);
    if (c.player != nullptr) { c.player->tick(0); c.player->tick(10); }
    CHECK(c.presenter.n == 2);
    delete c.player;
  }
  // Boot's Screen had a table and the player runs on its task (or inline, from loop()); it has
  // copied and pushed a piece of that Screen's. A switch's Screen is refused, with no tick
  // between the revoke and the release (certain inline: loop() runs the whole switch). With the
  // task, frames are not deferred (LVGL draws them; the task owns the presenter); inline, they
  // are checked one by one. Either way the player, ticking the empty table, pushes nothing: in
  // particular not the old Screen's piece, whose frames went with it. The next Screen with a
  // table defers again, with the same player.
  for (const bool threaded : {true, false}) {
    Component c;
    c.threaded = threaded;
    c.new_screen(false, port);
    ui::FramePlayer* first = c.player;
    CHECK(first != nullptr && c.task == threaded);
    static std::uint16_t old_px[2 * 16] = {};
    ui::AnimPiece p;
    p.w = p.h = 4; p.px = old_px; p.stride = 4; p.frame_px = 16; p.count = 2; p.frame_ms = 10; p.cycle_ms = 20;
    c.table.publish(0, p);
    if (c.player != nullptr) c.player->tick(0);
    CHECK(c.presenter.n == 1);  // the player holds the old Screen's piece
    c.new_screen(true, port);
    CHECK(c.table.slots() == 0);
    CHECK(c.route == (threaded ? PresentRoute::Lvgl : PresentRoute::OneByOne));
    CHECK(c.deferred == !threaded);
    const int before = c.presenter.n;
    if (c.player != nullptr) { c.player->tick(10); c.player->tick(20); c.player->tick(30); }
    CHECK(c.presenter.n == before);
    c.new_screen(false, port);
    CHECK(c.route == PresentRoute::Table);
    CHECK(c.deferred);
    CHECK(c.player == first);
    delete c.player;
  }
  // A later Screen's table larger than the one the player was made over: the player is kept,
  // frames are not deferred (nothing is admitted past what it holds), and a table that fits
  // again defers again with the same player.
  {
    Component c;
    c.new_screen(false, port);
    ui::FramePlayer* first = c.player;
    CHECK(first != nullptr && first->slots() == 8);
    c.new_screen(false, port, 16);
    CHECK(c.table.slots() == 16);
    CHECK(c.route == PresentRoute::Lvgl);
    CHECK(!c.deferred);
    CHECK(c.player == first);
    c.new_screen(false, port, 8);
    CHECK(c.route == PresentRoute::Table);
    CHECK(c.deferred);
    delete c.player;
  }
  CHECK(ui::set_bulk_memory(nullptr));
  std::printf("present plan: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
"""


def test_present_plan_follows_each_screens_table(tmp_path):
    """D-082, D-084: after every Screen (boot or theme switch), the present path follows whether
    that Screen could set the table up through the (here refusing) memory port: a table gained
    later starts the player; a table lost while the player's task owns the presenter undefers the
    frames (LVGL draws them) instead of leaving loop() to present into refusals. A table lost
    after the kept player copied a piece of the old Screen's, with no tick between the revoke and
    the release, leaves the player pushing nothing, on its task or inline; a table larger than the
    kept player holds has LVGL draw the frames (review of PR 54)."""
    (tmp_path / "plan_test.cpp").write_text(PRESENT_PLAN_TEST)
    out = _build_and_run(tmp_path, [str(tmp_path / "plan_test.cpp"), str(REPO / "ui_lvgl/src/frame_player.cpp"),
                                    str(REPO / "ui_lvgl/src/memory.cpp")],
                         [COMPONENT, REPO / "ui_lvgl/include"])
    assert "0 failures" in out, out
