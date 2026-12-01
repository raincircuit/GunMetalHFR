#include "hook/hud_interp.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/camera_interp.h"
#include "hook/mouse_aim.h"
#include "hook/interp_math.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"

#include <cstdint>
#include <cmath>
#include <cstdio>

// The HUD runs once per presented frame (from a render callback) and projects
// world points with WorldToScreen (FUN_0054b0c0) through the view matrix the
// interpolated camera just set. The points themselves (the player's aim point,
// the corners of each target marker) are simulation state and only move once
// per tick, so on screen they step at 25 Hz against a smoothly moving camera.
//
// The redirected call sites shift each point back along its last tick motion:
//   p' = p - (1 - alpha) * (p_tick - p_prevtick)
// which is lerp(prev, curr, alpha) for a tick-constant p, while any per-frame
// variation the game adds (distance-based marker scale) passes through.
// Points carry no identity, so each one is matched to the nearest point the
// same call site produced recently.

namespace gmhfr {
namespace {

using ProjectFn = int(__cdecl*)(const float* world, float* screen);
const ProjectFn kProject = reinterpret_cast<ProjectFn>(addr::kWorldToScreen);

constexpr int kSites = 7;
constexpr const std::uint32_t (&kSiteVa)[kSites] = addr::kHudProjectCalls;
constexpr int kSlots = 32;

struct Slot {
    bool used = false;
    std::uint32_t generation = 0;
    std::uint32_t tick = 0;     // tick whose first sighting is `anchor`
    std::uint32_t lastFrame = 0;
    float anchor[3] = {};       // first input seen during `tick`
    float last[3] = {};         // latest input
    float motion[3] = {};       // anchor(tick) - anchor(tick - 1)
    float motion2[3] = {};      // anchor(tick - 1) - anchor(tick - 2)
};

Slot g_slots[kSites][kSlots];
float g_maxDistanceSq = 200.0f * 200.0f;
float g_matchRadiusSq = 200.0f * 200.0f;
// The aim point can sit far down the view ray, where a camera turn moves it a
// long way per tick; it is a single point per HUD, so matching is unambiguous.
constexpr float kReticleDistanceSq = 20000.0f * 20000.0f;

std::uint64_t g_statShifted = 0, g_statNew = 0, g_statSnap = 0, g_statRaw = 0;

// The reticle's aim point lies along the view ray, far out, and swings with
// the camera when it turns (most of all at the screen edges, where the cursor
// turns the view). A straight world-space blend cuts the chord of that arc and
// pulls the reticle toward the centre mid-tick. Instead it is blended in the
// main camera's frame: local = R (p - pos) per tick, shown = Rs^T local + ps.
// A point fixed relative to the camera then stays fixed on screen.
// The aim point is a ray hit whose distance jumps between surfaces, and the ray
// does not start at the eye, so blending the distance would curve the reticle's
// screen path. Only the direction from the camera decides the screen position,
// so the unit direction is blended and the current distance is kept.
struct Reticle {
    bool valid = false;
    std::uint32_t generation = 0;
    std::uint32_t tick = 0;
    float anchor[3] = {}; // camera-local direction at its first sighting this tick
    float motion[3] = {}; // anchor(tick) - anchor(tick - 1), camera-local unit direction
    float motion2[3] = {}; // the same one tick earlier
};
Reticle g_reticle[4];
std::uint64_t g_statReticle = 0;
std::uint32_t g_reticleFrame = 0;

void ToLocal(const float rot[9], const float pos[3], const float p[3], float out[3]) {
    const float d[3] = {p[0] - pos[0], p[1] - pos[1], p[2] - pos[2]};
    for (int r = 0; r < 3; ++r) out[r] = rot[r * 3] * d[0] + rot[r * 3 + 1] * d[1] + rot[r * 3 + 2] * d[2];
}

void ToWorld(const float rot[9], const float pos[3], const float l[3], float out[3]) {
    for (int c = 0; c < 3; ++c) out[c] = pos[c] + rot[c] * l[0] + rot[3 + c] * l[1] + rot[6 + c] * l[2];
}

bool ShiftReticle(const float* world, float out[3]) {
    int vp = ActiveViewport();
    if (vp < 0 || vp > 3) vp = 0;
    float tickPos[3], tickRot[9], shownPos[3], shownRot[9];
    if (!MainCameraPoses(vp, tickPos, tickRot, shownPos, shownRot)) return false;
    if (!IsRotation(tickRot, 0.02f) || !IsRotation(shownRot, 0.02f)) return false;
    float local[3];
    ToLocal(tickRot, tickPos, world, local);
    const float dist = std::sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
    if (dist < 1.0e-3f) return false;
    for (float& c : local) c /= dist;
    Reticle& r = g_reticle[vp];
    const std::uint32_t tick = g_timeline.tickSerial;
    if (!r.valid || r.generation != g_timeline.generation || r.tick != tick) {
        float m[3] = {local[0] - r.anchor[0], local[1] - r.anchor[1], local[2] - r.anchor[2]};
        const bool consecutive = r.valid && r.generation == g_timeline.generation && tick - r.tick == 1;
        // Chord of 1.0 = 60 degrees per tick: treat as a cut.
        const bool cut = !consecutive || m[0] * m[0] + m[1] * m[1] + m[2] * m[2] > 1.0f;
        if (cut) {
            m[0] = m[1] = m[2] = 0.0f;
            ++g_statSnap;
        }
        for (int k = 0; k < 3; ++k) {
            r.motion2[k] = cut ? 0.0f : r.motion[k];
            r.motion[k] = m[k];
            r.anchor[k] = local[k];
        }
        r.valid = true;
        r.generation = g_timeline.generation;
        r.tick = tick;
    }
    // Blend of the tick states k-2, k-1, k expressed as offsets from state k.
    const float back = g_timeline.w[0] + g_timeline.w[1], back2 = g_timeline.w[0];
    for (int k = 0; k < 3; ++k) local[k] -= back * r.motion[k] + back2 * r.motion2[k];
    const float len = std::sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
    if (len < 1.0e-3f) return false;
    for (float& c : local) c *= dist / len;
    ToWorld(shownRot, shownPos, local, out);
    ++g_statReticle;
    return true;
}

// The reticle draw (FUN_00440190 / FUN_00440310) eases its sprite toward the
// projected aim point with a fixed 0.5 per call: pos += (target - pos) * 0.5.
// Tuned for 25 fps, this hid the aim point's per-tick overshoot at the screen
// edge; at high frame rates it barely filters. The six `fmul [0x5e6898]` operands are
// pointed at a factor recomputed per frame so the filter keeps its native time
// constant: k = 1 - 0.5^(frame_ms / step_ms).
constexpr const auto& kFilterFmul = addr::kHudFilterFmul;
float g_filterK = 0.5f;
// Two HUD animations (reticle spin, target-cursor ease) read the frame delta
// (game+0x4cc), which is now n * step: 0 or 40 ms. They get the presented
// frame time in whole ms instead, with the fraction carried.
constexpr const auto& kFrameDeltaCalls = addr::kHudFrameDeltaCalls;
using FrameDeltaFn = std::uint32_t(__cdecl*)();
const FrameDeltaFn kFrameDelta = reinterpret_cast<FrameDeltaFn>(addr::kGetFrameDelta);
std::uint32_t g_hudFrameMs = 0;
double g_hudFrameCarry = 0.0;
bool g_filterInstalled = false;

extern "C" std::uint32_t __cdecl GmHfr_HudFrameDelta() {
    if (!g_timeline.active) return kFrameDelta();
    return g_hudFrameMs;
}

int SiteIndex(std::uint32_t ret) {
    for (int i = 0; i < kSites; ++i)
        if (kSiteVa[i] + 5 == ret) return i;
    return -1;
}

Slot* Match(int site, const float p[3]) {
    Slot* best = nullptr;
    float bestD = 0.0f;
    Slot* freeSlot = nullptr;
    Slot* oldest = nullptr;
    const std::uint32_t tick = g_timeline.tickSerial;
    const float radiusSq = site == 0 ? kReticleDistanceSq : g_matchRadiusSq;
    for (Slot& s : g_slots[site]) {
        const bool live = s.used && s.generation == g_timeline.generation && tick - s.tick <= 2;
        if (!live) {
            if (freeSlot == nullptr) freeSlot = &s;
            continue;
        }
        if (oldest == nullptr || s.lastFrame < oldest->lastFrame) oldest = &s;
        // Reach grows with the slot's own motion so fast targets stay matched.
        const float d = DistanceSquared(s.last, p);
        const float reach = radiusSq + 4.0f * (s.motion[0] * s.motion[0] + s.motion[1] * s.motion[1] +
                                               s.motion[2] * s.motion[2]);
        if (d <= reach && (best == nullptr || d < bestD)) {
            best = &s;
            bestD = d;
        }
    }
    if (best != nullptr) return best;
    Slot* s = freeSlot != nullptr ? freeSlot : oldest;
    if (s == nullptr) s = &g_slots[site][0];
    s->used = true;
    s->generation = g_timeline.generation;
    s->tick = tick;
    s->lastFrame = g_timeline.frameSerial;
    for (int k = 0; k < 3; ++k) {
        s->anchor[k] = s->last[k] = p[k];
        s->motion[k] = s->motion2[k] = 0.0f;
    }
    ++g_statNew;
    return nullptr;
}

} // namespace
} // namespace gmhfr

