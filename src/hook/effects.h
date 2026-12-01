#pragma once

#include "common/config.h"

namespace gmhfr {

// Effects (projectiles, trails, particle systems) are drawn by the effects
// manager (FUN_00538440) through each effect's own draw. Their positions only
// change per tick. While an effect draws, everything it draws is offset by
// (interpolated - current) position of the effect: world matrices it sets via
// Renderer_SetWorldMatrix get the offset added to their translation, and mesh
// instances it renders (RenderInstance) are moved by it.
bool InstallEffects(const Config& config);
// True while an effect with a non-zero offset is drawing; fills the offset.
bool EffectShift(float delta[3]);
void ResetEffects();
// Start of a frame's render pass: hand the presentation alpha to the particle draws.
void EffectsBeginRender();
// Puts the game's own draw factor back (called at Present, before any tick).
void EffectsEndRender();

} // namespace gmhfr
