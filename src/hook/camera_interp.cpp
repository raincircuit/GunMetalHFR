#include "hook/camera_interp.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/interp_math.h"
#include "hook/mouse_aim.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"
#include "hook/widescreen.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

// Gun Metal has three view setters that all write the camera globals at
// 0x72f1e0 and the view matrix at 0x72f1f0:
//   SetView(float* pos, c, b, a)          0x54aa40  euler angles (debug/free camera)
//   SetViewMatrix(const float m[16])      0x54afa0  camera classes (chase/cockpit views)
//   SetViewPosRot(const float* pos, rot9) 0x54b000  camera classes
// Each is detoured. A view is kept per (setter, viewport, identity) and blended
// between the last two simulation ticks. The identity is the camera object's
// position pointer for SetViewPosRot and the caller for the other two, so a
// camera switch (mech <-> jet transform, cut-scenes) starts a fresh history
// instead of blending two different cameras.

namespace gmhfr {
namespace {

using SetViewFn = void(__cdecl*)(float* pos, float c, float b, float a);
using SetViewMatrixFn = void(__cdecl*)(const float* m);
using SetViewPosRotFn = void(__cdecl*)(const float* pos, const float* rot);

SetViewFn g_setView = nullptr;
SetViewMatrixFn g_setViewMatrix = nullptr;
SetViewPosRotFn g_setViewPosRot = nullptr;

// The last SetView of a frame leaves the view globals (camera position, view
// matrices) that simulation code reads during the next ticks (e.g. turning
// the aim cursor into a ray). Natively they hold the tick's camera; with
// blending they would hold an alpha-dependent pose. The raw arguments of the
// frame's last call are kept so the authoritative view can be restored.
struct LastView {
    int kind = -1;      // -1: none / last call was not blended
    float pos[3] = {};
    float args[3] = {}; // euler SetView
    float m[16] = {};   // SetViewMatrix
    float rot[9] = {};  // SetViewPosRot
};
LastView g_lastView;
float g_cameraCutDistance = 2000.0f;
float g_maxDistanceSq = 0.0f;
float g_maxAngle = 0.0f;

enum Kind { kEuler = 0, kMatrix = 1, kPosRot = 2, kKinds = 3 };

// pos[3] + either 3 euler angles or a row-major 3x3 rotation.
struct View {
    float pos[3];
    float rot[9];
};

constexpr int kViewports = 4;
constexpr int kSlotsPerViewport = 8;
struct Slot {
    const void* key = nullptr;
    std::uint32_t lastFrame = 0;
    std::uint32_t generation = 0;
    std::uint32_t serial = 0;
    float lastStep = 0.0f;  // raw distance moved by the previous tick (0: unknown)
    float tickPos[3] = {};  // raw position the previous tick ended with
    View prev2{}, prev{}, curr{}; // ticks k-2, k-1, k
};
Slot g_slots[kKinds][kViewports][kSlotsPerViewport];

// Last view shown per viewport, and an optional handoff from it when the
// viewport switches to another camera.
struct Shown {
    bool valid = false;
    Kind kind = kPosRot;
    const void* key = nullptr;
    std::uint32_t frame = 0;
    View view{};
};
struct Handoff {
    bool active = false;
    Kind kind = kPosRot;
    const void* key = nullptr;
    double startMs = 0.0;
    View from{};
};
Shown g_shown[kViewports];
Handoff g_handoff[kViewports];
int g_switchLogs = 0;

std::uint32_t g_statBlended[kKinds] = {}, g_statPassed = 0, g_statSnapped = 0, g_statOutside = 0;

// Updates the history for this call and returns the slot to blend from, or
// nullptr when the input must be passed through unchanged.
Slot* Track(Kind kind, const void* key, const View& in, int rotFloats) {
    g_cameraReason = "outside";
    if (!g_timeline.inRender) {
        ++g_statOutside;
        return nullptr;
    }
    const int vp = ActiveViewport();
    g_cameraReason = "no-viewport";
    if (vp < 0) return nullptr;
    Slot* found = nullptr;
    Slot* oldest = &g_slots[kind][vp][0];
    for (Slot& c : g_slots[kind][vp]) {
        if (c.key == key) {
            found = &c;
            break;
        }
        if (c.lastFrame < oldest->lastFrame) oldest = &c;
    }
    if (found == nullptr) {
        found = oldest;
        found->key = key;
        found->generation = 0; // forces a fresh history below
        g_cameraReason = "new-slot";
    } else {
        g_cameraReason = "";
    }
    // Camera switch in this viewport: ease from what was on screen last frame.
    Shown& shown = g_shown[vp];
    // Only the first view of a viewport's frame (the main camera) is compared
    // with the previous frame's main camera.
    if (shown.valid && (shown.key != key || shown.kind != kind) &&
        g_timeline.frameSerial - shown.frame == 1) {
        if (g_switchLogs < 64) {
            ++g_switchLogs;
            Log("camera: viewport %d switched %d:%p -> %d:%p (dist %.1f)", vp, shown.kind, shown.key, kind, key,
                std::sqrt(DistanceSquared(shown.view.pos, in.pos)));
        }
        Handoff& h = g_handoff[vp];
        if (shown.kind == kind && DistanceSquared(shown.view.pos, in.pos) <= g_maxDistanceSq) {
            h.active = true;
            h.kind = kind;
            h.key = key;
            h.startMs = g_timeline.presentMs;
            h.from = shown.view;
        } else {
            h.active = false;
        }
    }
    const std::size_t bytes = (3 + rotFloats) * sizeof(float);
    Slot& s = *found;
    s.lastFrame = g_timeline.frameSerial;
    const std::uint32_t serial = g_timeline.tickSerial;
    if (s.generation != g_timeline.generation) {
        s.generation = g_timeline.generation;
        s.serial = serial;
        s.prev2 = s.prev = s.curr = in;
        s.lastStep = 0.0f;
        std::memcpy(s.tickPos, in.pos, sizeof(s.tickPos));
        if (g_cameraReason[0] == 0) g_cameraReason = "new-history";
    } else {
        // `prev` is frozen when a tick passes; `curr` follows the latest input,
        // so views the game also moves per frame stay continuous.
        if (s.serial != serial) {
            if (serial - s.serial != 1) g_cameraReason = "tick-gap";
            // s.curr is the previous tick's final input, s.tickPos the one before.
            s.lastStep = serial - s.serial == 1 ? std::sqrt(DistanceSquared(s.tickPos, s.curr.pos)) : 0.0f;
            std::memcpy(s.tickPos, s.curr.pos, sizeof(s.tickPos));
            // Only consecutive ticks form a history.
            if (serial - s.serial == 1) {
                s.prev2 = s.prev;
                s.prev = s.curr;
            } else {
                s.prev2 = s.prev = in;
            }
            s.serial = serial;
        }
        s.curr = in;
    }
    if (std::memcmp(&s.prev, &s.curr, bytes) == 0 &&
        (g_timeline.w[0] == 0.0f || std::memcmp(&s.prev2, &s.prev, bytes) == 0)) {
        if (g_cameraReason[0] == 0) g_cameraReason = "static";
        return nullptr;
    }
    // A cut is a move far out of line with the camera's previous tick and above
    // a generous floor; fast but continuous camera moves (the level-start swoop
    // decelerating from thousands of units per tick) are blended.
    const float step = std::sqrt(DistanceSquared(s.prev.pos, s.curr.pos));
    const float floor = g_cameraCutDistance;
    const float limit = s.lastStep * 3.0f > floor ? s.lastStep * 3.0f : floor;
    if (step > limit) {
        g_cameraReason = "snap-distance";
        s.prev2 = s.prev = s.curr;
        ++g_statSnapped;
        return nullptr;
    }
    g_cameraReason = "ok";
    return &s;
}

// Blends a row-major 3x3 rotation; false when the turn is too large (a cut).
bool BlendRotation(const float* a, const float* b, float t, float* out) {
    if (!IsRotation(a, 0.02f) || !IsRotation(b, 0.02f)) {
        for (int i = 0; i < 9; ++i) out[i] = Lerp(a[i], b[i], t);
        return true;
    }
    float angle = 0.0f;
    const Quat q = Nlerp(QuatFromMatrix(a), QuatFromMatrix(b), t, angle);
    if (angle > g_maxAngle) return false;
    MatrixFromQuat(q, out);
    return true;
}

// Slot rotation (row-major 3x3) from the three tick states with the timeline weights.
bool BlendSlotRotation(const Slot& s, float* out) {
    const float* w = g_timeline.w;
    const float *a = s.prev2.rot, *b = s.prev.rot, *c = s.curr.rot;
    if (!IsRotation(a, 0.02f) || !IsRotation(b, 0.02f) || !IsRotation(c, 0.02f)) {
        for (int i = 0; i < 9; ++i) out[i] = Blend3(a[i], b[i], c[i], w);
        return true;
    }
    float angle = 0.0f;
    const Quat q = Blend3(QuatFromMatrix(a), QuatFromMatrix(b), QuatFromMatrix(c), w, angle);
    if (angle > g_maxAngle) return false;
    MatrixFromQuat(q, out);
    return true;
}

void BlendPos(const Slot& s, float* out) {
    for (int i = 0; i < 3; ++i) out[i] = Blend3(s.prev2.pos[i], s.prev.pos[i], s.curr.pos[i], g_timeline.w);
}

// Applies a pending camera handoff to `out` (pos + rotation in the kind's
// representation) and records what is shown for the viewport.
void Present(Kind kind, const void* key, View& out) {
    const int vp = ActiveViewport();
    if (vp < 0 || !g_timeline.inRender) return;
    Handoff& h = g_handoff[vp];
    if (h.active && h.kind == kind && h.key == key) {
        const double w = (g_timeline.presentMs - h.startMs) / g_timeline.stepMs;
        if (w >= 1.0) {
            h.active = false;
        } else {
            const float t = static_cast<float>(w < 0.0 ? 0.0 : w);
            for (int i = 0; i < 3; ++i) out.pos[i] = Lerp(h.from.pos[i], out.pos[i], t);
            if (kind == kEuler) {
                for (int i = 0; i < 3; ++i) out.rot[i] = LerpAngle(h.from.rot[i], out.rot[i], t);
            } else {
                float rot[9];
                if (BlendRotation(h.from.rot, out.rot, t, rot)) std::memcpy(out.rot, rot, sizeof(rot));
            }
        }
    }
    Shown& shown = g_shown[vp];
    if (shown.frame != g_timeline.frameSerial || !shown.valid) {
        // First view of this viewport's frame is the main camera.
        shown.valid = true;
        shown.kind = kind;
        shown.key = key;
        shown.frame = g_timeline.frameSerial;
        shown.view = out;
    }
}

} // namespace
} // namespace gmhfr

