#include "hook/world_interp.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/camera_interp.h"
#include "hook/effects.h"
#include "hook/guard.h"
#include "hook/autotest.h"
#include "hook/interp_math.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <malloc.h>

// World interpolation at the model-instance level.
//
// Model::RenderInstance (FUN_0054e6b0, thiscall: this = model, instance, lod)
// draws one placed object. instance+0x28 holds its authoritative world
// transform (rotation 3x3 [0..8], translation [9..11], scale [12..14]), which
// the scene graph combines with every child node (limbs, weapons, hardpoints)
// at render time. The hook blends that root transform in place, calls the
// original so the whole hierarchy is built from the blended root, and then
// restores the authoritative value before the next simulation tick can see it.
// Articulated parts (turrets, limbs) take their local transforms from the
// instance's pose array (instance+0x74, model+100 entries of the same 15-float
// layout, see FUN_00551fd0), which is blended and restored the same way.
// Models are shared between instances, so the instance pointer is the key.

namespace gmhfr {
namespace {

constexpr int kXformFloats = 15;
constexpr std::uint32_t kInstanceXform = 0x28;
constexpr std::uint32_t kInstancePoses = 0x74;   // float (*)[15]
constexpr std::uint32_t kModelPoseCount = 100;   // uint32
constexpr std::uint32_t kMaxPoses = 128;
constexpr std::uint32_t kMaxStateFloats = kXformFloats * (1 + kMaxPoses);
using RenderInstanceFn = std::uint32_t(__attribute__((thiscall))*)(void* model, std::uint8_t* instance,
                                                                    std::uint32_t lod);
RenderInstanceFn g_renderInstance = nullptr;

// SceneNode_Render (FUN_005524f0, thiscall, 5 args) computes each node's world
// transform into a cache on the model's shared node (node+0x40..0x78, via
// FUN_00551fd0) while drawing. Simulation code reads those caches (attachment
// and muzzle positions), so after a blended draw they must be recomputed from
// the authoritative state, or the next tick sees an alpha-dependent pose.
using SceneNodeRenderFn = void(__attribute__((thiscall))*)(void* node, std::uint8_t* instance, float* xform,
                                                            void* a3, std::uint32_t a4, std::uint32_t a5);
using NodeTransformsFn = void(__attribute__((thiscall))*)(void* node, std::uint8_t* instance, const float* xform,
                                                           std::uint32_t recurse);
const SceneNodeRenderFn kSceneNodeRender = reinterpret_cast<SceneNodeRenderFn>(addr::kSceneNodeRender);
const NodeTransformsFn kNodeTransforms = reinterpret_cast<NodeTransformsFn>(addr::kNodeTransforms);
void* g_lastRootNode = nullptr;
std::uint8_t* g_lastRootInstance = nullptr;
// Blended draws of the current frame, in draw order (shared nodes: last wins).
struct Entry;
struct DrawnTree {
    void* node;
    std::uint8_t* instance;
    Entry* driven; // non-null: placed per frame from blended parents (see FrameEnd)
};
constexpr std::uint32_t kMaxDrawnTrees = 8192;
DrawnTree g_drawn[kMaxDrawnTrees];
std::uint32_t g_drawnCount = 0;
std::uint32_t g_drawnOverflow = 0;
std::uint32_t g_statRecomputed = 0;
std::uint32_t g_statExtrapolated = 0;

float g_maxDistanceSq = 0.0f;
float g_maxAngle = 0.0f;

struct Entry {
    const void* key;
    std::uint32_t viewport;
    std::uint32_t generation;
    std::uint32_t serial; // tick serial of `curr`
    std::uint32_t sharedUntil; // drawn with different states in one frame: shared instance, pass through
    std::uint32_t frame;       // last frame this entry was drawn
    std::uint32_t midSerial;   // tick in which mid-tick changes were last counted
    std::uint32_t midHits;     // frames with a mid-tick change in that tick
    std::uint32_t drivenUntil; // placed by the game every frame (already smooth): pass through
    std::uint32_t drivenSerial; // tick of the first driven sample below
    float drivenAlpha0;         // alpha of that sample
    float drivenRoot0[12];      // its root rotation + position
    float drivenAlpha;          // alpha of the latest driven draw
    std::uint32_t floats;   // state size: root + poses
    std::uint32_t capacity; // floats allocated in prev2/prev/curr
    float* prev2; // state of tick k-2 (curve blending)
    float* prev;  // tick k-1
    float* curr;  // tick k (latest input)
};

constexpr std::uint32_t kTableSize = 8192; // power of two
constexpr int kMaxProbe = 32;
constexpr std::uint32_t kStaleTicks = 4;
constexpr float kAttachRadiusSq = 1500.0f * 1500.0f; // chase camera sits ~500 units behind the mech
Entry* g_table = nullptr;

const char* g_state = "";
Entry* g_entry = nullptr; // entry of the current Interpolate call
bool g_midTick = false;
bool g_multi = false;
std::uint32_t g_statBlended = 0, g_statPassed = 0, g_statSnapped = 0, g_statFull = 0, g_statLinear = 0,
              g_statPosed = 0, g_statDriven = 0, g_statEstimated = 0,
              g_statSuccessor = 0;

bool Fresh(const Entry& e) {
    return e.key != nullptr && e.generation == g_timeline.generation &&
           g_timeline.tickSerial - e.serial <= kStaleTicks;
}

std::uint32_t Hash(const void* key, std::uint32_t viewport) {
    std::uint32_t h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(key)) >> 2;
    h ^= viewport * 0x9e3779b1u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

Entry* Find(const void* key, std::uint32_t viewport, bool& created) {
    const std::uint32_t h = Hash(key, viewport);
    Entry* freeSlot = nullptr;
    for (int i = 0; i < kMaxProbe; ++i) {
        Entry& e = g_table[(h + i) & (kTableSize - 1)];
        if (e.key == key && e.viewport == viewport && Fresh(e)) {
            created = false;
            return &e;
        }
        if (freeSlot == nullptr && !Fresh(e)) freeSlot = &e;
    }
    if (freeSlot == nullptr) return nullptr;
    created = true;
    freeSlot->key = key;
    freeSlot->viewport = viewport;
    freeSlot->floats = 0;
    return freeSlot;
}

// Blends one 15-float transform from the states of ticks k-2 (a), k-1 (b) and
// k (c) with the timeline weights. `root` applies the cut/teleport guard;
// articulated parts never teleport, so they always blend along the shorter arc.
bool Blend(const float* a, const float* b, const float* c, float* out, bool root) {
    const float* w = g_timeline.w;
    for (int i = 9; i < 15; ++i) out[i] = Blend3(a[i], b[i], c[i], w);
    if (root && (DistanceSquared(b + 9, c + 9) > g_maxDistanceSq ||
                 (w[0] > 0.0f && DistanceSquared(a + 9, b + 9) > g_maxDistanceSq)))
        return false;
    if (IsRotation(a, 0.02f) && IsRotation(b, 0.02f) && IsRotation(c, 0.02f)) {
        float angle = 0.0f;
        const Quat q = Blend3(QuatFromMatrix(a), QuatFromMatrix(b), QuatFromMatrix(c), w, angle);
        if (root && angle > g_maxAngle) return false;
        MatrixFromQuat(q, out);
    } else {
        ++g_statLinear;
        for (int i = 0; i < 9; ++i) out[i] = Blend3(a[i], b[i], c[i], w);
    }
    return true;
}

bool Reserve(Entry& e, std::uint32_t floats) {
    if (e.capacity >= floats) return true;
    std::uint32_t capacity = e.capacity ? e.capacity : kXformFloats * 4;
    while (capacity < floats) capacity *= 2;
    auto* prev2 = static_cast<float*>(HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(float)));
    auto* prev = static_cast<float*>(HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(float)));
    auto* curr = static_cast<float*>(HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(float)));
    if (prev2 == nullptr || prev == nullptr || curr == nullptr) {
        if (prev2) HeapFree(GetProcessHeap(), 0, prev2);
        if (prev) HeapFree(GetProcessHeap(), 0, prev);
        if (curr) HeapFree(GetProcessHeap(), 0, curr);
        return false;
    }
    if (e.prev2) HeapFree(GetProcessHeap(), 0, e.prev2);
    if (e.prev) HeapFree(GetProcessHeap(), 0, e.prev);
    if (e.curr) HeapFree(GetProcessHeap(), 0, e.curr);
    e.prev2 = prev2;
    e.prev = prev;
    e.curr = curr;
    e.capacity = capacity;
    return true;
}

