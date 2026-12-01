#include "hook/effects.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/camera_interp.h"
#include "hook/guard.h"
#include "hook/interp_math.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

extern "C" void GmHfr_EffectDrawStub();

namespace gmhfr {
namespace {

// Per-effect position history (bounding sphere centre, vtbl+0x28).
struct EffectHist {
    const void* key = nullptr;
    std::uint32_t generation = 0;
    std::uint32_t serial = 0; // tick of curr
    const void* vtbl = nullptr; // class of the effect this history belongs to (objects are pooled)
    float prev2[3] = {}, prev[3] = {}, curr[3] = {};
};
constexpr std::uint32_t kTable = 4096; // power of two
constexpr int kProbe = 16;
EffectHist* g_table = nullptr;
float g_cutSq = 3000.0f * 3000.0f; // per-tick move treated as a teleport
bool g_offsetEnabled = false;
// Only whole effects that travel through the world (projectiles) are moved.
// Trails grow and shrink, so their bounds jump (flicker when shifted); effects
// at the player's own mech (muzzle flash, flak, casings) take their position
// from the already-smoothed weapon and would be moved twice.
constexpr std::uintptr_t kTrailVtable = addr::kTrailEffectVtable;
// Per-tick motion within this distance of the camera's motion: attached to the player.
constexpr float kAttachedSq = 4.0f * 4.0f;

bool g_shiftActive = false;
float g_shift[3] = {};
int g_depth = 0;

using SetWorldFn = void(__attribute__((thiscall))*)(void* renderer, const float* m);
SetWorldFn g_setWorld = nullptr;

// FUN_00538130(manager, t): stores the effects draw factor at manager+0x10 and
// draws pass 0; the later passes reuse it. Particle draw components blend each
// particle between its previous and current tick state with it
// (pos = t*curr + (1-t)*prev, FUN_00543990). The game passes a fixed value;
// with the decoupled timeline it gets the presentation alpha instead.
using EffectsDrawFn = void(__attribute__((thiscall))*)(void* manager, float t);
EffectsDrawFn g_effectsDraw = nullptr;
// Particle draw components blend t*curr + (1-t)*prev per particle (arrays at
// draw+0xc / draw+0x10, verified in captures: +0x10 holds the previous tick's
// +0xc). The game always passes 0 (previous state); the presentation alpha
// gives exact per-particle interpolation.
bool g_particleAlpha = true;
float g_lastNativeT = -1.0f;
// manager+0x10 is not render-only: the simulation reads it too (deterministic
// replays diverged while it held the presentation alpha between frames). It
// carries the alpha only during the render pass and the game's own value
// (the factor the game passes, 0) everywhere else.
bool g_factorSet = false;
float g_factorSaved = 0.0f;

std::uint32_t g_statShifted = 0;

EffectHist* Find(const void* key, bool& created) {
    std::uint32_t h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(key)) >> 3;
    h ^= h >> 13;
    h *= 0x9e3779b1u;
    EffectHist* freeSlot = nullptr;
    for (int i = 0; i < kProbe; ++i) {
        EffectHist& e = g_table[(h + i) & (kTable - 1)];
        const bool fresh = e.key != nullptr && e.generation == g_timeline.generation &&
                           g_timeline.tickSerial - e.serial <= 4;
        if (fresh && e.key == key) {
            created = false;
            return &e;
        }
        if (!fresh && freeSlot == nullptr) freeSlot = &e;
    }
    if (freeSlot == nullptr) return nullptr;
    created = true;
    freeSlot->key = key;
    return freeSlot;
}

} // namespace
} // namespace gmhfr

using namespace gmhfr;

