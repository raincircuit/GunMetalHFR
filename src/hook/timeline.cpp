#include "hook/timeline.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/camera_interp.h"
#include "hook/trace.h"
#include "hook/world_interp.h"
#include "hook/hud_interp.h"
#include "hook/effects.h"
#include "hook/guard.h"
#include "hook/autotest.h"
#include "hook/patch.h"
#include "hook/mouse_aim.h"

#include <windows.h>
#include <mmsystem.h>

#include <cmath>

namespace gmhfr {

Timeline g_timeline;

namespace {

Config g_config;
bool g_enabled = false;

// Native values captured on the first frame.
bool g_captured = false;
std::int32_t g_nativeMaxFrameTime = 0;
std::int32_t g_nativeVariableUpdate = 0;
std::int32_t g_nativeVariableStep = 0;
bool g_forced = false;
int g_stepMs = 30;

LARGE_INTEGER g_frequency{};
std::int64_t g_lastFrame = 0;
double g_accumulatorMs = 0.0;
std::int64_t g_nextDeadline = 0;
std::int64_t g_period = 0;
bool g_resetKeyDown = false;
int g_ticksThisFrame = 0;

// Animation clock state.
std::uint32_t g_animFrame = 0;
std::int32_t g_lastSim = 0;
bool g_simRunning = false;
double g_lastAnim = 0.0;

// Watchdog: every tick the plugin grants must advance the game's simulation
// clock by exactly one step. Frames where the clock does not move (pause,
// menus) are skipped; a window of 125 granted ticks (5 s) with more than 20 %
// of them unaccounted for means the game is not running the schedule the
// plugin hands it, and the plugin falls back to the native mode.
std::int32_t g_wdLastSim = 0;
int g_wdLastTicks = -1;
std::uint32_t g_wdTicks = 0;
std::uint32_t g_wdMismatch = 0;
std::uint32_t g_wdTotalMismatch = 0;
bool g_wdTripped = false;

// Health counters.
std::int64_t g_healthStart = 0;
std::uint32_t g_healthFrames = 0;
std::uint32_t g_healthTicks = 0;
double g_healthAlpha = 0.0;
std::uint32_t g_healthDropped = 0;

template <typename T> T& Field(std::uint8_t* base, std::uint32_t offset) {
    return *reinterpret_cast<T*>(base + offset);
}

std::int64_t Now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double ToMs(std::int64_t ticks) { return static_cast<double>(ticks) * 1000.0 / g_frequency.QuadPart; }

void Pace() {
    if (g_period <= 0) return;
    std::int64_t now = Now();
    if (g_nextDeadline == 0 || now - g_nextDeadline > g_period) {
        g_nextDeadline = now + g_period; // first frame or we fell behind: rebase
        return;
    }
    for (;;) {
        now = Now();
        const std::int64_t remaining = g_nextDeadline - now;
        if (remaining <= 0) break;
        const double ms = ToMs(remaining);
        if (ms > 2.0) Sleep(static_cast<DWORD>(ms - 1.5));
        else YieldProcessor();
    }
    g_nextDeadline += g_period;
}

// Menus, briefing and loading screens never reach GmHfr_OnFrame; they are
// paced here, before Present, with their own deadline.
bool g_gameplayFrame = false;
std::int64_t g_menuPeriod = 0;
std::int64_t g_menuDeadline = 0;

void RestoreNativeMode(std::uint8_t* game) {
    if (!g_forced) return;
    Field<std::int32_t>(game, game::kVariableUpdate) = g_nativeVariableUpdate;
    Field<std::int32_t>(game, game::kVariableStep) = g_nativeVariableStep;
    g_forced = false;
}

// Returns false when the plugin must stop owning the schedule.
bool WatchdogOk(std::uint8_t* game) {
    const std::int32_t sim = Field<std::int32_t>(game, game::kSimTime);
    if (g_wdLastTicks >= 0) {
        const std::int32_t delta = sim - g_wdLastSim;
        // Not running (0), or a discontinuity such as a level start (clock reset).
        if (delta > 0 && delta <= 10 * g_stepMs) {
            const std::int32_t expected = g_wdLastTicks * g_stepMs;
            g_wdTicks += static_cast<std::uint32_t>(g_wdLastTicks);
            if (delta != expected) {
                const std::int32_t diff = delta > expected ? delta - expected : expected - delta;
                const std::uint32_t miss = static_cast<std::uint32_t>((diff + g_stepMs - 1) / g_stepMs);
                g_wdMismatch += miss;
                g_wdTotalMismatch += miss;
            }
        }
    }
    g_wdLastSim = sim;
    if (g_wdTicks >= 125) {
        const bool bad = g_wdMismatch * 5 > g_wdTicks;
        if (bad) {
            Log("watchdog: %u of %u granted ticks did not advance the simulation clock by one %d ms step",
                g_wdMismatch, g_wdTicks, g_stepMs);
            if (g_config.watchdog == Config::Watchdog::kFallback) {
                g_wdTripped = true;
                Log("watchdog: falling back to the native frame schedule for the rest of the session");
                return false;
            }
        }
        g_wdTicks = g_wdMismatch = 0;
    }
    return true;
}

bool PollResetKey() {
    if (g_config.timelineResetVirtualKey == 0) return false;
    const bool down = (GetAsyncKeyState(static_cast<int>(g_config.timelineResetVirtualKey)) & 0x8000) != 0;
    const bool pressed = down && !g_resetKeyDown;
    g_resetKeyDown = down;
    return pressed;
}

void SetBlendWeights() {
    const float a = g_timeline.alpha;
    if (g_config.curve) {
        g_timeline.w[0] = 0.5f * (1.0f - a) * (1.0f - a);
        g_timeline.w[1] = 0.5f + a - a * a;
        g_timeline.w[2] = 0.5f * a * a;
    } else {
        g_timeline.w[0] = 0.0f;
        g_timeline.w[1] = 1.0f - a;
        g_timeline.w[2] = a;
    }
}

bool g_worldFeature = false;
bool g_cameraFeature = false;
bool g_aimFeature = false;

// Tick-locked clock. Game code that measures real time with timeGetTime while
// a tick runs would see the presentation cadence (whole frames per tick,
// e.g. 38.9 or 44.4 ms at 175 fps) instead of the native 40 ms. While ticks run, the
// game's timeGetTime returns a clock that advances exactly one step per tick;
// elsewhere it returns real time. The result never goes backwards.
using TimeGetTimeFn = DWORD(WINAPI*)();
TimeGetTimeFn g_realTimeGetTime = nullptr;
bool g_inTicks = false;
bool g_tickClockValid = false;
DWORD g_tickClockBase = 0;   // real time at the clock's origin
double g_tickClockMs = 0.0;  // simulated time since the origin
DWORD g_lastGameTime = 0;

DWORD WINAPI GameTimeGetTime() {
    const DWORD real = g_realTimeGetTime();
    DWORD t = g_inTicks && g_tickClockValid ? g_tickClockBase + static_cast<DWORD>(g_tickClockMs) : real;
    if (static_cast<std::int32_t>(t - g_lastGameTime) < 0) t = g_lastGameTime;
    g_lastGameTime = t;
    return t;
}
} // namespace

bool InstallTickClock() {
    if (g_config.testDisable & 8) { // diagnosis: the game keeps the real timeGetTime
        Log("test: tick-locked timeGetTime disabled");
        return true;
    }
    auto* slot = reinterpret_cast<TimeGetTimeFn*>(addr::kTimeGetTimeIat);
    if (*slot == nullptr) return false;
    g_realTimeGetTime = *slot;
    g_lastGameTime = g_realTimeGetTime();
    const TimeGetTimeFn hook = &GameTimeGetTime;
    return WriteCode(addr::kTimeGetTimeIat, &hook, sizeof(hook));
}

void InitTimeline(const Config& config, std::uint32_t features) {
    g_config = config;
    g_worldFeature = (features & kFeatureWorld) != 0;
    g_cameraFeature = (features & kFeatureCamera) != 0;
    g_aimFeature = (features & kFeatureAim) != 0;
    g_enabled = (features & kFeatureCore) != 0;
    QueryPerformanceFrequency(&g_frequency);
    int fps = config.presentationFps;
    if (fps < 0) {
        DEVMODEA mode{};
        mode.dmSize = sizeof(mode);
        fps = EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
                  ? static_cast<int>(mode.dmDisplayFrequency)
                  : 60;
        Log("timeline: desktop refresh rate %d Hz", fps);
    }
    g_period = fps > 0 ? g_frequency.QuadPart / fps : 0;
    const int menuFps = config.menuFps < 0 ? fps : config.menuFps;
    g_menuPeriod = menuFps > 0 ? g_frequency.QuadPart / menuFps : 0;
    Log("timeline: menu limiter %s (%d fps)", menuFps > 0 ? "on" : "off", menuFps);
    Log("timeline: presentation limiter %s (%d fps)", fps > 0 ? "on" : "off", fps);
    timeBeginPeriod(1);
    InitTrace(config);
}

int ActiveViewport() {
    using GetWorldFn = std::uint8_t*(__attribute__((thiscall))*)(void* self);
    auto* game = *reinterpret_cast<std::uint8_t**>(static_cast<std::uintptr_t>(addr::kGameSingleton));
    if (game == nullptr || !Readable(game, 4)) return -1;
    auto* vtbl = *reinterpret_cast<void***>(game);
    if (!IsGameVtable(vtbl, game::kVtblGetWorld / 4 + 1)) return -1;
    auto getWorld = reinterpret_cast<GetWorldFn>(vtbl[game::kVtblGetWorld / 4]);
    std::uint8_t* world = getWorld(game);
    if (world == nullptr || !Readable(world + world::kActiveViewport, 4)) return -1;
    std::uint32_t vp = *reinterpret_cast<std::uint32_t*>(world + world::kActiveViewport);
    if (vp == 0xffff) vp = 0;
    return vp < 4 ? static_cast<int>(vp) : -1;
}

void PaceNonGameplayFrame() {
    if (g_gameplayFrame) {
        g_gameplayFrame = false;
        g_menuDeadline = 0;
        return;
    }
    static std::int64_t s_logStart = 0;
    static std::uint32_t s_frames = 0;
    std::int64_t now = Now();
    ++s_frames;
    if (s_logStart == 0) s_logStart = now;
    else if (ToMs(now - s_logStart) >= 5000.0) {
        if (g_config.healthLog) Log("menu: fps=%.1f", s_frames * 1000.0 / ToMs(now - s_logStart));
        s_logStart = now;
        s_frames = 0;
    }
    if (g_menuPeriod <= 0) return;
    if (g_menuDeadline == 0 || now - g_menuDeadline > g_menuPeriod) {
        g_menuDeadline = now + g_menuPeriod;
        return;
    }
    for (;;) {
        now = Now();
        const std::int64_t remaining = g_menuDeadline - now;
        if (remaining <= 0) break;
        const double ms = ToMs(remaining);
        if (ms > 2.0) Sleep(static_cast<DWORD>(ms - 1.5));
        else YieldProcessor();
    }
    g_menuDeadline += g_menuPeriod;
}

namespace {
using PresentFn = std::uint32_t(__attribute__((thiscall))*)(void* renderer, std::uint32_t a1);
PresentFn g_standalonePresent = nullptr;
} // namespace

} // namespace gmhfr

