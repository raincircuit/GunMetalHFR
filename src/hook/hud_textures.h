#pragma once

#include "common/config.h"

namespace gmhfr {

// Vector text and icons. While a HUD sprite batch or a menu text object sets
// and draws its material, each sheet is replaced by distance-field textures of
// its traced outlines (common/vector_upscale.h), and the draws using them run
// a small pixel shader that cuts the outline at screen resolution: sharp at any
// size, the game's own letter shapes. Draws whose texture-stage setup the
// shader cannot reproduce use the original texture. The 3D world is untouched.
void InitHudTextures(const Config& config);
// Called around sprite batch Begin/End and the menu text draw (material set and drawn there).
void HudTexturesScope(bool on);

} // namespace gmhfr
