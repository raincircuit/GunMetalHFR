#pragma once

#include "common/config.h"

#include <cstdint>
#include <string>

namespace gmhfr {

// Detours Model::RenderInstance (FUN_0054e6b0) and blends each instance's root
// transform for the duration of its draw.
bool InstallWorldInterpolation(const Config& config);
void ResetWorldInterpolation();
// Leaves simulation-visible node caches authoritative after the frame's draws (called at Present).
void WorldFrameEnd();
std::string DescribeWorldStats();
// Offset (blended minus authoritative position) the world layer applies to the
// instance this frame, for things the game draws at the instance's position
// outside Model::RenderInstance (vehicle shadows). False when not blended.
bool InstanceBlendOffset(const std::uint8_t* instance, float offset[3]);
// Same offset for the blended instance drawn this frame whose root is nearest to `pos`
// (within maxDistance): things placed at a vehicle's tick position outside its model draw,
// e.g. engine trails. False when none is near or it is not blended.
bool NearestBlendOffset(const float pos[3], float maxDistance, float offset[3]);
// Full transform version (rotation + position) as a D3D row-major world matrix: maps a
// world-space point placed with the instance's tick transform to where the blended model
// puts it this frame.
bool InstanceBlendTransform(const std::uint8_t* instance, float m[16]);
bool NearestBlendTransform(const float pos[3], float maxDistance, float m[16]);

} // namespace gmhfr