extern "C" std::uint32_t __attribute__((thiscall)) GmHfr_StandalonePresent(void* renderer, std::uint32_t a1) {
    gmhfr::AutotestBeforePresent();
    gmhfr::PaceNonGameplayFrame();
    return gmhfr::g_standalonePresent(renderer, a1);
}

namespace gmhfr {

bool InstallStandalonePresent() {
    void* p = MakeTrampoline(addr::kPresent, addr::kPresentPrologueLen);
    if (p == nullptr) return false;
    g_standalonePresent = reinterpret_cast<PresentFn>(p);
    return WriteJump(addr::kPresent, reinterpret_cast<void*>(&GmHfr_StandalonePresent), addr::kPresentPrologueLen);
}

void ResetTimeline(const char* reason) {
    g_tickClockValid = false;
    g_accumulatorMs = 0.0;
    g_timeline.alpha = 1.0f;
    SetBlendWeights();
    ++g_timeline.generation;
    g_nextDeadline = 0;
    g_lastFrame = 0;
    ResetCameraInterpolation();
    ResetWorldInterpolation();
    ResetHudInterpolation();
    ResetEffects();
    FlushGuardCache();
    if (reason != nullptr) Log("timeline: reset (%s)", reason);
}

void LogHealthIfDue() {
    if (!g_config.healthLog) return;
    const std::int64_t now = Now();
    if (g_healthStart == 0) {
        g_healthStart = now;
        return;
    }
    const double elapsed = ToMs(now - g_healthStart);
    if (elapsed < 1000.0) return;
    const double seconds = elapsed / 1000.0;
    Log("health: fps=%.1f ticks/s=%.1f avg_alpha=%.2f dropped_ticks=%u step=%dms wd_miss=%u %s %s %s",
        g_healthFrames / seconds, g_healthTicks / seconds,
        g_healthFrames ? g_healthAlpha / g_healthFrames : 0.0, g_healthDropped, g_stepMs, g_wdTotalMismatch,
        DescribeCameraStats().c_str(), DescribeWorldStats().c_str(), DescribeHudStats().c_str());
    g_healthStart = now;
    g_healthFrames = g_healthTicks = g_healthDropped = 0;
    g_healthAlpha = 0.0;
}

} // namespace gmhfr

