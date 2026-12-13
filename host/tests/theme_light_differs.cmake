# host.theme_light_differs, run by ctest as `cmake -P theme_light_differs.cmake` with:
#   RENDER  hearthmap-render-light     DIFF     hearthmap-imgdiff
#   GOLDEN  the dark thirsty-many PNG  OUTDIR   where the light render goes
#   CONFIG, READINGS                   the example and its thirsty-many fixture
#
# The light render must differ from the dark golden over more than half the canvas: the
# background (top bar, HUD column, the map's surround) and the heat field (every room) both
# change, so a light build that only recoloured a widget, or none, fails.
file(MAKE_DIRECTORY "${OUTDIR}")
set(actual "${OUTDIR}/theme-light-thirsty-many.png")
execute_process(COMMAND "${RENDER}" --config "${CONFIG}" --readings "${READINGS}" --layer soil
                        --time-ms 400 --out "${actual}"
  RESULT_VARIABLE render_rc)
if(NOT render_rc EQUAL 0)
  message(FATAL_ERROR "hearthmap-render-light failed (${render_rc})")
endif()
execute_process(COMMAND "${DIFF}" "${GOLDEN}" "${actual}"
  RESULT_VARIABLE diff_rc ERROR_VARIABLE diff_err)
if(NOT diff_rc EQUAL 1)
  message(FATAL_ERROR "expected the light render to differ from ${GOLDEN} (imgdiff rc ${diff_rc}: "
                      "${diff_err})")
endif()
string(REGEX MATCH "([0-9]+) pixel\\(s\\) differ" _m "${diff_err}")
set(count "${CMAKE_MATCH_1}")
math(EXPR half "1280 * 800 / 2")
if(count STREQUAL "" OR count LESS_EQUAL half)
  message(FATAL_ERROR "light render differs in only '${count}' pixels (need > ${half}): ${diff_err}")
endif()
message(STATUS "light render differs from the dark golden in ${count} pixels")
