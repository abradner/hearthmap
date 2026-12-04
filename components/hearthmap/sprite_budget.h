// sprite_budget.h — the pulse sprites' memory budget from free PSRAM (docs/decisions.md D-053,
// D-082). Pure; host-tested.
#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::hearthmap_panel {

/// `share_percent` (YAML `sprite_memory_share`, 50..90) of the PSRAM left past `reserve` and the
/// map bake, at least 256 KiB (so with under 256 KiB x 100 / share spare the floor exceeds the
/// share, and with under 256 KiB it exceeds the spare itself, taking the rest from `reserve`).
/// Counted in 4-byte words, so 75 gives exactly the fixed three quarters this replaced (spare / 4 x
/// 3) for every spare size. Fits 32-bit size_t: 32 MiB / 4 x 90 is under 2^30.
inline std::size_t sprite_budget_bytes(std::size_t free_psram, std::size_t reserve,
                                       std::size_t bake, std::uint32_t share_percent) {
  const std::size_t spare = free_psram > reserve + bake ? free_psram - reserve - bake : 0U;
  const std::size_t budget = spare / 4U * share_percent / 25U;
  return budget > 256U * 1024U ? budget : 256U * 1024U;
}

}  // namespace esphome::hearthmap_panel