using namespace gmhfr;

// Replaces the tick-count block at 0x45edc9. Returns the number of ticks to run
// this frame, or -1 to let the game take its native path (plugin inactive or a
// demo is being recorded or played back, which requires fixed mode).
extern "C" int __cdecl GmHfr_RunPerFrameSim() { return !g_timeline.active || g_ticksThisFrame > 0; }

// FUN_0044dd70 advances envelope timers by the step on every presented frame;
// natively that was once per tick. Feed it the time simulated this frame.
extern "C" std::uint32_t __cdecl GmHfr_EnvelopeStep() {
    using StepFn = std::uint32_t(__cdecl*)();
    const std::uint32_t step = reinterpret_cast<StepFn>(addr::kStepGetter)();
    if (!g_timeline.active) return step;
    return static_cast<std::uint32_t>(g_ticksThisFrame) * step;
}

extern "C" int __cdecl GmHfr_OnFrame(std::uint8_t* game) {
    g_timeline.inRender = false;
    g_timeline.active = false;
    g_inTicks = false;
    if (!g_enabled || game == nullptr) return -1;

    if (!g_captured) {
        g_nativeMaxFrameTime = Field<std::int32_t>(game, game::kMaxFrameTime);
        g_nativeVariableUpdate = Field<std::int32_t>(game, game::kVariableUpdate);
        g_nativeVariableStep = Field<std::int32_t>(game, game::kVariableStep);
        g_captured = true;
        g_stepMs = g_config.simulationMs > 0 ? g_config.simulationMs : g_nativeMaxFrameTime;
        Log("native: maxFrameTime=%d variableUpdate=%d variableUpdateTime=%d -> step=%dms",
            g_nativeMaxFrameTime, g_nativeVariableUpdate, g_nativeVariableStep, g_stepMs);
        if (g_stepMs < 5 || g_stepMs > 100) {
            Log("error: implausible simulation step %d ms; plugin stays inactive", g_stepMs);
            g_enabled = false;
            return -1;
        }
    }

    if (Field<std::int32_t>(game, game::kDemoRecord) != 0 || Field<std::int32_t>(game, game::kDemoPlay) != 0) {
        if (g_forced) {
            RestoreNativeMode(game);
            ResetTimeline("demo recording/playback: native fixed mode");
        }
        g_wdLastTicks = -1;
        return -1;
    }

    if (g_config.watchdog != Config::Watchdog::kOff && !WatchdogOk(game)) {
        RestoreNativeMode(game);
        ResetTimeline("watchdog");
        g_enabled = false;
        return -1;
    }

    // Own the schedule: variable mode with the native step keeps the step
    // getter and every direct maxFrameTime reader consistent, and skips the
    // native Sleep() and fixed-mode animation clock write.
    Field<std::int32_t>(game, game::kVariableUpdate) = 1;
    Field<std::int32_t>(game, game::kVariableStep) = g_stepMs;
    g_forced = true;
    g_timeline.active = true;

    Pace();
    g_gameplayFrame = true;
    const std::int64_t now = Now();
    if (g_lastFrame == 0) {
        g_lastFrame = now;
        StartTrace("first gameplay frame (level start)");
    }
    double dtMs = ToMs(now - g_lastFrame);
    g_lastFrame = now;

    if (PollResetKey()) ResetTimeline("manual reset key");
    if (dtMs > 250.0) {
        // Loading, saving or alt-tab: drop stale snapshots instead of smearing.
        ResetTimeline(nullptr);
        // A long stall is usually a level load: capture its opening camera pan.
        if (dtMs > 1000.0) StartTrace("after a long stall (level load?)");
    }

    g_accumulatorMs += dtMs;
    g_timeline.presentMs += dtMs;
    g_timeline.frameMs = dtMs > 100.0 ? 100.0 : dtMs;
    HudOnFrame();
    if (g_aimFeature) MouseAimOnFrame();
    g_timeline.stepMs = g_stepMs;
    int n = static_cast<int>(g_accumulatorMs / g_stepMs);
    g_accumulatorMs -= n * static_cast<double>(g_stepMs);
    if (n > g_config.maxTicksPerFrame) {
        g_healthDropped += n - g_config.maxTicksPerFrame;
        n = g_config.maxTicksPerFrame;
    }
    if (g_accumulatorMs < 0.0) g_accumulatorMs = 0.0;

    g_ticksThisFrame = n;
    g_wdLastTicks = n;
    g_timeline.tickSerial += static_cast<std::uint32_t>(n);
    if (n > 0 && g_cameraFeature) RestoreAuthoritativeView();
    if (g_realTimeGetTime != nullptr) {
        if (!g_tickClockValid) {
            // Origin: the current tick boundary in real time.
            g_tickClockBase = g_realTimeGetTime() - static_cast<DWORD>(g_accumulatorMs) -
                              static_cast<DWORD>(n * g_stepMs);
            g_tickClockMs = 0.0;
            g_tickClockValid = true;
        }
        g_tickClockMs += n * static_cast<double>(g_stepMs);
        g_inTicks = n > 0;
    }
    ++g_timeline.frameSerial;
    float alpha = static_cast<float>(g_accumulatorMs / g_stepMs);
    if (!(alpha >= 0.0f)) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    g_timeline.alpha = g_config.interpolation && !g_config.testFreezeAlpha ? alpha : 1.0f;
    SetBlendWeights();

    TraceFrame(n);
    AutotestOnGameplayFrame(dtMs);
    ++g_healthFrames;
    g_healthTicks += n;
    g_healthAlpha += alpha;
    LogHealthIfDue();
    return n;
}