extern "C" {
std::uint8_t* g_gmhfrHudPlayer = nullptr;
}
extern "C" void GmHfr_HudReticleStub();

using namespace gmhfr;

extern "C" int __cdecl GmHfr_HudProject(const float* world, float* screen) {
    const std::uint32_t ret = reinterpret_cast<std::uint32_t>(__builtin_return_address(0));
    const int site = SiteIndex(ret);
    if (site < 0 || world == nullptr || !g_timeline.active || !g_timeline.inRender) {
        ++g_statRaw;
        return kProject(world, screen);
    }
    if (site == 0) g_reticleFrame = g_timeline.frameSerial;
    // With mouse aim the reticle marks a world point (gun convergence), not a
    // camera-fixed one, so it uses the world-space path below.
    if (site == 0 && !MouseAimActive()) {
        float shifted[3];
        if (ShiftReticle(world, shifted)) {
            // screen == hud + 0xd10; the drawn sprite eases toward it at hud + 0xd34 (last frame's value).
            const float* hud = screen - 0xd10 / 4;
            const float drawn[2] = {hud[0xd34 / 4], hud[0xd38 / 4]};
            const int r = kProject(shifted, screen);
            if (g_trace.active) {
                float raw[3];
                kProject(world, raw);
                Log("R scr=(%.2f %.2f) raw=(%.2f %.2f) drawn=(%.2f %.2f) k=%.3f", screen[0], screen[1], raw[0],
                    raw[1], drawn[0], drawn[1], g_filterK);
            }
            return r;
        }
    }
    Slot* s = Match(site, world);
    if (s == nullptr) return kProject(world, screen);

    const std::uint32_t tick = g_timeline.tickSerial;
    if (s->tick != tick) {
        float m[3] = {world[0] - s->anchor[0], world[1] - s->anchor[1], world[2] - s->anchor[2]};
        const bool consecutive = tick - s->tick == 1;
        const bool teleport =
            m[0] * m[0] + m[1] * m[1] + m[2] * m[2] > (site == 0 ? kReticleDistanceSq : g_maxDistanceSq);
        if (!consecutive || teleport) {
            m[0] = m[1] = m[2] = 0.0f;
            ++g_statSnap;
        }
        for (int k = 0; k < 3; ++k) {
            s->motion2[k] = (!consecutive || teleport) ? 0.0f : s->motion[k];
            s->motion[k] = m[k];
            s->anchor[k] = world[k];
        }
        s->tick = tick;
    }
    for (int k = 0; k < 3; ++k) s->last[k] = world[k];
    s->lastFrame = g_timeline.frameSerial;

    const float back = g_timeline.w[0] + g_timeline.w[1], back2 = g_timeline.w[0];
    const float shifted[3] = {world[0] - back * s->motion[0] - back2 * s->motion2[0],
                              world[1] - back * s->motion[1] - back2 * s->motion2[1],
                              world[2] - back * s->motion[2] - back2 * s->motion2[2]};
    ++g_statShifted;
    if (g_trace.active)
        Log("H site=%d in=(%.2f %.2f %.2f) out=(%.2f %.2f %.2f)", site, world[0], world[1], world[2],
            shifted[0], shifted[1], shifted[2]);
    return kProject(shifted, screen);
}

