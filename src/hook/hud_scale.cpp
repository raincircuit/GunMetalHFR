#include "hook/hud_scale.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/guard.h"
#include "hook/hud_textures.h"
#include "hook/patch.h"
#include "hook/timeline.h"

#include <cstdint>
#include <cstring>

namespace gmhfr {
namespace {

using SpriteBeginFn = void(__attribute__((thiscall))*)(void* batch, int sheet);
using SpriteEndFn = void(__attribute__((thiscall))*)(void* batch);
using ScreenSizeFn = std::uint32_t(__cdecl*)();
SpriteBeginFn g_begin = nullptr;
SpriteEndFn g_end = nullptr;
using MenuTextDrawFn = void(__attribute__((thiscall))*)(void* text, void* frontEnd);
MenuTextDrawFn g_menuText = nullptr;
const ScreenSizeFn kScreenWidthFn = reinterpret_cast<ScreenSizeFn>(addr::kScreenWidth);
const ScreenSizeFn kScreenHeightFn = reinterpret_cast<ScreenSizeFn>(addr::kScreenHeight);

bool g_scaleOn = false;
double g_reference = 768.0; // screen height the HUD looks right at
double g_fixedScale = 0.0;  // > 0: explicit scale instead of height / reference
std::uintptr_t g_caller = 0;
int g_logFrame = -1;

// Batches drawn at world positions (scaled around their own centre). Return
// addresses of their Begin calls.
constexpr std::uintptr_t kPositional[] = {0x00440ed8, 0x0044114d, 0x004411e9, 0x00441236,
                                          0x00441286, 0x0044161b, 0x004475f0, 0x00447998};
constexpr std::uintptr_t kHudBegin = 0x0043e000, kHudEnd = 0x00448000;

constexpr int kMaxQuads = 512 / 4;
struct Box {
    float x0, y0, x1, y1;
};

bool Positional(std::uintptr_t caller) {
    for (std::uintptr_t c : kPositional)
        if (c == caller) return true;
    return false;
}

void Scale(std::uint8_t* verts, int count, int stride, bool positional) {
    const float w = static_cast<float>(kScreenWidthFn()), h = static_cast<float>(kScreenHeightFn());
    if (w <= 0.0f || h <= 0.0f) return;
    const float s = static_cast<float>(g_fixedScale > 0.0 ? g_fixedScale : h / g_reference);
    if (s > 0.999f && s < 1.001f) return;
    const int quads = count / 4;
    if (quads <= 0 || quads > kMaxQuads) return;
    Box box[kMaxQuads];
    int group[kMaxQuads];
    for (int q = 0; q < quads; ++q) {
        Box& b = box[q];
        b.x0 = b.y0 = 1e9f;
        b.x1 = b.y1 = -1e9f;
        for (int k = 0; k < 4; ++k) {
            const float* p = reinterpret_cast<const float*>(verts + (q * 4 + k) * stride);
            if (p[0] < b.x0) b.x0 = p[0];
            if (p[0] > b.x1) b.x1 = p[0];
            if (p[1] < b.y0) b.y0 = p[1];
            if (p[1] > b.y1) b.y1 = p[1];
        }
        group[q] = q;
    }
    // Cluster quads that touch or nearly touch (letters of a word, parts of a panel).
    constexpr float kGap = 6.0f;
    auto root = [&](int i) {
        while (group[i] != i) i = group[i] = group[group[i]];
        return i;
    };
    for (int a = 0; a < quads; ++a)
        for (int b = a + 1; b < quads; ++b) {
            const Box& p = box[a];
            const Box& q = box[b];
            if (p.x0 - kGap <= q.x1 && q.x0 - kGap <= p.x1 && p.y0 - kGap <= q.y1 && q.y0 - kGap <= p.y1) {
                const int ra = root(a), rb = root(b);
                if (ra != rb) group[ra] = rb;
            }
        }
    Box cluster[kMaxQuads];
    for (int q = 0; q < quads; ++q) cluster[q] = {1e9f, 1e9f, -1e9f, -1e9f};
    for (int q = 0; q < quads; ++q) {
        Box& c = cluster[root(q)];
        if (box[q].x0 < c.x0) c.x0 = box[q].x0;
        if (box[q].y0 < c.y0) c.y0 = box[q].y0;
        if (box[q].x1 > c.x1) c.x1 = box[q].x1;
        if (box[q].y1 > c.y1) c.y1 = box[q].y1;
    }
    for (int q = 0; q < quads; ++q) {
        const Box& c = cluster[root(q)];
        const float cx = 0.5f * (c.x0 + c.x1), cy = 0.5f * (c.y0 + c.y1);
        float ax, ay, sx = s;
        if (positional) {
            ax = cx;
            ay = cy;
        } else {
            ax = cx < w / 3.0f ? 0.0f : (cx > w * 2.0f / 3.0f ? w : w * 0.5f);
            ay = cy < h / 3.0f ? 0.0f : (cy > h * 2.0f / 3.0f ? h : h * 0.5f);
            if (c.x1 - c.x0 > w * 0.5f) sx = 1.0f; // full-width bars keep their width
        }
        for (int k = 0; k < 4; ++k) {
            float* p = reinterpret_cast<float*>(verts + (q * 4 + k) * stride);
            p[0] = ax + (p[0] - ax) * sx;
            p[1] = ay + (p[1] - ay) * s;
        }
    }
}

} // namespace
} // namespace gmhfr

