#pragma once

#include "common/config.h"

namespace gmhfr {

// Engine trails (the jet's boost flame and other vehicle trails) move with their vehicle's
// interpolated position. Needs the world layer. [interpolation] trails.
bool InstallTrails(const Config& config);

} // namespace gmhfr