using namespace gmhfr;

extern "C" void __cdecl GmHfr_SetViewHook(float* pos, float c, float b, float a) {
    const auto ret = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    if (pos == nullptr || ret == addr::kSetViewOverheadReturn) {
        g_lastView.kind = -1;
        g_setView(pos, c, b, a);
        return;
    }
    const void* key = reinterpret_cast<const void*>(ret);
    const View in{{pos[0], pos[1], pos[2]}, {c, b, a}};
    View out = in;
    Slot* s = Track(kEuler, key, in, 3);
    if (s != nullptr) {
        for (int i = 0; i < 3; ++i) {
            if (std::fabs(AngleDelta(s->prev.rot[i], s->curr.rot[i])) > g_maxAngle ||
                std::fabs(AngleDelta(s->prev2.rot[i], s->prev.rot[i])) > g_maxAngle) {
                s->prev2 = s->prev = s->curr;
                s = nullptr;
                ++g_statSnapped;
                break;
            }
        }
    }
    if (s != nullptr) {
        const float t = g_timeline.alpha;
        (void)t;
        BlendPos(*s, out.pos);
        for (int i = 0; i < 3; ++i)
            out.rot[i] = Blend3Angle(s->prev2.rot[i], s->prev.rot[i], s->curr.rot[i], g_timeline.w);
        ++g_statBlended[kEuler];
    } else {
        ++g_statPassed;
    }
    Present(kEuler, key, out);
    TraceCamera(kEuler, key, in.pos, out.pos, std::memcmp(&in, &out, sizeof(View)) != 0);
    g_lastView.kind = std::memcmp(&in, &out, sizeof(View)) != 0 ? kEuler : -1;
    std::memcpy(g_lastView.pos, pos, sizeof(g_lastView.pos));
    g_lastView.args[0] = c; g_lastView.args[1] = b; g_lastView.args[2] = a;
    g_setView(out.pos, out.rot[0], out.rot[1], out.rot[2]);
}

