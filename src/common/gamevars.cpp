#include "common/gamevars.h"

#include <cctype>

namespace gmhfr {
namespace {

using B = GameVarBase;
using T = GameVarType;

// Offsets from the bindings in CGame_ReadGameVars (lea/add before each
// FUN_00564700 call). Path buffers are 0x100 bytes (0x6b4 -> 0x7b4 -> 0x8b4).
constexpr GameVarDef kVars[] = {
    {"Extras.FullScreen", B::kGame, 0xb0, T::kInt, 0},
    {"Extras.MaxFrameRate", B::kFeLink, 0x88, T::kInt, 0},
    {"Extras.VSync", B::kFeLink, 0x8c, T::kInt, 0},
    {"Extras.DisableOcclusionQuery", B::kFeLink, 0x90, T::kInt, 0},
    {"Extras.TripleBuffering", B::kFeLink, 0x98, T::kInt, 0},
    {"Extras.AllModes", B::kFeLink, 0x9c, T::kInt, 0},
    {"Extras.VideoMethod", B::kGame, 0x2e4, T::kInt, 0},
    {"FrontEnd.BypassFrontEnd", B::kGame, 0x2f8, T::kInt, 0},
    {"FrontEnd.DisableInGameFrontEnd", B::kGame, 0x300, T::kInt, 0},
    {"FrontEnd.DisplayLoadStatusBar", B::kGame, 0x304, T::kInt, 0},
    {"FrontEnd.XBoxStaticLoadScreen", B::kGame, 0x308, T::kInt, 0},
    {"FrontEnd.GameDemo", B::kFeLink, 0x12ec, T::kInt, 0},
    {"FrontEnd.MenuSkip", B::kFeLink, 0x12d4, T::kInt, 0},
    {"FrontEnd.LogoSkip", B::kFeLink, 0x12d8, T::kInt, 0},
    {"Graphics.EnableDebugOutput", B::kGame, 0x2fc, T::kInt, 0},
    {"Graphics.AltEnter", B::kGame, 0x610, T::kInt, 0},
    {"Graphics.AllowConfig", B::kFeLink, 0x12e4, T::kInt, 0},
    {"Graphics.ForceValidate", B::kGame, 0xdc, T::kInt, 0},
    {"Graphics.ScreenX", B::kGame, 0xb8, T::kInt, 0},
    {"Graphics.ScreenY", B::kGame, 0xbc, T::kInt, 0},
    {"Graphics.ScreenDepth", B::kGame, 0xc0, T::kInt, 0},
    {"Graphics.nearZ", B::kGame, 0x324, T::kFloat, 0},
    {"Graphics.farZ", B::kGame, 0x328, T::kFloat, 0},
    {"Graphics.nearplaneW", B::kGame, 0x32c, T::kFloat, 0},
    {"Graphics.nearplaneH", B::kGame, 0x330, T::kFloat, 0},
    {"Graphics.MonitorType", B::kGame, 0x334, T::kString, 0x10},  // "4:3" / "16:9"
    {"Graphics.AspectRatio", B::kGame, 0x344, T::kString, 0x10},  // "AUTO", "1.33:1", ...
    {"Level.currentlevelpath", B::kGame, 0x6b4, T::kString, 0x100},
    {"Level.currentworldpath", B::kGame, 0x7b4, T::kString, 0x100},
    {"Level.currentmissionext", B::kGame, 0x8b4, T::kString, 0x20},
    {"Demo.recordDemo", B::kGame, 0x36c, T::kInt, 0},
    {"Demo.playDemo", B::kGame, 0x370, T::kInt, 0},
    {"Demo.dumpDemoAnim", B::kGame, 0x374, T::kInt, 0},
    {"Demo.exitdemoonkeypress", B::kGame, 0x5fc, T::kInt, 0},
    {"Game.maxFrameTime", B::kGame, 0x4c0, T::kInt, 0},
    {"Game.variableUpdate", B::kGame, 0x4c4, T::kInt, 0},
    {"Game.variableUpdateTime", B::kGame, 0x4c8, T::kInt, 0},
};

bool EqualNoCase(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b))) return false;
    return *a == *b;
}

} // namespace

const GameVarDef* GameVars(std::size_t& count) {
    count = sizeof(kVars) / sizeof(kVars[0]);
    return kVars;
}

const GameVarDef* FindGameVar(const char* name) {
    for (const auto& v : kVars)
        if (EqualNoCase(v.name, name)) return &v;
    return nullptr;
}

} // namespace gmhfr
