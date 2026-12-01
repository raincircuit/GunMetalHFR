#pragma once

#include "common/config.h"

namespace gmhfr {

// Redirects the call to CGame_ReadGameVars so the variables are logged and
// [gamevars] overrides applied once the game has read them.
bool InstallGameVars(const Config& config);

} // namespace gmhfr