// A model appearing where another was just drawn (the mech's transform swaps
// between separate models per stage) continues from that model: returns the
// translation from the predecessor's position at the previous tick to `pos`,
// so the new model starts exactly where the old one is being blended from.
// The predecessor may or may not have been drawn yet in this tick (draw order
// varies), so its previous-tick position is `prev` or `curr` accordingly.
bool PredecessorMotion(const Entry* self, std::uint32_t viewport, std::uint32_t floats, const float* pos,
                       float motion[3], float motion2[3]) {
    constexpr float kRadiusSq = 250.0f * 250.0f;
    const Entry* best = nullptr;
    float bestScore = 0.0f;
    for (std::uint32_t i = 0; i < kTableSize; ++i) {
        const Entry& e = g_table[i];
        if (&e == self || !Fresh(e) || e.viewport != viewport || e.floats == 0) continue;
        if (g_timeline.frameSerial - e.frame > 2) continue; // drawn last frame or this one
        if (g_timeline.tickSerial - e.serial > 1) continue;
        const float d = DistanceSquared(e.curr + 9, pos);
        if (d > kRadiusSq) continue;
        // Only articulated models (the mech's transform stages) hand over to
        // each other; attachments and effects are never paired.
        if (e.floats <= kXformFloats || floats <= kXformFloats) continue;
        const float score = d;
        if (best == nullptr || score < bestScore) {
            best = &e;
            bestScore = score;
        }
    }
    if (best == nullptr) return false;
    const bool updated = best->serial == g_timeline.tickSerial;
    const float* before = updated ? best->prev : best->curr;   // tick k-1
    const float* before2 = updated ? best->prev2 : best->prev; // tick k-2
    for (int i = 0; i < 3; ++i) {
        motion[i] = pos[i] - before[9 + i];
        motion2[i] = pos[i] - before2[9 + i];
    }
    return true;
}