// m: rows 0..2 rotation (m[0..2], m[4..6], m[8..10]), translation m[12..14].
extern "C" void __cdecl GmHfr_SetViewMatrixHook(const float* m) {
    if (m == nullptr) {
        g_lastView.kind = -1;
        g_setViewMatrix(m);
        return;
    }
    const void* key = __builtin_return_address(0);
    const View in{{m[12], m[13], m[14]}, {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]}};
    View out = in;
    Slot* s = Track(kMatrix, key, in, 9);
    if (s != nullptr && BlendSlotRotation(*s, out.rot)) {
        BlendPos(*s, out.pos);
        ++g_statBlended[kMatrix];
    } else {
        if (s != nullptr) {
            s->prev2 = s->prev = s->curr;
            ++g_statSnapped;
            g_cameraReason = "snap-angle";
        }
        out = in;
        ++g_statPassed;
    }
    Present(kMatrix, key, out);
    TraceCamera(kMatrix, key, in.pos, out.pos, std::memcmp(&in, &out, sizeof(View)) != 0);
    float matrix[16];
    std::memcpy(matrix, m, sizeof(matrix));
    matrix[0] = out.rot[0]; matrix[1] = out.rot[1]; matrix[2] = out.rot[2];
    matrix[4] = out.rot[3]; matrix[5] = out.rot[4]; matrix[6] = out.rot[5];
    matrix[8] = out.rot[6]; matrix[9] = out.rot[7]; matrix[10] = out.rot[8];
    matrix[12] = out.pos[0]; matrix[13] = out.pos[1]; matrix[14] = out.pos[2];
    g_lastView.kind = std::memcmp(&in, &out, sizeof(View)) != 0 ? kMatrix : -1;
    std::memcpy(g_lastView.m, m, sizeof(g_lastView.m));
    g_setViewMatrix(matrix);
}

