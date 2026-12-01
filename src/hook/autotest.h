#pragma once

#include "common/config.h"

#include <string>

namespace gmhfr {

// [test] automation for tools/run-game.sh: starts the game from the front end
// after a number of menu frames (as if "play" had been chosen, using the
// mission the front end has selected), lets it run for a number of gameplay
// seconds, then writes GunMetalHFR-test.done beside the ASI and exits.
bool InstallAutotest(const Config& config, const std::string& dir);
bool AutotestEnabled();
// Called on every gameplay frame from the timeline.
void AutotestOnGameplayFrame(double frameMs);
// Called from the Renderer_Present hook (front end and game): screenshots.
void AutotestBeforePresent();

} // namespace gmhfr