extern "C" void __cdecl GmHfr_OnEffectDraw(std::uint8_t* effect) {
    ++g_depth;
    g_shiftActive = false;
    // Trace: every effect draw (finds effects drawn only on frames that ran a tick).
    if (g_trace.active && effect != nullptr && Readable(effect, 4))
        Log("ED obj=%p vt=%p d=%d", effect, *reinterpret_cast<void**>(effect), g_depth);
    if (effect == nullptr || !g_timeline.inRender || !g_timeline.active || g_table == nullptr) return;
    if (!Readable(effect, 0xa4)) return;
    auto** vtbl = *reinterpret_cast<void***>(effect);
    // Unknown object: never call through a vtable that is not the game's.
    if (!IsGameVtable(vtbl, addr::kEffectBoundsSlot + 1)) return;
    using BoundsFn = void(__attribute__((thiscall))*)(void* self, float* centre, float* radius);
    float c[3] = {}, r = 0.0f;
    reinterpret_cast<BoundsFn>(vtbl[addr::kEffectBoundsSlot])(effect, c, &r);
    // Capture: component classes of particle-system effects (draw +0xa0, +0x9c).
    if (g_trace.active && reinterpret_cast<std::uintptr_t>(vtbl) == addr::kParticleEffectVtable) {
        auto* draw = *reinterpret_cast<std::uint8_t**>(effect + 0xa0);
        auto* other = *reinterpret_cast<std::uint8_t**>(effect + 0x9c);
        Log("EC obj=%p at=(%.1f %.1f %.1f) draw=%p dvt=%p other=%p ovt=%p def=%p", effect, c[0], c[1], c[2], draw,
            draw ? *reinterpret_cast<void**>(draw) : nullptr, other, other ? *reinterpret_cast<void**>(other) : nullptr,
            *reinterpret_cast<void**>(effect + 0x94));
    }
    // Capture: the draw component's two per-particle position arrays (+0xc and
    // +0x10, 12-byte entries; blended as t*[+0xc] + (1-t)*[+0x10] by the draw).
    if (g_trace.active && reinterpret_cast<std::uintptr_t>(vtbl) == addr::kParticleEffectVtable) {
        auto* draw = *reinterpret_cast<std::uint8_t**>(effect + 0xa0);
        if (draw != nullptr && Readable(draw, 0x40)) {
            auto* info = *reinterpret_cast<std::uint8_t**>(draw + 0x2c);
            const auto* a = *reinterpret_cast<float**>(draw + 0xc);
            const auto* b = *reinterpret_cast<float**>(draw + 0x10);
            const auto* s1 = *reinterpret_cast<std::int32_t**>(draw + 0x14);
            const auto* s2 = *reinterpret_cast<std::int32_t**>(draw + 0x18);
            const std::int32_t n = info != nullptr && Readable(info, 8) ? *reinterpret_cast<std::int32_t*>(info + 4) : 0;
            if (a != nullptr && b != nullptr && s1 != nullptr && s2 != nullptr && n > 0 && n < 4096 &&
                Readable(a, n * 12) && Readable(b, n * 12) && Readable(s1, n * 4) && Readable(s2, n * 4)) {
                // Per draw: how many particles are alive in each state array (2 = alive).
                int alive1 = 0, alive2 = 0, both = 0;
                for (std::int32_t i = 0; i < n; ++i) {
                    alive1 += s1[i] == 2;
                    alive2 += s2[i] == 2;
                    both += s1[i] == 2 && s2[i] == 2;
                }
                Log("PC obj=%p dvt=%p n=%d s1=%d s2=%d both=%d", effect, *reinterpret_cast<void**>(draw), n, alive1,
                    alive2, both);
                int shown = 0;
                for (std::int32_t i = 0; i < n && shown < 3; ++i) {
                    if (s1[i] != 2 || s2[i] != 2) continue;
                    ++shown;
                    Log("P obj=%p dvt=%p n=%d i=%d A=(%.2f %.2f %.2f) B=(%.2f %.2f %.2f)", effect,
                        *reinterpret_cast<void**>(draw), n, i, a[i * 3], a[i * 3 + 1], a[i * 3 + 2], b[i * 3],
                        b[i * 3 + 1], b[i * 3 + 2]);
                }
            }
        }
    }
    bool created = false;
    EffectHist* e = Find(effect, created);
    if (e == nullptr) return;
    const std::uint32_t serial = g_timeline.tickSerial;
    if (reinterpret_cast<std::uintptr_t>(vtbl) == kTrailVtable) return; // trails: hook/trails.cpp
    if (created || e->generation != g_timeline.generation || e->vtbl != vtbl) {
        e->vtbl = vtbl;
        e->generation = g_timeline.generation;
        e->serial = serial;
        std::memcpy(e->prev2, c, sizeof(c));
        std::memcpy(e->prev, c, sizeof(c));
        std::memcpy(e->curr, c, sizeof(c));
    } else if (e->serial != serial) {
        if (serial - e->serial == 1) {
            std::memcpy(e->prev2, e->prev, sizeof(c));
            std::memcpy(e->prev, e->curr, sizeof(c));
        } else {
            std::memcpy(e->prev2, c, sizeof(c));
            std::memcpy(e->prev, c, sizeof(c));
        }
        e->serial = serial;
    }
    std::memcpy(e->curr, c, sizeof(c));
    // Attached to the player's mech (moves exactly with the camera): its
    // position comes from the already-smoothed weapon, so leave it alone.
    {
        float camPos[3], camDelta[3];
        const int vp = ActiveViewport();
        if (MainCameraMotion(vp < 0 ? 0 : vp, camPos, camDelta)) {
            const float m[3] = {e->curr[0] - e->prev[0], e->curr[1] - e->prev[1], e->curr[2] - e->prev[2]};
            if (DistanceSquared(m, camDelta) < kAttachedSq) return;
        }
    }
    if (DistanceSquared(e->prev, e->curr) > g_cutSq || DistanceSquared(e->prev2, e->prev) > g_cutSq) {
        std::memcpy(e->prev2, e->curr, sizeof(c));
        std::memcpy(e->prev, e->curr, sizeof(c));
    }
    float d[3];
    for (int i = 0; i < 3; ++i) d[i] = Blend3(e->prev2[i], e->prev[i], e->curr[i], g_timeline.w) - e->curr[i];
    if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 1e-6f) return;
    if (!g_offsetEnabled) {
        if (g_trace.active)
            Log("E obj=%p vt=%p at=(%.1f %.1f %.1f) r=%.1f would=(%.2f %.2f %.2f)", effect, static_cast<void*>(vtbl), c[0],
                c[1], c[2], r, d[0], d[1], d[2]);
        return;
    }
    std::memcpy(g_shift, d, sizeof(d));
    g_shiftActive = true;
    ++g_statShifted;
    if (g_trace.active)
        Log("E obj=%p vt=%p at=(%.1f %.1f %.1f) r=%.1f shift=(%.2f %.2f %.2f)", effect, static_cast<void*>(vtbl), c[0],
            c[1], c[2], r, d[0], d[1], d[2]);
}