extern "C" void __cdecl GmHfr_SetViewPosRotHook(const float* pos, const float* rot9) {
    if (pos == nullptr || rot9 == nullptr) {
        g_lastView.kind = -1;
        g_setViewPosRot(pos, rot9);
        return;
    }
    View in{{pos[0], pos[1], pos[2]}, {}};
    std::memcpy(in.rot, rot9, sizeof(in.rot));
    View out = in;
    Slot* s = Track(kPosRot, pos, in, 9);
    if (s != nullptr && BlendSlotRotation(*s, out.rot)) {
        BlendPos(*s, out.pos);
        ++g_statBlended[kPosRot];
    } else {
        if (s != nullptr) {
            s->prev2 = s->prev = s->curr;
            ++g_statSnapped;
            g_cameraReason = "snap-angle";
        }
        out = in;
        ++g_statPassed;
    }
    {
        float inv[12], outv[12];
        std::memcpy(inv, in.pos, 12);
        std::memcpy(inv + 3, in.rot, 36);
        std::memcpy(outv, out.pos, 12);
        std::memcpy(outv + 3, out.rot, 36);
        if (MouseAimView(pos, inv, outv)) {
            std::memcpy(out.pos, outv, 12);
            std::memcpy(out.rot, outv + 3, 36);
        }
    }
    Present(kPosRot, pos, out);
    TraceCamera(kPosRot, pos, in.pos, out.pos, std::memcmp(&in, &out, sizeof(View)) != 0);
    g_lastView.kind = std::memcmp(&in, &out, sizeof(View)) != 0 ? kPosRot : -1;
    std::memcpy(g_lastView.pos, pos, sizeof(g_lastView.pos));
    std::memcpy(g_lastView.rot, rot9, sizeof(g_lastView.rot));
    g_setViewPosRot(out.pos, out.rot);
}