namespace gmhfr {

bool InstallHudInterpolation(const Config& config) {
    const float d = static_cast<float>(config.maxDistance);
    g_maxDistanceSq = d * d;
    g_matchRadiusSq = d * d;
    for (std::uint32_t va : kSiteVa) {
        const void* target = va == kSiteVa[0] ? reinterpret_cast<const void*>(&GmHfr_HudReticleStub)
                                              : reinterpret_cast<const void*>(&GmHfr_HudProject);
        if (!RedirectCall(va, target)) return false;
    }
    for (std::uint32_t va : kFrameDeltaCalls)
        if (!RedirectCall(va, reinterpret_cast<const void*>(&GmHfr_HudFrameDelta))) return false;
    const std::uint32_t operand = reinterpret_cast<std::uint32_t>(&g_filterK);
    for (std::uint32_t va : kFilterFmul)
        if (!WriteCode(va + 2, &operand, sizeof(operand))) return false;
    g_filterInstalled = true;
    return true;
}

std::uint32_t HudReticleFrame() { return g_reticleFrame; }

void HudOnFrame() {
    if (!g_timeline.active || !g_filterInstalled) {
        g_filterK = 0.5f;
        return;
    }
    // The ease (0.5 per 25 Hz frame) only hid the target's per-tick steps. The
    // interpolated target is already smooth, and easing it again added ~40 ms
    // of reticle lag on top of the one-tick interpolation (measured: drawn
    // reticle 75-80 ms behind the game's aim point instead of 40). k = 1 draws
    // the smoothed target directly: the same lag as the stock game.
    g_filterK = 1.0f;
    g_hudFrameCarry += g_timeline.frameMs;
    g_hudFrameMs = static_cast<std::uint32_t>(g_hudFrameCarry);
    g_hudFrameCarry -= g_hudFrameMs;
}

void ResetHudInterpolation() {
    for (auto& site : g_slots)
        for (Slot& s : site) s.used = false;
    for (Reticle& r : g_reticle) r.valid = false;
}

std::string DescribeHudStats() {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "hud[reticle=%llu shift=%llu new=%llu snap=%llu raw=%llu]",
                  static_cast<unsigned long long>(g_statReticle),
                  static_cast<unsigned long long>(g_statShifted), static_cast<unsigned long long>(g_statNew),
                  static_cast<unsigned long long>(g_statSnap), static_cast<unsigned long long>(g_statRaw));
    g_statReticle = g_statShifted = g_statNew = g_statSnap = g_statRaw = 0;
    return buf;
}

} // namespace gmhfr
