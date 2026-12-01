#pragma once

#include "common/config.h"

#include <cstdint>
#include <string>

namespace gmhfr {

// Redirects the HUD's world-to-screen projections (reticle aim point, target
// markers) so their tick-rate world points are interpolated like the camera.
bool InstallHudInterpolation(const Config& config);
void ResetHudInterpolation();
// Per-frame update of the HUD filter factor and frame clock (from OnFrame).
void HudOnFrame();
std::string DescribeHudStats();
// Frame serial in which the HUD last projected the reticle (gameplay with HUD up).
std::uint32_t HudReticleFrame();

} // namespace gmhfr