// `in` holds `floats` floats (root transform, then poses). Returns true and
// fills `out` when the state should be replaced for this draw.
bool Interpolate(const void* key, const float* in, std::uint32_t floats, float* out) {
    const int vp = ActiveViewport();
    if (vp < 0) return false;
    const std::uint32_t serial = g_timeline.tickSerial;
    bool created = false;
    Entry* e = Find(key, static_cast<std::uint32_t>(vp), created);
    g_entry = e;
    g_midTick = g_multi = false;
    if (e == nullptr || !Reserve(*e, floats)) {
        g_state = "full";
        ++g_statFull;
        return false;
    }
    const std::size_t bytes = sizeof(float) * floats;
    if (created || e->floats != floats) {
        // A new instance has no history, so drawing it at its newest state
        // would put it a tick ahead of everything else (model swaps during the
        // mech/jet transform). Near the camera it moves with the player:
        // estimate its previous state from the camera's motion over the tick.
        // Only articulated models (the mech) are estimated; attachments that
        // appear with them are placed by the game every frame anyway.
        float camPos[3], camDelta[3];
        bool estimate = floats > kXformFloats && MainCameraMotion(vp, camPos, camDelta) &&
                        DistanceSquared(camPos, in + 9) < kAttachRadiusSq &&
                        camDelta[0] * camDelta[0] + camDelta[1] * camDelta[1] + camDelta[2] * camDelta[2] <
                            g_maxDistanceSq;
        // Better than the camera's motion: the motion of the model this one replaces.
        float motion[3], motion2[3];
        bool successor = false;
        if (estimate && PredecessorMotion(e, static_cast<std::uint32_t>(vp), floats, in + 9, motion, motion2) &&
            motion[0] * motion[0] + motion[1] * motion[1] + motion[2] * motion[2] < g_maxDistanceSq) {
            if (g_trace.active)
                Log("W successor key=%p floats=%u at=(%.1f %.1f %.1f) motion=(%.2f %.2f %.2f) cam=(%.2f %.2f %.2f)",
                    key, floats, in[9], in[10], in[11], motion[0], motion[1], motion[2], camDelta[0], camDelta[1],
                    camDelta[2]);
            for (int i = 0; i < 3; ++i) camDelta[i] = motion[i];
            successor = true;
            ++g_statSuccessor;
        }
        e->generation = g_timeline.generation;
        e->serial = serial;
        e->sharedUntil = serial;
        e->drivenUntil = serial;
        e->drivenSerial = serial - 2;
        e->midSerial = serial;
        e->midHits = 0;
        e->frame = g_timeline.frameSerial;
        e->floats = floats;
        std::memcpy(e->prev2, in, bytes);
        std::memcpy(e->prev, in, bytes);
        std::memcpy(e->curr, in, bytes);
        if (!estimate) {
            g_state = "new";
            return false;
        }
        for (int i = 0; i < 3; ++i) {
            e->prev[9 + i] -= camDelta[i];
            e->prev2[9 + i] -= successor ? motion2[i] : 2.0f * camDelta[i];
        }
        g_state = "new-est";
        float* o = out;
        std::memcpy(o, in, bytes);
        for (int i = 0; i < 3; ++i) o[9 + i] = Blend3(e->prev2[9 + i], e->prev[9 + i], in[9 + i], g_timeline.w);
        ++g_statEstimated;
        return true;
    }
    g_multi = e->frame == g_timeline.frameSerial;
    g_midTick = e->serial == serial && std::memcmp(e->curr, in, bytes) != 0;
    // Rule: `prev` is frozen when a tick passes, `curr` always follows the
    // latest input. State that only changes on ticks blends exactly; state the
    // game also moves per frame (IK, tweens) stays continuous instead of
    // toggling between blended and raw.
    const bool sameFrame = e->frame == g_timeline.frameSerial;
    e->frame = g_timeline.frameSerial;
    if (e->serial != serial) {
        if (serial - e->serial == 1) {
            std::memcpy(e->prev2, e->prev, bytes);
            std::memcpy(e->prev, e->curr, bytes);
        } else {
            // Reappeared after a gap (hidden for a few ticks): same estimate as
            // for a new instance near the camera.
            std::memcpy(e->prev2, in, bytes);
            std::memcpy(e->prev, in, bytes);
            float camPos[3], camDelta[3];
            if (floats > kXformFloats && MainCameraMotion(vp, camPos, camDelta) &&
                DistanceSquared(camPos, in + 9) < kAttachRadiusSq)
                for (int i = 0; i < 3; ++i) {
                    e->prev[9 + i] -= camDelta[i];
                    e->prev2[9 + i] -= 2.0f * camDelta[i];
                }
        }
        e->serial = serial;
    } else if (std::memcmp(e->curr, in, bytes) != 0) {
        if (sameFrame) {
            // Drawn again this frame with another state: one instance shared by
            // several objects (e.g. effects). Its history is meaningless.
            e->sharedUntil = serial + 8;
        } else {
            // Moved between two frames of the same tick. Once that happens
            // repeatedly, the game places this object every frame (typically
            // from already-blended parents, e.g. weapons on hardpoints).
            if (e->midSerial != serial) {
                e->midSerial = serial;
                e->midHits = 0;
            }
            if (++e->midHits >= 2) e->drivenUntil = serial + 25;
        }
    }
    std::memcpy(e->curr, in, bytes);
    if (static_cast<std::int32_t>(e->drivenUntil - serial) > 0) {
        std::memcpy(e->prev2, in, bytes);
        std::memcpy(e->prev, in, bytes);
        if (e->drivenSerial != serial) {
            e->drivenSerial = serial;
            e->drivenAlpha0 = g_timeline.alpha;
            std::memcpy(e->drivenRoot0, in, sizeof(e->drivenRoot0));
        }
        e->drivenAlpha = g_timeline.alpha;
        ++g_statDriven;
        g_state = "driven";
        return false;
    }
    if (static_cast<std::int32_t>(e->sharedUntil - serial) > 0) {
        std::memcpy(e->prev2, in, bytes);
        std::memcpy(e->prev, in, bytes);
        ++g_statPassed;
        g_state = "shared";
        return false;
    }
    const bool usePrev2 = g_timeline.w[0] > 0.0f;
    if (std::memcmp(e->prev, e->curr, bytes) == 0 && (!usePrev2 || std::memcmp(e->prev2, e->prev, bytes) == 0)) {
        g_state = "static";
        ++g_statPassed;
        return false;
    }
    for (std::uint32_t i = 0; i < floats; i += kXformFloats) {
        const std::size_t xb = sizeof(float) * kXformFloats;
        if (std::memcmp(e->prev + i, e->curr + i, xb) == 0 &&
            (!usePrev2 || std::memcmp(e->prev2 + i, e->prev + i, xb) == 0)) {
            std::memcpy(out + i, e->curr + i, xb);
        } else if (!Blend(e->prev2 + i, e->prev + i, e->curr + i, out + i, i == 0)) {
            std::memcpy(e->prev2, e->curr, bytes);
            std::memcpy(e->prev, e->curr, bytes);
            ++g_statSnapped;
            g_state = "snap";
            return false;
        }
    }
    ++g_statBlended;
    if (floats > kXformFloats) ++g_statPosed;
    g_state = "blend";
    return true;
}

} // namespace
} // namespace gmhfr

