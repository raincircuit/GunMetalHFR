// Engine trails at presentation rate.
//
// A trail (effect vtable 0x5ed0d8) is a ribbon through points recorded at each simulation
// tick; its head is at the vehicle's latest tick position. The vehicle model is drawn
// interpolated and trails that position by up to one tick, so between ticks the ribbon's
// head ran ahead of the jet: the boost flame started at the front of the jet and jumped to
// the back every tick. Short trails (engine flames) are moved with the full interpolated
// transform (rotation too, or the flame twitched in turns) of the vehicle they belong to:
// the nearest blended instance drawn this frame (NearestBlendTransform, world_interp.cpp).
//
// The trail's vertices are in world space. Its draw (FUN_0053c0f0) sets an identity world
// matrix and then applies its state block, which resets the device transform directly, so
// the translation is set right before the ribbon is drawn: the call to VertexBuffer_Draw at
// 0x53c57b is redirected.
#include "hook/trails.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/guard.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"
#include "hook/world_interp.h"

#include <cstdint>
#include <cstring>

namespace gmhfr {
namespace {

constexpr std::uint32_t kTrailDrawSlot = 0x005ed110;   // vtable 0x5ed0d8 slot 14 (draw)
constexpr std::uint32_t kTrailDrawCall = 0x0053c57b;   // call VertexBuffer_Draw inside the draw
constexpr float kTrailVehicleDistance = 1500.0f;       // trail centre to its vehicle's root
// Only short trails (engine flames, bounding radius ~60): long trails (wing streaks, radius
// growing to well over 1000) keep most of their ribbon in the world behind the vehicle;
// moving them with the vehicle made them start in front of the wing.
constexpr float kMaxTrailRadius = 200.0f;

using TrailDrawFn = void(__attribute__((thiscall))*)(void* trail, std::uint32_t a, std::uint32_t b);
const TrailDrawFn kTrailDraw = reinterpret_cast<TrailDrawFn>(0x0053c0f0);
using VertexBufferDrawFn = void(__attribute__((thiscall))*)(void* vb, std::int32_t count);
const VertexBufferDrawFn kVertexBufferDraw = reinterpret_cast<VertexBufferDrawFn>(0x004787d0);
// Renderer_SetWorldMatrix (thiscall(renderer, float m[16]), row-major, translation in row 3).
using SetWorldFn = void(__attribute__((thiscall))*)(void* renderer, const float* m);
const SetWorldFn kSetWorld = reinterpret_cast<SetWorldFn>(addr::kSetWorldMatrix);

bool g_moving = false;   // inside a trail draw with a transform
bool g_worldSet = false; // the ribbon was drawn with our world matrix
float g_world[16] = {};

void* Renderer() { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(addr::kRenderer)); }

} // namespace
} // namespace gmhfr

using namespace gmhfr;

namespace gmhfr {
namespace {

// Long trails (wing jetstreams): ribbon through points[0..n] (`[trail+0xac]`, one pointer per
// position along the trail, index 0 = newest; each holds xyz per strand, 12 bytes apart,
// `[trail+8]` strands). Only the newest point of each strand follows the wing: it is moved
// with the vehicle's blended transform for the draw and put back afterwards.
constexpr int kMaxStrands = 8;
struct HeadSave {
    float* p[kMaxStrands];
    float saved[kMaxStrands][3];
    int count = 0;
};

float* HeadPoint(void* trail, int strand) {
    auto* t = static_cast<std::uint8_t*>(trail);
    if (!Readable(t + 0xac, 4)) return nullptr;
    auto** points = *reinterpret_cast<std::uint8_t***>(t + 0xac);
    if (points == nullptr || !Readable(points, 4) || points[0] == nullptr) return nullptr;
    float* p = reinterpret_cast<float*>(points[0] + strand * 12);
    return Writable(p, 12) ? p : nullptr;
}

int Strands(void* trail) {
    auto* t = static_cast<std::uint8_t*>(trail);
    if (!Readable(t + 8, 4)) return 0;
    const int n = *reinterpret_cast<const std::int32_t*>(t + 8);
    return n > 0 && n <= kMaxStrands ? n : 0;
}

bool MoveHeads(void* trail, HeadSave& save) {
    const int strands = Strands(trail);
    float* first = strands ? HeadPoint(trail, 0) : nullptr;
    float m[16];
    if (first == nullptr || !NearestBlendTransform(first, kTrailVehicleDistance, m)) return false;
    for (int s = 0; s < strands; ++s) {
        float* p = HeadPoint(trail, s);
        if (p == nullptr) break;
        std::memcpy(save.saved[save.count], p, 12);
        save.p[save.count++] = p;
        const float x = p[0], y = p[1], z = p[2];
        p[0] = x * m[0] + y * m[4] + z * m[8] + m[12];
        p[1] = x * m[1] + y * m[5] + z * m[9] + m[13];
        p[2] = x * m[2] + y * m[6] + z * m[10] + m[14];
    }
    if (g_trace.active && save.count > 0) {
        auto** points = *reinterpret_cast<float***>(static_cast<std::uint8_t*>(trail) + 0xac);
        const float* second = Readable(points + 1, 4) && points[1] != nullptr && Readable(points[1], 12) ? points[1] : nullptr;
        Log("TRH obj=%p strands=%d head=(%.1f %.1f %.1f) -> (%.1f %.1f %.1f) next=(%.1f %.1f %.1f)", trail, strands,
            save.saved[0][0], save.saved[0][1], save.saved[0][2], save.p[0][0], save.p[0][1], save.p[0][2],
            second ? second[0] : 0.0f, second ? second[1] : 0.0f, second ? second[2] : 0.0f);
    }
    return save.count > 0;
}

void RestoreHeads(const HeadSave& save) {
    for (int i = 0; i < save.count; ++i) std::memcpy(save.p[i], save.saved[i], 12);
}

} // namespace
} // namespace gmhfr

