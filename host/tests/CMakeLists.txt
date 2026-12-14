# Host tests: unit tests for the JSON source, the fixture parser and the top-bar text, and the
# golden images (host/README.md, "Golden images").

add_executable(hearthmap_host_tests main.cpp json_config_test.cpp top_bar_test.cpp app_test.cpp
  perf_proxy_test.cpp present_table_test.cpp theme_switch_test.cpp)
target_link_libraries(hearthmap_host_tests PRIVATE hearthmap_host hearthmap_doctest)
target_compile_definitions(hearthmap_host_tests PRIVATE
  HEARTHMAP_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
hearthmap_strict_warnings(hearthmap_host_tests)
add_test(NAME host.unit COMMAND hearthmap_host_tests --no-version)
set_tests_properties(host.unit PROPERTIES FAIL_REGULAR_EXPRESSION "test cases: +0 +\\|")

# The default heap's budget (memory_budget_test.cpp, D-064): its own executable, because it
# replaces the global operator new and delete with counting ones.
add_executable(hearthmap_host_memory_tests main.cpp memory_budget_test.cpp)
# One case runs the walk with a std::thread worker (worker_thread.h, D-069).
find_package(Threads REQUIRED)
target_link_libraries(hearthmap_host_memory_tests PRIVATE hearthmap_host hearthmap_doctest
  Threads::Threads)
target_compile_definitions(hearthmap_host_memory_tests PRIVATE
  HEARTHMAP_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
hearthmap_strict_warnings(hearthmap_host_memory_tests)
add_test(NAME host.memory COMMAND hearthmap_host_memory_tests --no-version)
set_tests_properties(host.memory PROPERTIES FAIL_REGULAR_EXPRESSION "test cases: +0 +\\|")

# ---- golden images -----------------------------------------------------------------------------
# Each case: name, then the render arguments. Every case renders at --time-ms 400 so pulses are
# caught mid-cycle; pulse-ring-on-red overrides it to 700, where the kitchen plant's danger ring is
# large over its danger-red room (the keyline must keep it visible, D-053). Taps are canvas pixels on the example (map area 864 x 720 at 40, 76):
#   basil (plant)          (0.625,  0.06) -> 580, 119
#   living-room climate    (0.2083, 0.30) -> 220, 292
set(_flat "${PROJECT_SOURCE_DIR}/examples/flat")
set(_golden_dir "${CMAKE_CURRENT_SOURCE_DIR}/golden")
set(_out_dir "${PROJECT_BINARY_DIR}/golden-out")

# The example turned by canvas.map_rotation (D-080), written at configure time from the example
# itself so the two cannot drift: only map_rotation and map_area change. At 90 and 270 the map
# area takes the plan's proportions swapped (864 x 720 becomes 600 x 720, same corner); at 180
# it keeps the example's. Basil (0.625, 0.06) at 90 lands at (1 - 0.06, 0.625) of 600 x 720:
# canvas 604, 526.
file(READ "${_flat}/config.json" _flat_json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_flat}/config.json")
set(_rotated_dir "${CMAKE_CURRENT_BINARY_DIR}/rotated")
foreach(_deg 90 180 270)
  if(_deg EQUAL 180)
    set(_area [=[{"x": 40, "y": 76, "width": 864, "height": 720}]=])
  else()
    set(_area [=[{"x": 40, "y": 76, "width": 600, "height": 720}]=])
  endif()
  string(JSON _rot SET "${_flat_json}" canvas map_area "${_area}")
  string(JSON _rot SET "${_rot}" canvas map_rotation "${_deg}")
  file(WRITE "${_rotated_dir}/flat-${_deg}.json" "${_rot}\n")
endforeach()

# The example with its detail as a takeover (D-083), written at configure time from the example
# itself, like the rotated ones: only detail.presentation changes.
string(JSON _takeover SET "${_flat_json}" detail presentation "\"takeover\"")
file(WRITE "${_rotated_dir}/flat-takeover.json" "${_takeover}\n")

# The example under the plateau soil rule (D-086), in the sidebar and as a takeover: only
# soil.rule (and for the second detail.presentation) changes.
string(JSON _plateau SET "${_flat_json}" soil rule "\"plateau\"")
file(WRITE "${_rotated_dir}/flat-plateau.json" "${_plateau}\n")
string(JSON _plateau_takeover SET "${_plateau}" detail presentation "\"takeover\"")
file(WRITE "${_rotated_dir}/flat-plateau-takeover.json" "${_plateau_takeover}\n")

# Each case: name|fixture|extra arguments[|config]; config defaults to the example's.
set(HEARTHMAP_GOLDEN_CASES
  "all-ok|all-ok|"
  "thirsty-many|thirsty-many|--layer soil"
  "stale-sensors|stale-sensors|"
  "humid-bathroom|humid-bathroom|--layer humidity"
  "overlay-plant|thirsty-many|--layer soil --tap 580,119"
  "overlay-climate|all-ok|--tap 220,292"
  "layer-temperature|thirsty-many|--layer temperature"
  "layer-humidity|thirsty-many|--layer humidity"
  "layer-soil|all-ok|--layer soil"
  "layer-air|thirsty-many|--layer air"
  "pulse-ring-on-red|thirsty-many|--layer soil --time-ms 700"
  "rotated-90|thirsty-many|--layer soil|${_rotated_dir}/flat-90.json"
  "rotated-180|thirsty-many|--layer soil|${_rotated_dir}/flat-180.json"
  "rotated-270|thirsty-many|--layer soil|${_rotated_dir}/flat-270.json"
  "rotated-90-overlay-plant|thirsty-many|--layer soil --tap 604,526|${_rotated_dir}/flat-90.json"
  # Basil's overlay with a seeded history (D-081): a full week, a partial one with gaps, a single
  # sample (No history yet), and a watering jump.
  "history-week|history-week|--layer soil --tap 580,119"
  "history-gaps|history-gaps|--layer soil --tap 580,119"
  "history-single|history-single|--layer soil --tap 580,119"
  "history-watering|history-watering|--layer soil --tap 580,119"
  # The living room's climate pin (220, 292) with a seeded history: temperature large and
  # humidity small on the temperature layer, swapped on the humidity layer; gaps; flat lines;
  # one sample (No history yet in both).
  "history-climate-week|history-climate-week|--tap 220,292"
  "history-climate-week-humidity|history-climate-week|--layer humidity --tap 220,292"
  "history-climate-gaps|history-climate-gaps|--tap 220,292"
  "history-climate-flat|history-climate-flat|--tap 220,292"
  "history-climate-single|history-climate-single|--tap 220,292"
  # Basil's graph, closed (the sidebar's back pill, D-083), then the living room's climate pin,
  # which has no history: none of basil's labels may be left showing (PR 37 review: stale range
  # and weekday letters).
  "history-then-none|history-week|--tap 580,119 --tap 1100,106 --tap 220,292"
  # The same details as a takeover of the whole canvas (D-083): basil with its week, the living
  # room's climate pin with both of its series (336 columns spread over 728 px, no stairs).
  "takeover-plant|history-week|--layer soil --tap 580,119|${_rotated_dir}/flat-takeover.json"
  "takeover-climate|history-climate-week|--tap 220,292|${_rotated_dir}/flat-takeover.json"
  # A takeover opened, then closed by its close control (top right): the map is back as it was.
  "takeover-closed|thirsty-many|--layer soil --tap 580,119 --tap 1224,48|${_rotated_dir}/flat-takeover.json"
  # The light theme (D-084): the soil layer with its pulses, basil's detail in the sidebar with a
  # week of history, and the same as a takeover. Every other golden is the dark theme.
  "light-thirsty-many|thirsty-many|--layer soil --theme light"
  "light-history-week|history-week|--layer soil --tap 580,119 --theme light"
  "light-takeover-plant|history-week|--layer soil --tap 580,119 --theme light|${_rotated_dir}/flat-takeover.json"
  # The plateau soil rule (D-086): basil at 15:00 in a sunny window, its afternoon dip at 18 %
  # and last night at 55 %. Under the raw rule it is thirsty; under the plateau rule it is
  # judged on last night (happy, its room no longer pulsing) and its detail says both, with
  # the feedback button offered. Then the button's states: Noted (tapped, 1188,106), Not saved
  # (5 s later, no Home Assistant) and Saved (5 s later, connected).
  "plateau-raw|plateau-afternoon|--layer soil --tap 580,119"
  "plateau-plant|plateau-afternoon|--layer soil --tap 580,119 --feedback|${_rotated_dir}/flat-plateau.json"
  "plateau-takeover|plateau-afternoon|--layer soil --tap 580,119 --feedback|${_rotated_dir}/flat-plateau-takeover.json"
  "feedback-noted|plateau-afternoon|--layer soil --tap 580,119 --feedback --tap 1188,106|${_rotated_dir}/flat-plateau.json"
  "feedback-not-saved|plateau-afternoon|--layer soil --tap 580,119 --feedback --tap 1188,106 --feedback-wait-ms 5000|${_rotated_dir}/flat-plateau.json"
  "feedback-saved|plateau-afternoon|--layer soil --tap 580,119 --feedback --feedback-connected --tap 1188,106 --feedback-wait-ms 5000|${_rotated_dir}/flat-plateau.json"
)

set(_update_commands)
foreach(case IN LISTS HEARTHMAP_GOLDEN_CASES)
  string(REPLACE "|" ";" _parts "${case}")
  list(GET _parts 0 _name)
  list(GET _parts 1 _fixture)
  list(LENGTH _parts _n)
  set(_config "${_flat}/config.json")
  if(_n GREATER 3)
    list(GET _parts 3 _config)
  endif()
  set(_args --config "${_config}" --readings "${_flat}/readings/${_fixture}.json"
            --time-ms 400)
  if(_n GREATER 2)
    list(GET _parts 2 _extra)
    separate_arguments(_extra_list UNIX_COMMAND "${_extra}")
    list(APPEND _args ${_extra_list})
  endif()
  # Pass the argument list through -D as a |-separated string; the script splits it back.
  string(REPLACE ";" "|" _args_bar "${_args}")
  add_test(NAME "golden.${_name}"
    COMMAND "${CMAKE_COMMAND}"
      "-DRENDER=$<TARGET_FILE:hearthmap-render>" "-DDIFF=$<TARGET_FILE:hearthmap-imgdiff>"
      "-DGOLDEN=${_golden_dir}/${_name}.png" "-DOUTDIR=${_out_dir}" "-DNAME=${_name}"
      "-DARGS_BAR=${_args_bar}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run_golden.cmake")
  list(APPEND _update_commands
    COMMAND "${CMAKE_COMMAND}"
      "-DRENDER=$<TARGET_FILE:hearthmap-render>" "-DDIFF=$<TARGET_FILE:hearthmap-imgdiff>"
      "-DGOLDEN=${_golden_dir}/${_name}.png" "-DOUTDIR=${_out_dir}" "-DNAME=${_name}"
      "-DARGS_BAR=${_args_bar}" -DUPDATE=ON
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run_golden.cmake")
endforeach()

# Regenerate every golden: `cmake --build build --target update-goldens`. Read host/README.md
# first: a golden change needs a human-readable reason in its commit message.
add_custom_target(update-goldens ${_update_commands}
  DEPENDS hearthmap-render hearthmap-imgdiff
  VERBATIM
  COMMENT "Rewriting host/tests/golden/*.png from the current renderer")

# The comparison itself must be able to fail: render a known case, plant a one-pixel change,
# and require hearthmap-imgdiff to report exactly one differing pixel.
add_executable(hearthmap_plant_pixel plant_pixel.cpp)
target_link_libraries(hearthmap_plant_pixel PRIVATE hearthmap_png_io)
hearthmap_strict_warnings(hearthmap_plant_pixel)
add_test(NAME golden.comparison_can_fail
  COMMAND "${CMAKE_COMMAND}"
    "-DPLANT=$<TARGET_FILE:hearthmap_plant_pixel>" "-DDIFF=$<TARGET_FILE:hearthmap-imgdiff>"
    "-DGOLDEN=${_golden_dir}/all-ok.png" "-DOUTDIR=${_out_dir}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/comparison_can_fail.cmake")

# `hearthmap-render --check`, the pre-flash check (components/hearthmap/README.md): the example
# passes, and a config the schema accepts but validate() refuses fails with the issue's path.
add_test(NAME host.check_accepts_example
  COMMAND "${CMAKE_COMMAND}" "-DRENDER=$<TARGET_FILE:hearthmap-render>"
    "-DCONFIG=${_flat}/config.json" -DEXPECT_RC=0 "-DEXPECT_TEXT=ok: no errors"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/run_check.cmake")
add_test(NAME host.check_refuses_collinear_room
  COMMAND "${CMAKE_COMMAND}" "-DRENDER=$<TARGET_FILE:hearthmap-render>"
    "-DCONFIG=${CMAKE_CURRENT_SOURCE_DIR}/check/collinear-room.json" -DEXPECT_RC=1
    "-DEXPECT_TEXT=error at /rooms/0/polygon"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/run_check.cmake")
# Millisecond options are a uint32_t clock: a value past 2^32 - 1 is refused, not wrapped (to 0,
# which would leave the feedback button at "Noted" for a 2^32 ms wait). The parse fails before
# any file is read.
foreach(_opt feedback-wait-ms time-ms)
  add_test(NAME host.refuses_${_opt}_past_uint32
    COMMAND "${CMAKE_COMMAND}" "-DRENDER=$<TARGET_FILE:hearthmap-render>"
      "-DARGS=--${_opt};4294967296" -DEXPECT_RC=2 "-DEXPECT_TEXT=--${_opt} takes"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run_check.cmake")
  add_test(NAME host.accepts_${_opt}_uint32_max
    COMMAND "${CMAKE_COMMAND}" "-DRENDER=$<TARGET_FILE:hearthmap-render>"
      "-DARGS=--${_opt};4294967295" -DEXPECT_RC=2 "-DEXPECT_TEXT=--config, --readings"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run_check.cmake")
endforeach()

# The pulse sprites' measuring tool (D-085). Any config it measures is given at run time; ctest
# runs only its `frames` mode, on the fictional houses, against whole-screen hashes the per-tile
# layer printed (run_pulse_frames.cmake says where they came from).
add_executable(hearthmap_pulse_measure pulse_measure.cpp)
target_link_libraries(hearthmap_pulse_measure PRIVATE hearthmap_host)
target_compile_definitions(hearthmap_pulse_measure PRIVATE
  HEARTHMAP_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
hearthmap_strict_warnings(hearthmap_pulse_measure)

# Each case: name|house|N list|layer. 48 moments of a cycle at every rate step, per N.
set(HEARTHMAP_PULSE_FRAME_CASES
  "rows-soil|rows|3,8|soil"
  "flat-soil|example|2,8|soil"
  "flat-temperature|example|3,6|temperature"
  "flat-humidity|example|4|humidity"
  "flat-air|example|2|air")
foreach(case IN LISTS HEARTHMAP_PULSE_FRAME_CASES)
  string(REPLACE "|" ";" _parts "${case}")
  list(GET _parts 0 _name)
  list(GET _parts 1 _house)
  list(GET _parts 2 _ns)
  list(GET _parts 3 _layer)
  add_test(NAME "pulse.frames.${_name}"
    COMMAND "${CMAKE_COMMAND}"
      "-DMEASURE=$<TARGET_FILE:hearthmap_pulse_measure>"
      "-DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/pulse_frames/${_name}.txt"
      "-DOUTDIR=${PROJECT_BINARY_DIR}/pulse-frames-out" "-DNAME=${_name}"
      "-DARGS_BAR=${_house}|frames|${_ns}|${_layer}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run_pulse_frames.cmake")
endforeach()