using namespace gmhfr;

// Replaces the root draw call inside RenderInstance (0x54e80c) to learn which
// node tree (LOD) was drawn for the instance.
// Detour of Renderer_Present (FUN_0046fcd0, thiscall, 1 arg): the end of every frame.
using PresentFn = std::uint32_t(__attribute__((thiscall))*)(void* renderer, std::uint32_t a1);
PresentFn g_present = nullptr;
extern "C" std::uint32_t __attribute__((thiscall)) GmHfr_PresentHook(void* renderer, std::uint32_t a1) {
    WorldFrameEnd();
    EffectsEndRender();
    AutotestBeforePresent();
    PaceNonGameplayFrame();
    return g_present(renderer, a1);
}

extern "C" void __attribute__((thiscall))
GmHfr_SceneNodeRenderRoot(void* node, std::uint8_t* instance, float* xform, void* a3, std::uint32_t a4,
                          std::uint32_t a5) {
    g_lastRootNode = node;
    g_lastRootInstance = instance;
    kSceneNodeRender(node, instance, xform, a3, a4, a5);
}

extern "C" std::uint32_t __attribute__((thiscall))
GmHfr_RenderInstanceHook(void* model, std::uint8_t* instance, std::uint32_t lod) {
    if (!g_timeline.inRender || instance == nullptr || model == nullptr || g_table == nullptr ||
        !Writable(instance, kInstancePoses + 4) || !Readable(static_cast<std::uint8_t*>(model) + kModelPoseCount, 4)) {
        return g_renderInstance(model, instance, lod);
    }
    // Mesh drawn by an effect (projectile/mesh particle): move it with the effect.
    float effectShift[3];
    if (EffectShift(effectShift)) {
        float* r = reinterpret_cast<float*>(instance + kInstanceXform);
        const float saved[3] = {r[9], r[10], r[11]};
        for (int i = 0; i < 3; ++i) r[9 + i] += effectShift[i];
        const std::uint32_t result = g_renderInstance(model, instance, lod);
        for (int i = 0; i < 3; ++i) r[9 + i] = saved[i];
        return result;
    }
    float* root = reinterpret_cast<float*>(instance + kInstanceXform);
    float* poses = *reinterpret_cast<float**>(instance + kInstancePoses);
    std::uint32_t poseCount = *reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(model) + kModelPoseCount);
    if (poses == nullptr || poseCount > kMaxPoses ||
        !Writable(poses, sizeof(float) * kXformFloats * poseCount))
        poseCount = 0;

    const std::uint32_t floats = kXformFloats * (1 + poseCount);
    static float authoritative[kMaxStateFloats];
    static float blended[kMaxStateFloats];
    std::memcpy(authoritative, root, sizeof(float) * kXformFloats);
    if (poseCount) std::memcpy(authoritative + kXformFloats, poses, sizeof(float) * kXformFloats * poseCount);
    const bool replaced = Interpolate(instance, authoritative, floats, blended);
    if (g_trace.active) {
        float poseDelta = 0.0f;
        if (replaced)
            for (std::uint32_t i = kXformFloats; i < floats; i += kXformFloats)
                for (int k = 9; k < 12; ++k) {
                    const float d = std::fabs(blended[i + k] - authoritative[i + k]);
                    if (d > poseDelta) poseDelta = d;
                }
        char state[96];
        std::snprintf(state, sizeof(state), "%s%s%s model=%p pose_d=%.3f", g_state, g_multi ? " multi" : "",
                      g_midTick ? " midtick" : "", model, poseDelta);
        TraceObject(instance, floats, authoritative, replaced ? blended : authoritative, state);
    }
    if (!replaced) {
        Entry* drivenEntry = nullptr;
        if (g_entry != nullptr && g_state[0] == 'd' && g_state[1] == 'r') {
            float camPos[3], camDelta[3];
            const int vp = ActiveViewport();
            if (MainCameraMotion(vp, camPos, camDelta) && DistanceSquared(camPos, root + 9) < kAttachRadiusSq)
                drivenEntry = g_entry;
        }
        if (drivenEntry == nullptr) return g_renderInstance(model, instance, lod);
        g_lastRootNode = nullptr;
        const std::uint32_t result = g_renderInstance(model, instance, lod);
        if (g_lastRootInstance == instance && g_lastRootNode != nullptr) {
            if (g_drawnCount < kMaxDrawnTrees) g_drawn[g_drawnCount++] = {g_lastRootNode, instance, drivenEntry};
            else ++g_drawnOverflow;
        }
        g_lastRootNode = nullptr;
        return result;
    }
    // The hook is not re-entrant for the same buffers, so keep private copies.
    float* saved = static_cast<float*>(_alloca(sizeof(float) * floats));
    float* applied = static_cast<float*>(_alloca(sizeof(float) * floats));
    std::memcpy(saved, authoritative, sizeof(float) * floats);
    std::memcpy(applied, blended, sizeof(float) * floats);
    std::memcpy(root, applied, sizeof(float) * kXformFloats);
    if (poseCount) std::memcpy(poses, applied + kXformFloats, sizeof(float) * kXformFloats * poseCount);
    g_lastRootNode = nullptr;
    const std::uint32_t result = g_renderInstance(model, instance, lod);
    void* drawnRoot = g_lastRootInstance == instance ? g_lastRootNode : nullptr;
    g_lastRootNode = nullptr;
    // Restore unless the renderer itself rewrote the state.
    if (std::memcmp(root, applied, sizeof(float) * kXformFloats) == 0)
        std::memcpy(root, saved, sizeof(float) * kXformFloats);
    if (poseCount && std::memcmp(poses, applied + kXformFloats, sizeof(float) * kXformFloats * poseCount) == 0)
        std::memcpy(poses, saved + kXformFloats, sizeof(float) * kXformFloats * poseCount);
    if (drawnRoot != nullptr) {
        if (g_drawnCount < kMaxDrawnTrees) g_drawn[g_drawnCount++] = {drawnRoot, instance, nullptr};
        else ++g_drawnOverflow;
    }
    return result;
}

