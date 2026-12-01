#pragma once

#include "common/config.h"

#include <string>

namespace gmhfr {

// Detours SetView (FUN_0054aa40). Returns false if the hook could not be placed.
bool InstallCameraInterpolation(const Config& config);
void ResetCameraInterpolation();
// Re-applies the last frame's final SetView with its unblended arguments, so
// simulation code reading the view globals sees the tick's camera.
void RestoreAuthoritativeView();
std::string DescribeCameraStats();
// Main camera of viewport `vp` this frame: its current-tick position and its
// motion over the last tick (curr - prev). False when unknown.
bool MainCameraMotion(int vp, float pos[3], float delta[3]);
// Main camera of viewport `vp` this frame as a position + row-major rotation:
// its current-tick (authoritative) pose and the pose actually shown. False
// when unknown or when the camera has no rotation matrix (euler SetView).
bool MainCameraPoses(int vp, float tickPos[3], float tickRot[9], float shownPos[3], float shownRot[9]);

} // namespace gmhfr
