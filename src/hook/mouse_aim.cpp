#include "hook/mouse_aim.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/guard.h"
#include "hook/hud_interp.h"
#include "hook/interp_math.h"
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/trace.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

// Mouse aim (War Thunder style) on top of the game's own controls.
//
// Native control: FUN_00447b30 (once per tick) turns DirectInput mouse motion
// into a screen cursor (0x66511c/0x665120, pixels from the centre, clamped);
// the vehicle aims its weapons along the camera ray through that cursor and
// turns when it nears the screen edge.
//
// Here the mouse instead turns a free aim direction, polled every presented
// frame so the view responds at display rate. Each tick the cursor is placed
// where that direction projects in the game's real camera (the view globals
// hold it during ticks, see RestoreAuthoritativeView), so the game itself
// steers and aims toward it. The displayed view is the game camera rotated
// around the player's vehicle to look along the aim direction.

extern "C" std::uint8_t* g_gmhfrHudPlayer;

namespace gmhfr {
namespace {

using PollFn = std::uint8_t(__cdecl*)();
using MouseReadFn = void(__cdecl*)(std::int32_t sensitivityIndex);
using ProjectFn = int(__cdecl*)(const float* world, float* screen);
using ScreenSizeFn = std::uint32_t(__cdecl*)();
using SpriteDrawFn = void(__attribute__((thiscall))*)(void* batch, std::int32_t sprite, float angle, float x, float y,
                                                      float sx, float sy, std::uint32_t color);

const PollFn kPoll = reinterpret_cast<PollFn>(addr::kDinputPoll);
const MouseReadFn kMouseReadFn = reinterpret_cast<MouseReadFn>(addr::kMouseRead);
const ProjectFn kProjectFn = reinterpret_cast<ProjectFn>(addr::kWorldToScreen);
const ScreenSizeFn kWidth = reinterpret_cast<ScreenSizeFn>(addr::kScreenWidth);
const ScreenSizeFn kHeight = reinterpret_cast<ScreenSizeFn>(addr::kScreenHeight);
const SpriteDrawFn kSprite = reinterpret_cast<SpriteDrawFn>(addr::kSpriteDraw);

constexpr float kWorldUp[3] = {0.0f, 0.0f, 1.0f};
constexpr float kPitchLimit = 80.0f * kPi / 180.0f;
constexpr float kTargetDistance = 10000.0f;

float g_sensitivity = 0.06f * kPi / 180.0f; // radians per mouse count
bool g_invertY = false;

// Aim state.
bool g_aimValid = false;
float g_yaw = 0.0f, g_pitch = 0.0f;
float g_yawSign = 1.0f; // +1: increasing yaw turns toward screen right
std::uint32_t g_aimGeneration = 0;

// Mouse motion polled per frame, handed to the game's own per-tick read.
bool g_polled = false;
std::int32_t g_pending[3] = {};

// Camera convention (detected): forward = g_fwdSign * row g_fwdRow of the 3x3.
bool g_convValid = false;
int g_fwdRow = 0;
float g_fwdSign = 1.0f;
int g_rightRow = 1, g_upRow = 2;
float g_rightSign = 1.0f, g_upSign = 1.0f;
float g_focalX = 0.0f, g_focalY = 0.0f;

// Raw game camera (latest main view), and its key.
const void* g_mainKey = nullptr;
std::uint32_t g_mainKeyFrame = 0;
bool g_camValid = false;
float g_camPos[3] = {}, g_camRot[9] = {};

// Player vehicle position per tick: [[player+0x174]+0x8]+0x948.
bool g_vehValid = false;
std::uint32_t g_vehSerial = 0;
float g_veh[3][3] = {}; // ticks k-2, k-1, k

std::uint32_t g_activeFrame = 0xffffffffu;

float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void Cross(const float* a, const float* b, float* o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool Normalize(float* v) {
    const float l = std::sqrt(Dot(v, v));
    if (l < 1e-6f) return false;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return true;
}
// Rodrigues rotation of v about unit axis k by angle a.
void Rotate(const float* v, const float* k, float a, float* o) {
    const float c = std::cos(a), s = std::sin(a), d = Dot(k, v);
    float kxv[3];
    Cross(k, v, kxv);
    for (int i = 0; i < 3; ++i) o[i] = v[i] * c + kxv[i] * s + k[i] * d * (1.0f - c);
}

void AimDir(float* d) {
    const float cp = std::cos(g_pitch);
    d[0] = cp * std::cos(g_yaw);
    d[1] = cp * std::sin(g_yaw);
    d[2] = std::sin(g_pitch);
}

void Forward(const float* rot, float* f) {
    for (int i = 0; i < 3; ++i) f[i] = g_fwdSign * rot[g_fwdRow * 3 + i];
}

bool PlayerVehiclePos(float* out) {
    std::uint8_t* player = g_gmhfrHudPlayer;
    if (player == nullptr || !Readable(player + 0x174, 4)) return false;
    std::uint8_t* pobj = *reinterpret_cast<std::uint8_t**>(player + 0x174);
    if (pobj == nullptr || !Readable(pobj + 0x8, 4)) return false;
    std::uint8_t* veh = *reinterpret_cast<std::uint8_t**>(pobj + 0x8);
    if (veh == nullptr || !Readable(veh + 0x948, 12)) return false;
    std::memcpy(out, veh + 0x948, 12);
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// In gameplay with the HUD up (not menus, cutscenes, loading).
bool InGameplay() {
    return g_timeline.active && HudReticleFrame() + 2 >= g_timeline.frameSerial && g_gmhfrHudPlayer != nullptr;
}

// Tick time, when the view globals hold the game's real camera (g_cam*):
// measures the camera convention once by projecting along its axes - which
// rotation row looks forward, which are screen-right and screen-up, and the
// focal lengths in pixels. After that the cursor is computed from the
// recorded camera pose alone (the view globals at tick time are not always
// the chase camera).
void DetectConvention() {
    if (g_convValid || !g_camValid) return;
    const float cx = kWidth() * 0.5f, cy = kHeight() * 0.5f;
    float best = 1e9f;
    int fr = 0;
    float fs = 1.0f;
    for (int r = 0; r < 3; ++r)
        for (float s : {1.0f, -1.0f}) {
            float p[3], scr[3];
            for (int i = 0; i < 3; ++i) p[i] = g_camPos[i] + s * g_camRot[r * 3 + i] * 1000.0f;
            if (!kProjectFn(p, scr)) continue;
            const float d = std::fabs(scr[0] - cx) + std::fabs(scr[1] - cy);
            if (d < best) {
                best = d;
                fr = r;
                fs = s;
            }
        }
    if (best > 8.0f) return; // globals are not this camera right now
    int rr = -1, ur = -1;
    float rs = 1.0f, us = 1.0f, fx = 0.0f, fy = 0.0f;
    for (int r = 0; r < 3; ++r) {
        if (r == fr) continue;
        float p[3], scr[3];
        for (int i = 0; i < 3; ++i) p[i] = g_camPos[i] + fs * g_camRot[fr * 3 + i] * 1000.0f + g_camRot[r * 3 + i] * 100.0f;
        if (!kProjectFn(p, scr)) return;
        const float dx = scr[0] - cx, dy = scr[1] - cy;
        if (std::fabs(dx) > std::fabs(dy)) {
            rr = r;
            rs = dx > 0.0f ? 1.0f : -1.0f;
            fx = std::fabs(dx) * 10.0f; // pixels per unit of tan(angle)
        } else {
            ur = r;
            us = dy < 0.0f ? 1.0f : -1.0f;
            fy = std::fabs(dy) * 10.0f;
        }
    }
    if (rr < 0 || ur < 0 || fx < 1.0f || fy < 1.0f) return;
    g_fwdRow = fr;
    g_fwdSign = fs;
    g_rightRow = rr;
    g_rightSign = rs;
    g_upRow = ur;
    g_upSign = us;
    g_focalX = fx;
    g_focalY = fy;
    // Which way is screen-right in yaw terms: d(fwd)/d(yaw) = up x fwd for a rotation about +z.
    float f[3], h[3], right[3];
    Forward(g_camRot, f);
    Cross(kWorldUp, f, h);
    for (int i = 0; i < 3; ++i) right[i] = g_rightSign * g_camRot[g_rightRow * 3 + i];
    g_yawSign = Dot(h, right) >= 0.0f ? 1.0f : -1.0f;
    g_convValid = true;
    Log("aim: camera forward=%crow%d right=%crow%d up=%crow%d focal=(%.0f %.0f) yaw sign %+.0f",
        fs > 0 ? '+' : '-', fr, rs > 0 ? '+' : '-', rr, us > 0 ? '+' : '-', ur, fx, fy, g_yawSign);
}

void ResetAimToCamera() {
    float f[3];
    Forward(g_camRot, f);
    if (!Normalize(f)) return;
    g_yaw = std::atan2(f[1], f[0]);
    g_pitch = std::asin(f[2] > 1.0f ? 1.0f : (f[2] < -1.0f ? -1.0f : f[2]));
    g_aimValid = true;
    g_aimGeneration = g_timeline.generation;
}

// Replaces `call FUN_004de100` inside FUN_00447b30: hand over the motion
// gathered by the per-frame polls instead of polling again.
extern "C" std::uint8_t __cdecl GmHfr_MousePoll() {
    if (!g_polled) return kPoll();
    auto* state = reinterpret_cast<std::int32_t*>(addr::kMouseState);
    state[0] = g_pending[0];
    state[1] = g_pending[1];
    state[2] = g_pending[2];
    g_pending[0] = g_pending[1] = g_pending[2] = 0;
    return 1;
}

// Replaces `call FUN_00447b30` at 0x413d36 (per tick): run the game's mouse
// read, then put the cursor where the aim direction projects.
extern "C" void __cdecl GmHfr_MouseRead(std::int32_t arg) {
    kMouseReadFn(arg);
    // Vehicle position history (tick state) for the orbit pivot.
    float v[3];
    if (PlayerVehiclePos(v)) {
        const std::uint32_t serial = g_timeline.tickSerial;
        if (!g_vehValid || serial - g_vehSerial != 1) {
            for (auto& s : g_veh) std::memcpy(s, v, sizeof(v));
        } else {
            std::memcpy(g_veh[0], g_veh[1], sizeof(v));
            std::memcpy(g_veh[1], g_veh[2], sizeof(v));
            std::memcpy(g_veh[2], v, sizeof(v));
        }
        g_vehSerial = serial;
        g_vehValid = true;
    } else {
        g_vehValid = false;
    }
    if (!InGameplay() || !g_camValid) return;
    DetectConvention();
    if (!g_convValid) return;
    if (!g_aimValid || g_aimGeneration != g_timeline.generation) ResetAimToCamera();

    // Project the aim direction through the game's camera (recorded pose).
    float d[3], f[3], r[3], u[3];
    AimDir(d);
    for (int i = 0; i < 3; ++i) {
        f[i] = g_fwdSign * g_camRot[g_fwdRow * 3 + i];
        r[i] = g_rightSign * g_camRot[g_rightRow * 3 + i];
        u[i] = g_upSign * g_camRot[g_upRow * 3 + i];
    }
    const float z = Dot(d, f), cxr = Dot(d, r), cyu = Dot(d, u);
    const float hw = kWidth() * 0.5f, hh = kHeight() * 0.5f;
    const bool front = z > 0.05f;
    float x, y;
    if (front) {
        x = g_focalX * cxr / z;
        y = -g_focalY * cyu / z;
    } else {
        // Beside or behind the game camera: full deflection toward that side.
        x = cxr;
        y = -cyu;
        if (std::fabs(x) < 1e-4f && std::fabs(y) < 1e-4f) x = 1.0f;
    }
    // Keep the direction when limiting to the screen edge.
    const float m = std::fmax(std::fabs(x) / hw, std::fabs(y) / hh);
    if (!front || m > 1.0f) {
        x /= m;
        y /= m;
    }
    *reinterpret_cast<float*>(addr::kCursorX) = x;
    *reinterpret_cast<float*>(addr::kCursorY) = y;
    if (g_trace.active)
        Log("A yaw=%.2f pitch=%.2f cursor=(%.1f %.1f)%s", g_yaw * 180.0f / kPi, g_pitch * 180.0f / kPi, x, y,
            front ? "" : " behind");
}

// Replaces `call FUN_00440190` at 0x441202 in the reticle module draw: the
// game draws its rotating reticle ring sprite there (material hud+0xee0 set,
// sprite batch open). Draw the mouse-aim ring with the same sprite at the
// screen centre right after it, inside the same batch.
using RingDrawFn = void(__attribute__((thiscall))*)(void* module, float* pos, std::uint32_t color, float angle,
                                                   std::uint32_t flag);
const RingDrawFn kRingDraw = reinterpret_cast<RingDrawFn>(addr::kReticleRingDraw);

extern "C" void __attribute__((thiscall)) GmHfr_ReticleRingDraw(std::uint8_t* module, float* pos, std::uint32_t color,
                                                               float angle, std::uint32_t flag) {
    kRingDraw(module, pos, color, angle, flag);
    if (!MouseAimActive() || module == nullptr) return;
    auto* vp = *reinterpret_cast<std::uint8_t**>(module + 4);
    if (vp == nullptr) return;
    // HUD space: x = x0 + scaleX * px, y = y0 + h * (py / screenH) (FUN_00440190).
    const auto vi = reinterpret_cast<std::int32_t*>(vp);
    const auto vf = reinterpret_cast<float*>(vp);
    const float x = static_cast<float>(vi[0]) + vf[6] * (static_cast<float>(kWidth()) * 0.5f);
    const float y = static_cast<float>(vi[1]) + static_cast<float>(vi[5]) * 0.5f;
    kSprite(reinterpret_cast<void*>(addr::kSpriteBatch), 0x27, 0.0f, x, y, vf[6] * 0.6f, vf[7] * 0.6f,
            0x90ffffffu);
}

} // namespace

bool MouseAimActive() { return g_activeFrame == g_timeline.frameSerial; }

void MouseAimOnFrame() {
    if (!InGameplay()) {
        g_polled = false;
        g_pending[0] = g_pending[1] = g_pending[2] = 0;
        return;
    }
    if (!kPoll()) return;
    const auto* state = reinterpret_cast<const std::int32_t*>(addr::kMouseState);
    for (int i = 0; i < 3; ++i) g_pending[i] += state[i];
    g_polled = true;
    if (!g_aimValid) return;
    g_yaw += g_yawSign * static_cast<float>(state[0]) * g_sensitivity;
    const float dy = static_cast<float>(state[1]) * g_sensitivity;
    g_pitch += g_invertY ? -dy : dy; // verified in game: mouse forward looks up
    if (g_pitch > kPitchLimit) g_pitch = kPitchLimit;
    if (g_pitch < -kPitchLimit) g_pitch = -kPitchLimit;
    g_yaw = std::remainder(g_yaw, 2.0f * kPi);
}

bool MouseAimView(const void* key, const float in[12], float out[12]) {
    if (!g_timeline.inRender || ActiveViewport() != 0) return false;
    // The first view of the frame in viewport 0 is the main (chase) camera.
    if (g_mainKeyFrame != g_timeline.frameSerial) {
        g_mainKeyFrame = g_timeline.frameSerial;
        g_mainKey = key;
    }
    if (key != g_mainKey) return false;
    std::memcpy(g_camPos, in, 12);
    std::memcpy(g_camRot, in + 3, 36);
    g_camValid = true;
    if (!InGameplay() || !g_convValid || !g_aimValid || g_aimGeneration != g_timeline.generation) return false;

    float pivot[3];
    if (g_vehValid) {
        for (int i = 0; i < 3; ++i) pivot[i] = Blend3(g_veh[0][i], g_veh[1][i], g_veh[2][i], g_timeline.w);
    } else if (!PlayerVehiclePos(pivot)) {
        return false;
    }
    float gf[3], aim[3];
    Forward(out + 3, gf);
    if (!Normalize(gf) || std::fabs(gf[2]) > 0.99f) return false;
    AimDir(aim);
    const float gyaw = std::atan2(gf[1], gf[0]);
    const float gpitch = std::asin(gf[2]);
    const float dyaw = std::remainder(g_yaw - gyaw, 2.0f * kPi);
    const float dpitch = g_pitch - gpitch;
    float axis[3];
    Cross(gf, kWorldUp, axis); // rotating about cross(fwd, up) by +a raises the view
    if (!Normalize(axis)) return false;
    auto apply = [&](const float* v, float* o) {
        float t[3];
        Rotate(v, axis, dpitch, t);
        Rotate(t, kWorldUp, dyaw, o);
    };
    float rot[9], off[3], pos[3];
    for (int r = 0; r < 3; ++r) apply(out + 3 + r * 3, rot + r * 3);
    for (int i = 0; i < 3; ++i) off[i] = out[i] - pivot[i];
    apply(off, pos);
    for (int i = 0; i < 3; ++i) out[i] = pivot[i] + pos[i];
    std::memcpy(out + 3, rot, sizeof(rot));
    g_activeFrame = g_timeline.frameSerial;
    return true;
}

bool InstallMouseAim(const Config& config) {
    g_sensitivity = static_cast<float>(config.aimSensitivity * kPi / 180.0);
    g_invertY = config.aimInvertY;
    if (!RedirectCall(addr::kMouseReadCall, reinterpret_cast<const void*>(&GmHfr_MouseRead))) return false;
    if (!RedirectCall(addr::kMousePollCall, reinterpret_cast<const void*>(&GmHfr_MousePoll))) return false;
    return RedirectCall(addr::kReticleRingCall, reinterpret_cast<const void*>(&GmHfr_ReticleRingDraw));
}

} // namespace gmhfr