namespace gmhfr {

bool InstanceBlendOffset(const std::uint8_t* instance, float offset[3]) {
    if (!g_timeline.inRender || !g_timeline.active || g_table == nullptr || instance == nullptr) return false;
    if (!Readable(instance + kInstanceXform, sizeof(float) * kXformFloats)) return false;
    int vp = ActiveViewport();
    if (vp < 0) vp = 0;
    const std::uint32_t h = Hash(instance, static_cast<std::uint32_t>(vp));
    const float* now = reinterpret_cast<const float*>(instance + kInstanceXform) + 9; // authoritative position
    for (int i = 0; i < kMaxProbe; ++i) {
        const Entry& e = g_table[(h + i) & (kTableSize - 1)];
        if (e.key != instance || e.viewport != static_cast<std::uint32_t>(vp) || !Fresh(e) || e.floats < kXformFloats)
            continue;
        const std::uint32_t serial = g_timeline.tickSerial;
        if (static_cast<std::int32_t>(e.drivenUntil - serial) > 0 || static_cast<std::int32_t>(e.sharedUntil - serial) > 0)
            return false;
        // Drawn already this tick: its history is current. Otherwise a tick ran
        // since its last draw and `now` is the newest state.
        const bool current = e.serial == serial;
        const float* a = current ? e.prev2 + 9 : e.prev + 9;
        const float* b = current ? e.prev + 9 : e.curr + 9;
        if (!current && serial - e.serial != 1) return false;
        if (DistanceSquared(b, now) > g_maxDistanceSq || DistanceSquared(a, b) > g_maxDistanceSq) return false;
        for (int k = 0; k < 3; ++k) offset[k] = Blend3(a[k], b[k], now[k], g_timeline.w) - now[k];
        return true;
    }
    return false;
}

bool InstanceBlendTransform(const std::uint8_t* instance, float m[16]) {
    if (!g_timeline.inRender || !g_timeline.active || g_table == nullptr || instance == nullptr) return false;
    if (!Readable(instance + kInstanceXform, sizeof(float) * kXformFloats)) return false;
    int vp = ActiveViewport();
    if (vp < 0) vp = 0;
    const std::uint32_t h = Hash(instance, static_cast<std::uint32_t>(vp));
    const float* now = reinterpret_cast<const float*>(instance + kInstanceXform); // authoritative transform
    for (int i = 0; i < kMaxProbe; ++i) {
        const Entry& e = g_table[(h + i) & (kTableSize - 1)];
        if (e.key != instance || e.viewport != static_cast<std::uint32_t>(vp) || !Fresh(e) || e.floats < kXformFloats)
            continue;
        const std::uint32_t serial = g_timeline.tickSerial;
        if (static_cast<std::int32_t>(e.drivenUntil - serial) > 0 || static_cast<std::int32_t>(e.sharedUntil - serial) > 0)
            return false;
        // Same history choice as InstanceBlendOffset.
        const bool current = e.serial == serial;
        const float* a = current ? e.prev2 : e.prev;
        const float* b = current ? e.prev : e.curr;
        if (!current && serial - e.serial != 1) return false;
        float blended[kXformFloats];
        if (!Blend(a, b, now, blended, true)) return false;
        // Row vectors (D3D): p_blended = (p - t_now) * R_now^T * R_blend + t_blend.
        float r[9];
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col) {
                float sum = 0.0f;
                for (int k = 0; k < 3; ++k) sum += now[k * 3 + row] * blended[k * 3 + col]; // (R_now^T R_blend)
                r[row * 3 + col] = sum;
            }
        float t[3];
        for (int col = 0; col < 3; ++col)
            t[col] = blended[9 + col] - (now[9] * r[col] + now[10] * r[3 + col] + now[11] * r[6 + col]);
        const float out[16] = {r[0], r[1], r[2], 0, r[3], r[4], r[5], 0, r[6], r[7], r[8], 0, t[0], t[1], t[2], 1};
        std::memcpy(m, out, sizeof(out));
        return true;
    }
    return false;
}