// ---- Projection (FOV) -------------------------------------------------------
// FUN_0054b730(mode, p2, x, y, w, h, p7, fov, near, far, flag) sets viewport and
// projection. Camera animations (transform pull-back, level-start pan) change
// the FOV once per tick, which shows as zoom steps. Its float parameters are
// blended between the previous and current tick like the view.
namespace {
using SetProjectionFn = void(__cdecl*)(std::int32_t mode, float p2, std::int32_t x, std::int32_t y, std::uint32_t w,
                                       std::uint32_t h, float p7, float fov, float zNear, float zFar,
                                       std::uint32_t flag);
SetProjectionFn g_setProjection = nullptr;
struct ProjSlot {
    std::uintptr_t key = 0;
    std::uint32_t generation = 0, serial = 0, lastFrame = 0;
    float prev[5] = {}, curr[5] = {};
};
ProjSlot g_projSlots[4][4];
std::uint32_t g_statProjBlended = 0;
} // namespace

extern "C" void __cdecl GmHfr_SetProjectionHook(std::int32_t mode, float p2, std::int32_t x, std::int32_t y,
                                                std::uint32_t w, std::uint32_t h, float p7, float fov, float zNear,
                                                float zFar, std::uint32_t flag) {
    using namespace gmhfr;
    WidescreenSetProjection(p2, x, y, w, h, reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)));
    struct Done {
        ~Done() { WidescreenSetProjectionDone(); }
    } done;
    const int vp = ActiveViewport();
    if (!g_timeline.inRender || vp < 0 || vp > 3) {
        g_setProjection(mode, p2, x, y, w, h, p7, fov, zNear, zFar, flag);
        return;
    }
    const auto key = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    ProjSlot* s = nullptr;
    ProjSlot* oldest = &g_projSlots[vp][0];
    for (ProjSlot& c : g_projSlots[vp]) {
        if (c.key == key) { s = &c; break; }
        if (c.lastFrame < oldest->lastFrame) oldest = &c;
    }
    const float in[5] = {p2, p7, fov, zNear, zFar};
    const std::uint32_t serial = g_timeline.tickSerial;
    if (s == nullptr) {
        s = oldest;
        s->key = key;
        s->generation = 0;
    }
    s->lastFrame = g_timeline.frameSerial;
    if (s->generation != g_timeline.generation) {
        s->generation = g_timeline.generation;
        s->serial = serial;
        std::memcpy(s->prev, in, sizeof(in));
    } else if (s->serial != serial) {
        if (serial - s->serial == 1) std::memcpy(s->prev, s->curr, sizeof(in));
        else std::memcpy(s->prev, in, sizeof(in));
        s->serial = serial;
    }
    std::memcpy(s->curr, in, sizeof(in));
    float out[5];
    const float t = g_timeline.alpha;
    for (int i = 0; i < 5; ++i) out[i] = Lerp(s->prev[i], s->curr[i], t);
    // Large relative changes are cuts (another camera mode), not animation.
    for (int i = 0; i < 5; ++i) {
        const float a = std::fabs(s->prev[i]), b = std::fabs(s->curr[i]);
        if (std::fabs(s->prev[i] - s->curr[i]) > 0.5f * (a > b ? a : b)) {
            std::memcpy(out, in, sizeof(out));
            break;
        }
    }
    if (std::memcmp(out, in, sizeof(out)) != 0) ++g_statProjBlended;
    if (g_trace.active)
        Log("P key=%08x in=(%.4f %.4f %.4f %.2f %.1f) out=(%.4f %.4f %.4f %.2f %.1f)", static_cast<unsigned>(key),
            in[0], in[1], in[2], in[3], in[4], out[0], out[1], out[2], out[3], out[4]);
    g_setProjection(mode, out[0], x, y, w, h, out[1], out[2], out[3], out[4], flag);
}

