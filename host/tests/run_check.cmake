# Runs `hearthmap-render --check` on CONFIG (or, when ARGS is set, `hearthmap-render` with ARGS,
# a ;-list) and requires exit code EXPECT_RC and, when set, that its output contains EXPECT_TEXT.
# Used for the accepted example, a refused config, and refused command-line values.
if(DEFINED ARGS)
  set(_args ${ARGS})
else()
  set(_args --check --config "${CONFIG}")
endif()
execute_process(COMMAND "${RENDER}" ${_args}
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message("${out}${err}")
if(NOT rc EQUAL EXPECT_RC)
  message(FATAL_ERROR "hearthmap-render ${_args} exited ${rc}, expected ${EXPECT_RC}")
endif()
if(DEFINED EXPECT_TEXT AND NOT "${out}${err}" MATCHES "${EXPECT_TEXT}")
  message(FATAL_ERROR "output does not contain '${EXPECT_TEXT}'")
endif()