// Replaces the fixed-mode animation clock write at 0x45f0b9. Runs at the start
// of each viewport's render pass, after the frame's ticks.
extern "C" void __cdecl GmHfr_OnAnimClock(std::uint8_t* game) {
    auto& anim = *reinterpret_cast<double*>(static_cast<std::uintptr_t>(addr::kAnimClock));
    const std::int32_t sim = Field<std::int32_t>(game, game::kSimTime);
    if (Field<std::int32_t>(game, game::kVariableUpdate) == 0) {
        anim = static_cast<double>(sim); // native fixed-mode behaviour
        return;
    }
    g_timeline.inRender = g_timeline.active;
    if (g_worldFeature) EffectsBeginRender();
    g_inTicks = false;
    if (!g_timeline.active || !g_config.interpolation || !g_config.animClock) {
        // Match the stock behaviour of the mode the game shipped in: its own
        // variable-update mode never writes this clock.
        if (g_nativeVariableUpdate == 0) anim = static_cast<double>(sim);
        return;
    }
    if (g_animFrame != g_timeline.frameSerial) {
        g_animFrame = g_timeline.frameSerial;
        // Ticks also run while the game is paused, without advancing the sim
        // clock; interpolating then would make the clock run backwards.
        if (sim != g_lastSim) g_simRunning = true;
        else if (g_ticksThisFrame > 0) g_simRunning = false;
        g_lastSim = sim;
    }
    double t = static_cast<double>(sim);
    if (g_simRunning) t += (static_cast<double>(g_timeline.alpha) - 1.0) * g_stepMs;
    if (t < g_lastAnim && g_lastAnim - t < 2.0 * g_stepMs) t = g_lastAnim; // never step back
    g_lastAnim = t;
    anim = t;
}