extern "C" void __attribute__((thiscall)) GmHfr_TrailDraw(void* trail, std::uint32_t a, std::uint32_t b) {
    float m[16];
    bool moved = false;
    bool longTrail = false;
    if (g_timeline.inRender && g_timeline.active && Readable(trail, 4)) {
        auto** vtbl = *reinterpret_cast<void***>(trail);
        if (IsGameVtable(vtbl, addr::kEffectBoundsSlot + 1)) {
            using BoundsFn = void(__attribute__((thiscall))*)(void* self, float* centre, float* radius);
            float c[3] = {}, r = 0.0f;
            reinterpret_cast<BoundsFn>(vtbl[addr::kEffectBoundsSlot])(trail, c, &r);
            longTrail = r >= kMaxTrailRadius;
            moved = !longTrail && NearestBlendTransform(c, kTrailVehicleDistance, m);
            if (g_trace.active) {
                // shift: where the trail's centre moves this frame
                const float d[3] = {c[0] * m[0] + c[1] * m[4] + c[2] * m[8] + m[12] - c[0],
                                    c[0] * m[1] + c[1] * m[5] + c[2] * m[9] + m[13] - c[1],
                                    c[0] * m[2] + c[1] * m[6] + c[2] * m[10] + m[14] - c[2]};
                Log("TR obj=%p at=(%.1f %.1f %.1f) r=%.1f %s shift=(%.2f %.2f %.2f)", trail, c[0], c[1], c[2], r,
                    moved ? "blend" : (r < kMaxTrailRadius ? "raw" : "long"), moved ? d[0] : 0.0f,
                    moved ? d[1] : 0.0f, moved ? d[2] : 0.0f);
            }
        }
    }
    if (longTrail) {
        HeadSave save;
        const bool heads = MoveHeads(trail, save);
        kTrailDraw(trail, a, b);
        if (heads) RestoreHeads(save);
        return;
    }
    if (!moved) {
        kTrailDraw(trail, a, b);
        return;
    }
    std::memcpy(g_world, m, sizeof(m));
    g_moving = true;
    kTrailDraw(trail, a, b);
    g_moving = false;
    if (g_worldSet) { // back to the identity the trail draws with
        g_worldSet = false;
        static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        kSetWorld(Renderer(), kIdentity);
    }
}

// VertexBuffer_Draw (FUN_004787d0, thiscall on the vertex buffer object, 1 argument) as
// called by the trail draw.
extern "C" void __attribute__((thiscall)) GmHfr_TrailDrawPrims(void* vb, std::int32_t count) {
    if (g_moving) {
        kSetWorld(Renderer(), g_world);
        g_worldSet = true;
    }
    kVertexBufferDraw(vb, count);
}

namespace gmhfr {

bool InstallTrails(const Config& config) {
    if (!config.trails) return true;
    const void* wrapper = reinterpret_cast<const void*>(&GmHfr_TrailDraw);
    if (!WriteCode(kTrailDrawSlot, &wrapper, 4)) return false;
    return RedirectCall(kTrailDrawCall, reinterpret_cast<const void*>(&GmHfr_TrailDrawPrims));
}

} // namespace gmhfr
