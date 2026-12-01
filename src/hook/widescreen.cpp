#include "hook/widescreen.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/patch.h"

#include <cstdint>

namespace gmhfr {
namespace {

using ViewProjectionFn = void(__cdecl*)(std::int32_t mode, float aspect, std::int32_t x, std::int32_t y,
                                        std::uint32_t w, std::uint32_t h, float scale, float zNear, float zFar,
                                        std::uint32_t flags);
ViewProjectionFn g_viewProjection = nullptr; // trampoline
std::uint32_t g_logged = 0;
bool g_enabled = false;
int g_wantW = 0, g_wantH = 0;
using ModeCountFn = int(__attribute__((thiscall))*)(void* renderer, int a, int b, int flag);
using ModeSizeFn = void(__attribute__((thiscall))*)(void* renderer, int a, int b, int index, int* w, int* h);
const ModeCountFn kModeCountFn = reinterpret_cast<ModeCountFn>(addr::kModeCount);
const ModeSizeFn kModeSizeFn = reinterpret_cast<ModeSizeFn>(addr::kModeSize);
float g_testScale = 1.0f; // [test] disable bit 4: exaggerate (diagnostics)

} // namespace
} // namespace gmhfr

using namespace gmhfr;

// FUN_0054b420(mode, w, h): the viewport's shape on screen, computed for a
// physically 4:3 (mode 0) or 16:9 (mode 1) monitor. Square pixels instead.
extern "C" float __cdecl GmHfr_ViewShape(std::int32_t, std::uint32_t w, std::uint32_t h) {
    return h != 0 ? static_cast<float>(w) / static_cast<float>(h) : 4.0f / 3.0f;
}

// Startup: after counting the modes, point the saved index at the requested size.
extern "C" int __attribute__((thiscall)) GmHfr_ModeCount(void* renderer, int a, int b, int flag) {
    const int count = kModeCountFn(renderer, a, b, flag);
    if (g_wantW <= 0) return count;
    auto* game = *reinterpret_cast<std::uint8_t**>(static_cast<std::uintptr_t>(addr::kGameSingleton));
    auto* fe = game ? *reinterpret_cast<std::uint8_t**>(game + 0x35c) : nullptr;
    if (fe == nullptr) return count;
    for (int i = 0; i < count; ++i) {
        int w = 0, h = 0;
        kModeSizeFn(renderer, 0, 0, i, &w, &h);
        if (w == g_wantW && h == g_wantH) {
            Log("display: resolution %dx%d (mode %d of %d, saved %d)", w, h, i, count,
                *reinterpret_cast<int*>(fe + 0x1230));
            *reinterpret_cast<int*>(fe + 0x1230) = i;
            return count;
        }
    }
    Log("display: resolution %dx%d not offered (%d modes); keeping the game's choice", g_wantW, g_wantH, count);
    return count;
}


extern "C" void __cdecl GmHfr_ViewProjection(std::int32_t mode, float aspect, std::int32_t x, std::int32_t y,
                                             std::uint32_t w, std::uint32_t h, float scale, float zNear, float zFar,
                                             std::uint32_t flags) {
    if (w != 0 && h != 0) {
        const float real = static_cast<float>(w) / static_cast<float>(h);
        static std::uint32_t s_w = 0, s_h = 0, s_flags = 0;
        static float s_aspect = 0.0f, s_scale = 0.0f;
        static std::int32_t s_mode = -1;
        if (g_logged < 16 && (w != s_w || h != s_h || flags != s_flags || aspect != s_aspect || mode != s_mode ||
                              scale != s_scale)) {
            ++g_logged;
            Log("widescreen: view mode=%d %ux%u at %d,%d aspect %.3f -> %.3f scale=%.3f flags=%08x", mode, w, h, x, y,
                aspect, real, scale, flags);
            s_w = w; s_h = h; s_flags = flags; s_aspect = aspect; s_mode = mode; s_scale = scale;
        }
        aspect = real * g_testScale;
    }
    g_viewProjection(mode, aspect, x, y, w, h, scale, zNear, zFar, flags);
}

namespace gmhfr {

// The radar (FUN_0043d3d0) draws its 3D disc into a square viewport whose side
// is a quarter of the screen width (first call), then restores the screen
// projection (second call, unchanged). On screens wider than 4:3 the square
// is sized from a 4:3 screen of the same height instead, centred where it was,
// so the radar looks exactly as in the unmodified game at 4:3.
void WidescreenSetProjection(float&, std::int32_t& x, std::int32_t& y, std::uint32_t& w, std::uint32_t& h,
                             std::uintptr_t caller) {
    if (!g_enabled || w == 0 || h == 0 || caller != addr::kRadarProjectionReturns[0]) return;
    using ScreenSizeFn = std::uint32_t(__cdecl*)();
    const std::uint32_t sw = reinterpret_cast<ScreenSizeFn>(addr::kScreenWidth)();
    const std::uint32_t sh = reinterpret_cast<ScreenSizeFn>(addr::kScreenHeight)();
    if (sw == 0 || sh == 0 || sw * 3 <= sh * 4) return; // 4:3 or narrower: as the game draws it
    const double k = (sh * 4.0 / 3.0) / sw;
    const std::uint32_t nw = static_cast<std::uint32_t>(w * k) & ~1u, nh = static_cast<std::uint32_t>(h * k) & ~1u;
    if (g_logged < 4) {
        ++g_logged;
        Log("widescreen: radar viewport %ux%u at %d,%d -> %ux%u at %d,%d", w, h, x, y, nw, nh,
            x + static_cast<std::int32_t>((w - nw) / 2), y);
    }
    x += static_cast<std::int32_t>((w - nw) / 2);
    w = nw;
    h = nh;
}

void WidescreenSetProjectionDone() {}

bool InstallWidescreen(const Config& config) {
    g_wantW = config.resolutionWidth;
    g_wantH = config.resolutionHeight;
    if (g_wantW > 0 && !RedirectCall(addr::kModeCountCall, reinterpret_cast<const void*>(&GmHfr_ModeCount))) return false;
    if (!config.widescreen) return true;
    g_enabled = true;
    if (config.testDisable & 4) g_testScale = 2.0f;
    void* t = MakeTrampoline(addr::kViewProjection, addr::kViewProjectionPrologueLen);
    if (t == nullptr) return false;
    g_viewProjection = reinterpret_cast<ViewProjectionFn>(t);
    // The shape call (+0x15) lies after the 7-byte prologue copied to the trampoline.
    if (!RedirectCall(addr::kViewShapeCall, reinterpret_cast<const void*>(&GmHfr_ViewShape))) return false;
    return WriteJump(addr::kViewProjection, reinterpret_cast<void*>(&GmHfr_ViewProjection),
                     addr::kViewProjectionPrologueLen);
}

} // namespace gmhfr
