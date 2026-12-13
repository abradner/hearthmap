#!/bin/sh
# Renders issue 49's mock-ups into docs/img/mockups-49/ from the fictional example.
#   cmake -S . -B build -DHEARTHMAP_BUILD_UI=ON -DHEARTHMAP_BUILD_MOCKUP=ON
#   cmake --build build --target hearthmap-mockup && host/mockup/render.sh
set -eu
cd "$(dirname "$0")/../.."
bin=build/host/hearthmap-mockup
render=build/host/hearthmap-render
out=docs/img/mockups-49
ex=examples/flat
mkdir -p "$out"

# 1. Sidebar, plant pin with a week of history (soil layer), selected pin marked with brackets.
"$bin" --mode sidebar --config $ex/config.json --readings $ex/readings/history-week.json \
  --photos $ex/photos --layer soil --pin plant_basil --mark brackets \
  --out "$out/1-sidebar-plant.png"
# 2. Sidebar, climate pin (temperature large, humidity small).
"$bin" --mode sidebar --config $ex/config.json --readings $ex/readings/history-climate-week.json \
  --pin clim_living --mark brackets --out "$out/2-sidebar-climate.png"
# 3. Takeover, 1280 x 800: the plant, and the climate pin.
"$bin" --mode takeover --config $ex/config.json --readings $ex/readings/history-week.json \
  --photos $ex/photos --layer soil --pin plant_basil --out "$out/3-takeover-plant.png"
"$bin" --mode takeover --config $ex/config.json --readings $ex/readings/history-climate-week.json \
  --pin clim_living --out "$out/3b-takeover-climate.png"
# 4. Takeover laid out for a 480 x 480 canvas.
"$bin" --mode takeover-small --config $ex/config.json --readings $ex/readings/history-week.json \
  --photos $ex/photos --layer soil --pin plant_basil --out "$out/4-takeover-480-plant.png"
"$bin" --mode takeover-small --config $ex/config.json \
  --readings $ex/readings/history-climate-week.json --pin clim_living \
  --out "$out/4b-takeover-480-climate.png"
# 5. Selected-pin marks: (i) outline, (ii) brackets, (iii) caret, each on a still pin and a
#    pulsing one, rings near their widest; plus a 2x close-up sheet (rows i..iii, still | pulsing).
"$bin" --mode marks --config $ex/config.json --readings $ex/readings/thirsty-many.json \
  --layer soil --time-ms "${MARKS_TIME_MS:-1100}" --out "$out/5-marks.png" \
  --zoom-out "$out/5-marks-zoom.png"
# 6. Before: today's central card (the history-week golden's arguments, with photos).
"$render" --config $ex/config.json --readings $ex/readings/history-week.json --layer soil \
  --photos $ex/photos --tap 580,119 --time-ms 400 --out "$out/6-before-central-card.png"
