// Release build only (GMHFR_RELEASE): the features that are not part of the release
// (effects, mouse aim, widescreen, test automation) are compiled out. The shipped layers
// call into them at a few points; these stubs are exactly what those calls do when the
// feature is switched off in the full build, which is the configuration that was tested.
#include "hook/autotest.h"
#include "hook/effects.h"
#include "hook/hud_scale.h"
#include "hook/mouse_aim.h"
#include "hook/widescreen.h"

namespace gmhfr {

// effects.cpp with particles/effects off: no draw factor set, no offset, empty table.
bool EffectShift(float*) { return false; }
void ResetEffects() {}
void EffectsBeginRender() {}
void EffectsEndRender() {}

// mouse_aim.cpp with [aim] mode = original: never active, never overrides the view.
void MouseAimOnFrame() {}
bool MouseAimView(const void*, const float*, float*) { return false; }
bool MouseAimActive() { return false; }

// widescreen.cpp with widescreen off: the game's projection is left as it is.
void WidescreenSetProjection(float&, std::int32_t&, std::int32_t&, std::uint32_t&, std::uint32_t&, std::uintptr_t) {}
void WidescreenSetProjectionDone() {}

// hud_scale.cpp diagnostics ([test] diag_hud_ms): nothing to log without HUD scaling.
void HudScaleLogFrame(int) {}

#ifndef GMHFR_RELEASE_TEST
// autotest.cpp without a [test] section: inactive.
void AutotestOnGameplayFrame(double) {}
void AutotestBeforePresent() {}
#endif

} // namespace gmhfr
