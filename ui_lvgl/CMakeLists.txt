# hearthmap_ui_lvgl: core + LVGL only (AGENTS.md §4). No ESPHome, no SDL, no file I/O, no clock.
#
# Links a target named `lvgl` that the embedder provides: cmake/HearthmapLvgl.cmake on the host;
# on the device the ESPHome component compiles these sources against ESPHome's LVGL.
# src/fonts_builtin.cpp is the only file that names concrete fonts; a build supplying its own
# Fonts leaves it out (HEARTHMAP_UI_BUILTIN_FONTS=OFF).

option(HEARTHMAP_UI_BUILTIN_FONTS "Compile builtin_fonts() (LVGL's Montserrat)" ON)
# The trial light colour set (theme.h), chosen at build time. OFF is the dark theme, byte for byte.
option(HEARTHMAP_THEME_LIGHT "Build the UI with the trial light theme" OFF)
if(HEARTHMAP_THEME_LIGHT AND HEARTHMAP_BUILD_TESTS)
  message(FATAL_ERROR "The golden images are the dark theme: configure the light build with "
                      "-DHEARTHMAP_BUILD_TESTS=OFF (a dark build's tests cover the light set).")
endif()

set(HEARTHMAP_UI_SOURCES
  src/blitter.cpp
  src/detail_layout.cpp
  src/present.cpp
  src/frame_player.cpp
  src/format.cpp
  src/heat_image.cpp
  src/image_util.cpp
  src/map_bake.cpp
  src/memory.cpp
  src/pulse_layer.cpp
  src/screen.cpp
  src/sparkline.cpp
  src/sprites.cpp
  src/worker.cpp
)
if(HEARTHMAP_UI_BUILTIN_FONTS)
  list(APPEND HEARTHMAP_UI_SOURCES src/fonts_builtin.cpp)
endif()

add_library(hearthmap_ui_lvgl STATIC ${HEARTHMAP_UI_SOURCES})
add_library(hearthmap::ui_lvgl ALIAS hearthmap_ui_lvgl)
target_include_directories(hearthmap_ui_lvgl PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(hearthmap_ui_lvgl PUBLIC hearthmap::core lvgl)
target_compile_features(hearthmap_ui_lvgl PUBLIC cxx_std_17)
hearthmap_strict_warnings(hearthmap_ui_lvgl)
if(HEARTHMAP_THEME_LIGHT)
  target_compile_definitions(hearthmap_ui_lvgl PUBLIC HEARTHMAP_THEME_LIGHT)
endif()

# A dark build with tests also compiles the light set, so it cannot rot unbuilt: host/ links it
# into hearthmap-render-light, and host.theme_light_differs renders with both.
if(HEARTHMAP_BUILD_TESTS AND NOT HEARTHMAP_THEME_LIGHT)
  add_library(hearthmap_ui_lvgl_light STATIC ${HEARTHMAP_UI_SOURCES})
  target_include_directories(hearthmap_ui_lvgl_light PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(hearthmap_ui_lvgl_light PUBLIC hearthmap::core lvgl)
  target_compile_features(hearthmap_ui_lvgl_light PUBLIC cxx_std_17)
  target_compile_definitions(hearthmap_ui_lvgl_light PUBLIC HEARTHMAP_THEME_LIGHT)
  hearthmap_strict_warnings(hearthmap_ui_lvgl_light)
endif()

if(HEARTHMAP_BUILD_TESTS)
  add_subdirectory(tests)
endif()