namespace gmhfr {

bool InstallCameraInterpolation(const Config& config) {
    g_maxDistanceSq = static_cast<float>(config.maxDistance * config.maxDistance);
    g_cameraCutDistance = static_cast<float>(config.maxDistance * 10.0);
    g_maxAngle = static_cast<float>(config.maxAngleDegrees * kPi / 180.0);
    struct Hook {
        std::uint32_t va;
        std::uint32_t prologue;
        void* detour;
        void** original;
    } hooks[] = {
        {addr::kSetView, addr::kSetViewPrologueLen, reinterpret_cast<void*>(&GmHfr_SetViewHook),
         reinterpret_cast<void**>(&g_setView)},
        {addr::kSetViewMatrix, addr::kSetViewMatrixPrologueLen, reinterpret_cast<void*>(&GmHfr_SetViewMatrixHook),
         reinterpret_cast<void**>(&g_setViewMatrix)},
        {addr::kSetViewPosRot, addr::kSetViewPosRotPrologueLen, reinterpret_cast<void*>(&GmHfr_SetViewPosRotHook),
         reinterpret_cast<void**>(&g_setViewPosRot)},
    };
    {
        void* trampoline = MakeTrampoline(addr::kSetProjection, addr::kSetProjectionPrologueLen);
        if (trampoline == nullptr) return false;
        g_setProjection = reinterpret_cast<SetProjectionFn>(trampoline);
        if (!WriteJump(addr::kSetProjection, reinterpret_cast<void*>(&GmHfr_SetProjectionHook),
                       addr::kSetProjectionPrologueLen))
            return false;
    }
    for (const auto& h : hooks) {
        void* trampoline = MakeTrampoline(h.va, h.prologue);
        if (trampoline == nullptr) return false;
        *h.original = trampoline;
        if (!WriteJump(h.va, h.detour, h.prologue)) return false;
    }
    return true;
}

bool MainCameraMotion(int vp, float pos[3], float delta[3]) {
    if (vp < 0 || vp >= kViewports) return false;
    const Shown& shown = g_shown[vp];
    if (!shown.valid || g_timeline.frameSerial - shown.frame > 1) return false;
    for (const Slot& s : g_slots[shown.kind][vp]) {
        if (s.key != shown.key || s.generation != g_timeline.generation) continue;
        for (int i = 0; i < 3; ++i) {
            pos[i] = s.curr.pos[i];
            delta[i] = s.curr.pos[i] - s.prev.pos[i];
        }
        return true;
    }
    return false;
}

bool MainCameraPoses(int vp, float tickPos[3], float tickRot[9], float shownPos[3], float shownRot[9]) {
    if (vp < 0 || vp >= kViewports) return false;
    const Shown& shown = g_shown[vp];
    if (!shown.valid || shown.kind == kEuler || shown.frame != g_timeline.frameSerial) return false;
    for (const Slot& s : g_slots[shown.kind][vp]) {
        if (s.key != shown.key || s.generation != g_timeline.generation) continue;
        std::memcpy(tickPos, s.curr.pos, sizeof(s.curr.pos));
        std::memcpy(tickRot, s.curr.rot, sizeof(s.curr.rot));
        std::memcpy(shownPos, shown.view.pos, sizeof(shown.view.pos));
        std::memcpy(shownRot, shown.view.rot, sizeof(shown.view.rot));
        return true;
    }
    return false;
}

void RestoreAuthoritativeView() {
    switch (g_lastView.kind) {
    case kEuler: g_setView(g_lastView.pos, g_lastView.args[0], g_lastView.args[1], g_lastView.args[2]); break;
    case kMatrix: g_setViewMatrix(g_lastView.m); break;
    case kPosRot: g_setViewPosRot(g_lastView.pos, g_lastView.rot); break;
    default: break;
    }
    g_lastView.kind = -1;
}

void ResetCameraInterpolation() {
    // The timeline generation bump invalidates every slot lazily.
}

std::string DescribeCameraStats() {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "camera[euler=%u matrix=%u posrot=%u pass=%u snap=%u outside=%u proj=%u]",
                  g_statBlended[kEuler], g_statBlended[kMatrix], g_statBlended[kPosRot], g_statPassed,
                  g_statSnapped, g_statOutside, g_statProjBlended);
    g_statProjBlended = 0;
    for (auto& n : g_statBlended) n = 0;
    g_statPassed = g_statSnapped = g_statOutside = 0;
    return buf;
}

} // namespace gmhfr
