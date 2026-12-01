#pragma once

#include "common/config.h"

namespace gmhfr {

// HUD scaling. The in-game HUD (sprite batches drawn from the HUD code,
// 0x43e000..0x448000) uses fixed pixel sizes: at 2560x1440 it is a third of
// its size at 1024x768. At each batch's End, before the vertices are drawn,
// the quads are grouped into clusters (nearby quads: one panel, one word) and
// scaled by `screen height / reference`:
//   - fixed parts grow from their nearest screen edge / corner / centre;
//   - parts that follow the world (reticle, enemy markers) grow around their
//     own centre and keep their position.
// Menus and the pause screen (front-end code) are not touched.
bool InstallHudScale(const Config& config);
// [test] diag_hud_ms: log every HUD batch of the frame with this serial.
void HudScaleLogFrame(int frameSerial);

} // namespace gmhfr