bool NearestBlendTransform(const float pos[3], float maxDistance, float m[16]) {
    if (!g_timeline.inRender || !g_timeline.active) return false;
    const std::uint8_t* best = nullptr;
    float bestD = maxDistance * maxDistance;
    for (std::uint32_t i = 0; i < g_drawnCount; ++i) {
        const DrawnTree& d = g_drawn[i];
        if (d.driven != nullptr || d.instance == nullptr) continue;
        if (!Readable(d.instance + kInstanceXform, sizeof(float) * kXformFloats)) continue;
        const float dist = DistanceSquared(reinterpret_cast<const float*>(d.instance + kInstanceXform) + 9, pos);
        if (dist < bestD) {
            best = d.instance;
            bestD = dist;
        }
    }
    return best != nullptr && InstanceBlendTransform(best, m);
}

bool NearestBlendOffset(const float pos[3], float maxDistance, float offset[3]) {
    if (!g_timeline.inRender || !g_timeline.active) return false;
    const std::uint8_t* best = nullptr;
    float bestD = maxDistance * maxDistance;
    for (std::uint32_t i = 0; i < g_drawnCount; ++i) {
        const DrawnTree& d = g_drawn[i];
        if (d.driven != nullptr || d.instance == nullptr) continue;
        if (!Readable(d.instance + kInstanceXform, sizeof(float) * kXformFloats)) continue;
        const float dist = DistanceSquared(reinterpret_cast<const float*>(d.instance + kInstanceXform) + 9, pos);
        if (dist < bestD) {
            best = d.instance;
            bestD = dist;
        }
    }
    return best != nullptr && InstanceBlendOffset(best, offset);
}

