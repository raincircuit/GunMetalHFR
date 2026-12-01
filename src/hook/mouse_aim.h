#pragma once

#include "common/config.h"

namespace gmhfr {

// War Thunder style mouse aim: the mouse turns a free aim direction (and the
// displayed camera) every frame; each tick the game's own screen cursor is
// placed where that direction projects in the game's real camera, so the
// game's steering and weapon aiming follow it. The game's reticle then shows
// where the guns point (convergence); a ring at the screen centre shows the
// mouse aim.
bool InstallMouseAim(const Config& config);
// Per presented frame, before the ticks run (from OnFrame).
void MouseAimOnFrame();
// From the SetViewPosRot hook in the render pass: `in` is the game's camera
// for this call, `out` the (blended) view about to be shown. Rotates `out`
// around the player's vehicle to look along the aim direction. Returns true
// when it changed `out`.
bool MouseAimView(const void* key, const float in[12], float out[12]);
// True while mouse aim drives the view this frame (HUD uses world-space reticle smoothing then).
bool MouseAimActive();

} // namespace gmhfr
