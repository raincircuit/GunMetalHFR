#pragma once

#include "common/config.h"

#include <cstdint>

namespace gmhfr {

// Short per-frame diagnostic capture, started with diagnostics.trace_key.
struct Trace {
    bool active = false;
    std::uint32_t framesLeft = 0;
    float cameraPos[3] = {};
    bool cameraValid = false;
    int objectsThisFrame = 0;
};
extern Trace g_trace;

void InitTrace(const Config& config);
// Called once per frame from the tick hook (after the tick count is known).
void TraceFrame(int ticks);
// Starts a capture unless one is running (diagnostics.trace_key must be set).
void StartTrace(const char* why);
// Why the camera hook blended or passed the current view (set by Track).
extern const char* g_cameraReason;
// pos[3] followed by the rotation (9 floats, or 3 euler angles for kind 0).
void TraceCamera(int kind, const void* key, const float* in, const float* out, bool blended);
// Root transforms in the 15-float layout (rotation [0..8], position [9..11]).
void TraceObject(const void* key, std::uint32_t floats, const float* inRoot, const float* outRoot, const char* state);

} // namespace gmhfr