int g_testDisable = 0;

} // namespace gmhfr

// Vehicle shadows are drawn by the vehicle at its tick position, outside the
// blended model draw: move them with the instance (jet or mech) they belong to.
extern "C" void __cdecl GmHfr_ShadowAdjust(const std::uint8_t* vehicle, float* xyz) {
    using namespace gmhfr;
    if (vehicle == nullptr || xyz == nullptr || !Readable(vehicle + addr::kVehicleMechInstance, 4)) return;
    const std::uint8_t* best = nullptr;
    float bestD = 0.0f;
    for (std::uint32_t off : {addr::kVehiclePlaneInstance, addr::kVehicleMechInstance}) {
        const auto* inst = *reinterpret_cast<const std::uint8_t* const*>(vehicle + off);
        if (inst == nullptr || !Readable(inst + kInstanceXform, sizeof(float) * kXformFloats)) continue;
        const float d = DistanceSquared(reinterpret_cast<const float*>(inst + kInstanceXform) + 9, xyz);
        if (best == nullptr || d < bestD) {
            best = inst;
            bestD = d;
        }
    }
    float offset[3] = {0.0f, 0.0f, 0.0f};
    const bool moved = best != nullptr && bestD <= 2000.0f * 2000.0f && InstanceBlendOffset(best, offset);
    if (g_trace.active)
        Log("SH in=(%.2f %.2f %.2f) out=(%.2f %.2f %.2f) %s", xyz[0], xyz[1], xyz[2], xyz[0] + offset[0],
            xyz[1] + offset[1], xyz[2] + offset[2], moved ? "blend" : "raw");
    if (!moved) return;
    for (int i = 0; i < 3; ++i) xyz[i] += offset[i];
}