using namespace gmhfr;

extern "C" void __attribute__((thiscall)) GmHfr_SpriteBegin(void* batch, int sheet) {
    g_caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    HudTexturesScope(true); // HUD and menus: sharp text
    g_begin(batch, sheet);
    HudTexturesScope(false);
}

extern "C" void __attribute__((thiscall)) GmHfr_SpriteEnd(void* batch) {
    auto* b = static_cast<std::uint8_t*>(batch);
    const bool hud = g_caller >= kHudBegin && g_caller < kHudEnd;
    if (hud && Readable(b + 0x4b60, 0x10)) {
        const int sheet = *reinterpret_cast<int*>(b + 0x4b60);
        const int count = *reinterpret_cast<int*>(b + 0x4b64);
        auto* verts = *reinterpret_cast<std::uint8_t**>(b + 0x4b6c);
        const bool twoUv = sheet >= 0 && sheet < 0x82 && *reinterpret_cast<int*>(b + sheet * 0x28 + 0x36ec) == 2;
        const int stride = twoUv ? 0x24 : 0x1c;
        if (verts != nullptr && count > 0) {
            if (g_logFrame >= 0 && static_cast<std::uint32_t>(g_logFrame) == g_timeline.frameSerial) {
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (int i = 0; i < count; ++i) {
                    const float* p = reinterpret_cast<const float*>(verts + i * stride);
                    if (p[0] < x0) x0 = p[0];
                    if (p[0] > x1) x1 = p[0];
                    if (p[1] < y0) y0 = p[1];
                    if (p[1] > y1) y1 = p[1];
                }
                Log("hudbatch: caller=%08lx sheet=%d verts=%d stride=%d bbox=(%.0f,%.0f)-(%.0f,%.0f)%s",
                    static_cast<unsigned long>(g_caller), sheet, count, stride, x0, y0, x1, y1,
                    Positional(g_caller) ? " positional" : "");
            }
            if (g_scaleOn) Scale(verts, count, stride, Positional(g_caller));
        }
    }
    HudTexturesScope(true);
    g_caller = 0;
    g_end(batch);
    HudTexturesScope(false);
}

extern "C" void __attribute__((thiscall)) GmHfr_MenuTextDraw(void* text, void* frontEnd) {
    HudTexturesScope(true); // menu font: smooth outlines
    g_menuText(text, frontEnd);
    HudTexturesScope(false);
}

namespace gmhfr {

void HudScaleLogFrame(int frameSerial) { g_logFrame = frameSerial; }

bool InstallHudScale(const Config& config) {
    g_scaleOn = config.hudScale != 0.0;
    InitHudTextures(config);
    if (config.hudScale > 0.0) g_fixedScale = config.hudScale;
    if (!g_scaleOn && !config.hudSharpText && config.testDiagHudAtMs <= 0) return true;
    void* p = MakeTrampoline(addr::kSpriteBegin, addr::kSpriteBeginPrologueLen);
    if (p == nullptr) return false;
    g_begin = reinterpret_cast<SpriteBeginFn>(p);
    if (!WriteJump(addr::kSpriteBegin, reinterpret_cast<void*>(&GmHfr_SpriteBegin), addr::kSpriteBeginPrologueLen))
        return false;
    void* e = MakeTrampoline(addr::kSpriteEnd, addr::kSpriteEndPrologueLen);
    if (e == nullptr) return false;
    g_end = reinterpret_cast<SpriteEndFn>(e);
    if (!WriteJump(addr::kSpriteEnd, reinterpret_cast<void*>(&GmHfr_SpriteEnd), addr::kSpriteEndPrologueLen))
        return false;
    if (!config.hudSharpText) return true;
    void* m = MakeTrampoline(addr::kMenuTextDraw, addr::kMenuTextDrawPrologueLen);
    if (m == nullptr) return false;
    g_menuText = reinterpret_cast<MenuTextDrawFn>(m);
    return WriteJump(addr::kMenuTextDraw, reinterpret_cast<void*>(&GmHfr_MenuTextDraw), addr::kMenuTextDrawPrologueLen);
}

} // namespace gmhfr
