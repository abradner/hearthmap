// The editor's copies of the defaults must match their originals: the schema's "default"
// keywords and core's default_band() in config.h (parsed here, so a change there turns this red).
import { describe, expect, it } from "vitest";
import schema from "../../schema/hearthmap.schema.json";
import {
  DEFAULT_BANDS,
  DEFAULT_DETAIL_PRESENTATION,
  DEFAULT_HEAT,
  DEFAULT_HUD_MAX_ITEMS,
  DEFAULT_LAYER,
  DEFAULT_SOIL_RULE,
  DEFAULT_STALE_AFTER_S,
  DETAIL_SIDEBAR_MIN_HEIGHT,
  DETAIL_SIDEBAR_WIDTH,
  PANEL_MAP_AREA,
} from "../src/lib/defaults";
import { blankConfig } from "../src/lib/ops";
import { BAND_FIELDS, DETAIL_PRESENTATIONS, LAYERS, SOIL_RULES } from "../src/lib/types";
import { repoText } from "./helpers";

const s = schema as unknown as {
  properties: { stale_after_s: { default: number } };
  $defs: {
    hud: { properties: { max_items: { default: number } } };
    detail: { properties: { presentation: { default: string; enum: string[] } } };
    soil: { properties: { rule: { default: string; enum: string[] } } };
    heat: { properties: Record<string, { default: number }> };
    layers: { properties: { default: { default: string } } };
  };
};

describe("defaults match the schema", () => {
  it("stale_after_s, hud, heat and the default layer", () => {
    expect(DEFAULT_STALE_AFTER_S).toBe(s.properties.stale_after_s.default);
    expect(DEFAULT_HUD_MAX_ITEMS).toBe(s.$defs.hud.properties.max_items.default);
    expect(DEFAULT_HEAT.grid_cols).toBe(s.$defs.heat.properties.grid_cols!.default);
    expect(DEFAULT_HEAT.grid_rows).toBe(s.$defs.heat.properties.grid_rows!.default);
    expect(DEFAULT_HEAT.idw_power).toBe(s.$defs.heat.properties.idw_power!.default);
    expect(DEFAULT_LAYER).toBe(s.$defs.layers.properties.default.default);
    expect(DEFAULT_DETAIL_PRESENTATION).toBe(s.$defs.detail.properties.presentation.default);
    expect([...DETAIL_PRESENTATIONS]).toEqual(s.$defs.detail.properties.presentation.enum);
    expect(DEFAULT_SOIL_RULE).toBe(s.$defs.soil.properties.rule.default);
    expect([...SOIL_RULES]).toEqual(s.$defs.soil.properties.rule.enum);
  });
});

describe("band defaults match core's default_band()", () => {
  const header = repoText("core/include/hearthmap/config.h");
  const names: Record<string, string> = { Temperature: "temperature", Humidity: "humidity", Soil: "soil", Air: "air" };
  // e.g.  case Layer::Soil: return Band{0.1, 0.6, std::nullopt, 0.7, std::nullopt, 0.9, 0.0, 1.0};
  const re = /case Layer::(\w+):\s*return Band\{([^}]*)\}/g;
  const parsed = new Map<string, (number | null)[]>();
  for (const m of header.matchAll(re)) {
    parsed.set(names[m[1]!]!, m[2]!.split(",").map((t) => (t.trim() === "std::nullopt" ? null : Number(t.trim()))));
  }
  it("parses all four layers from the header", () => {
    expect([...parsed.keys()].sort()).toEqual([...LAYERS].sort());
  });
  it.each(LAYERS)("%s", (layer) => {
    // Band's field order in config.h: comfort_min, comfort_max, warn_below, warn_above,
    // danger_below, danger_above, scale_min, scale_max.
    const order = ["comfort_min", "comfort_max", "warn_below", "warn_above", "danger_below", "danger_above", "scale_min", "scale_max"] as const;
    expect(order.slice().sort()).toEqual([...BAND_FIELDS].sort());
    const values = parsed.get(layer)!;
    expect(Object.fromEntries(order.map((f, i) => [f, values[i]]))).toEqual(DEFAULT_BANDS[layer]);
  });
});

describe("new projects' map area is the UI's map region (ui_lvgl/include/hearthmap/ui/theme.h)", () => {
  const theme = repoText("ui_lvgl/include/hearthmap/ui/theme.h");
  const constant = (name: string): number => {
    const m = new RegExp(`inline constexpr int ${name} = ([^;]+);`).exec(theme);
    if (!m) throw new Error(`${name} not found in theme.h`);
    // Values are integers or simple expressions of earlier constants (800 - kTopBarHeight).
    const expr = m[1]!.replace(/k\w+/g, (ref) => String(constant(ref)));
    if (!/^[\d\s+-]+$/.test(expr)) throw new Error(`${name}: cannot evaluate "${m[1]!}"`);
    return expr.split(/(?=[+-])/).reduce((sum, t) => sum + Number(t.replace(/\s/g, "")), 0);
  };
  const region = {
    x: constant("kMapRegionX"),
    y: constant("kMapRegionY"),
    width: constant("kMapRegionWidth"),
    height: constant("kMapRegionHeight"),
  };

  it("matches the region constants", () => {
    expect(PANEL_MAP_AREA).toEqual(region);
    expect(blankConfig().canvas.map_area).toEqual(region);
  });

  it("leaves the detail sidebar's column, so auto picks the sidebar (core's config.h)", () => {
    const header = repoText("core/include/hearthmap/config.h");
    const m = /inline constexpr std::int32_t kDetailSidebarWidth = (\d+);/.exec(header);
    expect(m).not.toBeNull();
    expect(DETAIL_SIDEBAR_WIDTH).toBe(Number(m![1]));
    expect(constant("kScreenWidth") - (region.x + region.width)).toBeGreaterThanOrEqual(DETAIL_SIDEBAR_WIDTH);
  });

  it("pins the sidebar's minimum canvas height to core's config.h", () => {
    const m = /inline constexpr std::int32_t kDetailSidebarMinHeight = (\d+);/.exec(repoText("core/include/hearthmap/config.h"));
    expect(m).not.toBeNull();
    expect(DETAIL_SIDEBAR_MIN_HEIGHT).toBe(Number(m![1]));
    expect(constant("kScreenHeight")).toBeGreaterThanOrEqual(DETAIL_SIDEBAR_MIN_HEIGHT);
  });

  it("clears the top bar and the HUD column, and stays on the screen", () => {
    expect(region.y).toBeGreaterThanOrEqual(constant("kTopBarHeight"));
    expect(region.x + region.width).toBeLessThanOrEqual(constant("kHudX"));
    expect(region.y + region.height).toBeLessThanOrEqual(constant("kScreenHeight"));
    expect(region.x).toBeGreaterThanOrEqual(0);
  });
});
