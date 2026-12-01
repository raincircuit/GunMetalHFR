#pragma once

#include "common/config.h"

#include <cstdint>

namespace gmhfr {

// Widescreen for the main 3D view (FUN_0054b510, called by CGame_Frame per
// viewport). Its projection is already Hor+ (horizontal = scale * aspect,
// vertical = scale), but the game passes the menu's aspect (Normal 4:3,
// Cinema 16:9) and measures the viewport as if the monitor were physically
// 4:3, so it stretches, pillarboxes or letterboxes. Here both are the
// viewport's own width / height: square pixels, nothing cut, nothing
// stretched. HUD, radar and menus are not changed.
bool InstallWidescreen(const Config& config);
// SetProjection (called through the camera layer's detour, or this module's
// own): the radar disc gets the viewport's real aspect and no letterbox, like
// the main view. Other callers (front end, overhead map) are unchanged.
void WidescreenSetProjection(float& aspect, std::int32_t& x, std::int32_t& y, std::uint32_t& w, std::uint32_t& h,
                             std::uintptr_t caller);
void WidescreenSetProjectionDone();

} // namespace gmhfr
