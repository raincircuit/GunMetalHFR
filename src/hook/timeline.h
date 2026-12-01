#pragma once

#include "common/config.h"

#include <cstdint>

namespace gmhfr {

// Presentation timeline shared by the interpolation layers. Written only on
// the game's main thread (the per-frame function), read by the hooks it calls.
struct Timeline {
    std::uint32_t tickSerial = 0;   // total simulation ticks run by the plugin
    std::uint32_t frameSerial = 0;  // presented frames
    std::uint32_t generation = 1;   // bumped on resets; snapshots of older generations are dropped
    float alpha = 1.0f;             // position between previous (0) and current (1) tick state
    // Blend weights for the states of tick k-2, k-1 and k (sum to 1). Linear
    // mode: {0, 1-alpha, alpha}. Curve mode: uniform quadratic B-spline.
    float w[3] = {0.0f, 0.0f, 1.0f};
    bool inRender = false;          // between the render-pass start and the next frame
    bool active = false;            // plugin owns the tick schedule this frame
    double presentMs = 0.0;         // presentation clock (sum of frame times)
    double frameMs = 0.0;           // duration of the current presented frame
    int stepMs = 40;                // simulation step
};

extern Timeline g_timeline;

void InitTimeline(const Config& config, std::uint32_t features);
void ResetTimeline(const char* reason);
void LogHealthIfDue();
// Redirects the game's timeGetTime import to the tick-locked clock.
bool InstallTickClock();
// Index of the viewport being rendered (0..3), or -1 if unknown.
int ActiveViewport();
// Called before every Present: caps frames that were not gameplay frames.
void PaceNonGameplayFrame();
// Present hook used when the world layer (which owns Present) is not
// installed: frame cap for non-gameplay frames and test screenshots.
bool InstallStandalonePresent();

} // namespace gmhfr

// Called from the assembly stubs.
extern "C" int __cdecl GmHfr_OnFrame(std::uint8_t* game);
extern "C" void __cdecl GmHfr_OnAnimClock(std::uint8_t* game);
extern "C" int __cdecl GmHfr_RunPerFrameSim();
extern "C" std::uint32_t __cdecl GmHfr_EnvelopeStep();
extern "C" void GmHfr_WorldFrameStub();