extern "C" void __cdecl GmHfr_AfterEffectDraw() {
    if (g_depth > 0) --g_depth;
    g_shiftActive = false;
}

extern "C" void __attribute__((thiscall)) GmHfr_EffectsDrawHook(void* manager, float t) {
    if (g_trace.active && t != g_lastNativeT) {
        g_lastNativeT = t;
        Log("T effects draw factor (native) = %.3f", t);
    }
    if (!g_particleAlpha || !g_timeline.active) {
        g_effectsDraw(manager, t);
        return;
    }
    // The draw stores t at manager+0x10; keep the game's value to put back after the frame.
    if (!g_factorSet) g_factorSaved = t;
    g_factorSet = true;
    g_effectsDraw(manager, g_timeline.alpha);
}

// Renderer_SetWorldMatrix (thiscall, row-major 4x4, translation in row 3).
extern "C" void __attribute__((thiscall)) GmHfr_SetWorldMatrixHook(void* renderer, const float* m) {
    if (!g_shiftActive || m == nullptr) {
        g_setWorld(renderer, m);
        return;
    }
    float shifted[16];
    std::memcpy(shifted, m, sizeof(shifted));
    shifted[12] += g_shift[0];
    shifted[13] += g_shift[1];
    shifted[14] += g_shift[2];
    g_setWorld(renderer, shifted);
}

namespace gmhfr {

void EffectsBeginRender() {
    // Render passes 1-4 (renderer callbacks) reuse manager+0x10.
    if (!g_particleAlpha || !g_timeline.active) return;
    auto* manager = *reinterpret_cast<std::uint8_t**>(addr::kEffectsManager);
    if (manager == nullptr || !Writable(manager + 0x10, 4)) return;
    auto& factor = *reinterpret_cast<float*>(manager + 0x10);
    if (!g_factorSet) g_factorSaved = factor;
    g_factorSet = true;
    factor = g_timeline.alpha;
}

void EffectsEndRender() {
    if (!g_factorSet) return;
    g_factorSet = false;
    auto* manager = *reinterpret_cast<std::uint8_t**>(addr::kEffectsManager);
    if (manager == nullptr || !Writable(manager + 0x10, 4)) return;
    *reinterpret_cast<float*>(manager + 0x10) = g_factorSaved;
}

bool EffectShift(float delta[3]) {
    if (!g_shiftActive) return false;
    std::memcpy(delta, g_shift, sizeof(g_shift));
    return true;
}

void ResetEffects() {
    if (g_table != nullptr)
        for (std::uint32_t i = 0; i < kTable; ++i) g_table[i].key = nullptr;
}

bool InstallEffects(const Config& config) {
    g_offsetEnabled = config.effects;
    g_particleAlpha = config.particles;
    g_cutSq = static_cast<float>(config.maxDistance * 15.0);
    g_cutSq *= g_cutSq;
    g_table = static_cast<EffectHist*>(
        VirtualAlloc(nullptr, sizeof(EffectHist) * kTable, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (g_table == nullptr) return false;
    void* fx = MakeTrampoline(addr::kEffectsDraw, addr::kEffectsDrawPrologueLen);
    if (fx == nullptr) return false;
    g_effectsDraw = reinterpret_cast<EffectsDrawFn>(fx);
    if (!WriteJump(addr::kEffectsDraw, reinterpret_cast<void*>(&GmHfr_EffectsDrawHook), addr::kEffectsDrawPrologueLen))
        return false;
    void* trampoline = MakeTrampoline(addr::kSetWorldMatrix, addr::kSetWorldMatrixPrologueLen);
    if (trampoline == nullptr) return false;
    g_setWorld = reinterpret_cast<SetWorldFn>(trampoline);
    if (!WriteJump(addr::kSetWorldMatrix, reinterpret_cast<void*>(&GmHfr_SetWorldMatrixHook),
                   addr::kSetWorldMatrixPrologueLen))
        return false;
    return WriteCall(addr::kEffectDrawCall, reinterpret_cast<void*>(&GmHfr_EffectDrawStub), addr::kEffectDrawCallLen);
}

} // namespace gmhfr