extern "C" void GmHfr_ShadowStub();

namespace gmhfr {

bool InstallWorldInterpolation(const Config& config) {
    g_testDisable = config.testDisable;
    g_maxDistanceSq = static_cast<float>(config.maxDistance * config.maxDistance);
    // Objects can legitimately spin fast (transform animations); teleports
    // are caught by the distance check, so allow at least 150 degrees per tick.
    const double maxAngle = config.maxAngleDegrees > 150.0 ? config.maxAngleDegrees : 150.0;
    g_maxAngle = static_cast<float>(maxAngle * kPi / 180.0);
    g_table = static_cast<Entry*>(
        VirtualAlloc(nullptr, sizeof(Entry) * kTableSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (g_table == nullptr) return false;
    void* trampoline = MakeTrampoline(addr::kRenderInstance, addr::kRenderInstancePrologueLen);
    if (trampoline == nullptr) return false;
    g_renderInstance = reinterpret_cast<RenderInstanceFn>(trampoline);
    if (!RedirectCall(addr::kRenderInstanceRootCall, reinterpret_cast<const void*>(&GmHfr_SceneNodeRenderRoot)))
        return false;
    void* presentTrampoline = MakeTrampoline(addr::kPresent, addr::kPresentPrologueLen);
    if (presentTrampoline == nullptr) return false;
    g_present = reinterpret_cast<PresentFn>(presentTrampoline);
    if (!WriteJump(addr::kPresent, reinterpret_cast<void*>(&GmHfr_PresentHook), addr::kPresentPrologueLen))
        return false;
    if (!RedirectCall(addr::kShadowDrawCall, reinterpret_cast<const void*>(&GmHfr_ShadowStub))) return false;
    return WriteJump(addr::kRenderInstance, reinterpret_cast<void*>(&GmHfr_RenderInstanceHook),
                     addr::kRenderInstancePrologueLen);
}

void WorldFrameEnd() {
    // Called at Present: everything drawn this frame is still alive. Leave the
    // simulation-visible state as the unmodified game would after a frame:
    //  - blended draws: recompute the node transform caches from the restored
    //    authoritative instance state;
    //  - driven instances (placed per frame from blended parents, e.g. guns):
    //    their raw state moved with alpha, so extrapolate it to alpha = 1 (the
    //    current tick) and recompute their caches too.
    if (g_timeline.inRender && g_timeline.active) {
        for (std::uint32_t i = 0; i < g_drawnCount; ++i) {
            const DrawnTree& d = g_drawn[i];
            float* root = reinterpret_cast<float*>(d.instance + kInstanceXform);
            // Instances the game places every frame from blended parents
            // (driven) are left alone: the game re-places them from the
            // restored parents next frame. Extrapolating them to the tick
            // state here produced wild transforms (long streaks across the
            // terrain near the jet, missing afterburner flames).
            if (d.driven != nullptr) continue;
            if (g_testDisable & 2) continue;
            kNodeTransforms(d.node, d.instance, root, 1);
            ++g_statRecomputed;
        }
    }
    g_drawnCount = 0;
}

void ResetWorldInterpolation() {
    g_drawnCount = 0;
    // Entries from older generations are treated as free by Fresh().
}

std::string DescribeWorldStats() {
    char buf[256];
    std::snprintf(buf, sizeof(buf), "world[blend=%u posed=%u driven=%u new_est=%u successor=%u pass=%u snap=%u nonrigid=%u full=%u recompute=%u extrap=%u overflow=%u]",
                  g_statBlended, g_statPosed, g_statDriven, g_statEstimated, g_statSuccessor, g_statPassed, g_statSnapped, g_statLinear, g_statFull, g_statRecomputed, g_statExtrapolated, g_drawnOverflow);
    g_statRecomputed = g_statExtrapolated = g_drawnOverflow = 0;
    g_statBlended = g_statPassed = g_statSnapped = g_statFull = g_statLinear = g_statPosed = g_statDriven = g_statEstimated = g_statSuccessor = 0;
    return buf;
}

} // namespace gmhfr
