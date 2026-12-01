#pragma once

#include <cmath>

namespace gmhfr {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }

// Signed shortest difference b - a for angles in radians.
inline float AngleDelta(float a, float b) {
    float d = std::fmod(b - a, kTwoPi);
    if (d > kPi) d -= kTwoPi;
    else if (d < -kPi) d += kTwoPi;
    return d;
}

inline float LerpAngle(float a, float b, float t) { return a + AngleDelta(a, b) * t; }

inline float DistanceSquared(const float* a, const float* b) {
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    return dx * dx + dy * dy + dz * dz;
}

struct Quat {
    float w, x, y, z;
};

// Row-major 3x3 (r[0..2] = row 0) to quaternion. Assumes an orthonormal matrix.
inline Quat QuatFromMatrix(const float* r) {
    Quat q;
    const float trace = r[0] + r[4] + r[8];
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r[7] - r[5]) / s;
        q.y = (r[2] - r[6]) / s;
        q.z = (r[3] - r[1]) / s;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        const float s = std::sqrt(1.0f + r[0] - r[4] - r[8]) * 2.0f;
        q.w = (r[7] - r[5]) / s;
        q.x = 0.25f * s;
        q.y = (r[1] + r[3]) / s;
        q.z = (r[2] + r[6]) / s;
    } else if (r[4] > r[8]) {
        const float s = std::sqrt(1.0f + r[4] - r[0] - r[8]) * 2.0f;
        q.w = (r[2] - r[6]) / s;
        q.x = (r[1] + r[3]) / s;
        q.y = 0.25f * s;
        q.z = (r[5] + r[7]) / s;
    } else {
        const float s = std::sqrt(1.0f + r[8] - r[0] - r[4]) * 2.0f;
        q.w = (r[3] - r[1]) / s;
        q.x = (r[2] + r[6]) / s;
        q.y = (r[5] + r[7]) / s;
        q.z = 0.25f * s;
    }
    return q;
}

inline void MatrixFromQuat(const Quat& q, float* r) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    r[0] = 1.0f - 2.0f * (yy + zz); r[1] = 2.0f * (xy - wz);        r[2] = 2.0f * (xz + wy);
    r[3] = 2.0f * (xy + wz);        r[4] = 1.0f - 2.0f * (xx + zz); r[5] = 2.0f * (yz - wx);
    r[6] = 2.0f * (xz - wy);        r[7] = 2.0f * (yz + wx);        r[8] = 1.0f - 2.0f * (xx + yy);
}

// Normalized lerp along the shorter arc; returns the full rotation angle between
// the inputs in `angle` (radians).
inline Quat Nlerp(Quat a, const Quat& b, float t, float& angle) {
    float dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
    if (dot < 0.0f) {
        a = {-a.w, -a.x, -a.y, -a.z};
        dot = -dot;
    }
    angle = 2.0f * std::acos(dot > 1.0f ? 1.0f : dot);
    Quat q{Lerp(a.w, b.w, t), Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t)};
    const float len = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (len > 1e-6f) {
        q.w /= len; q.x /= len; q.y /= len; q.z /= len;
    }
    return q;
}

// Weighted blend of three rotations (weights sum to 1), sign-aligned to the
// middle one. `angle` receives the larger of the two consecutive turns.
inline Quat Blend3(Quat a, const Quat& b, Quat c, const float w[3], float& angle) {
    auto dot = [](const Quat& p, const Quat& q) { return p.w * q.w + p.x * q.x + p.y * q.y + p.z * q.z; };
    if (dot(a, b) < 0.0f) a = {-a.w, -a.x, -a.y, -a.z};
    if (dot(c, b) < 0.0f) c = {-c.w, -c.x, -c.y, -c.z};
    const float d1 = dot(a, b), d2 = dot(b, c);
    angle = 2.0f * std::acos(std::fmin(d1 < d2 ? d1 : d2, 1.0f));
    Quat q{w[0] * a.w + w[1] * b.w + w[2] * c.w, w[0] * a.x + w[1] * b.x + w[2] * c.x,
           w[0] * a.y + w[1] * b.y + w[2] * c.y, w[0] * a.z + w[1] * b.z + w[2] * c.z};
    const float len = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (len > 1e-6f) {
        q.w /= len; q.x /= len; q.y /= len; q.z /= len;
    }
    return q;
}

inline float Blend3(float a, float b, float c, const float w[3]) { return w[0] * a + w[1] * b + w[2] * c; }

// Angles in radians, unwrapped around the middle one.
inline float Blend3Angle(float a, float b, float c, const float w[3]) {
    return b + w[0] * AngleDelta(b, a) + w[2] * AngleDelta(b, c);
}

// True when the 3x3 is orthonormal within `tolerance` (rows unit length,
// mutually orthogonal, right-handed).
inline bool IsRotation(const float* r, float tolerance) {
    auto dot = [&](int a, int b) { return r[a] * r[b] + r[a + 1] * r[b + 1] + r[a + 2] * r[b + 2]; };
    if (std::fabs(dot(0, 0) - 1.0f) > tolerance || std::fabs(dot(3, 3) - 1.0f) > tolerance ||
        std::fabs(dot(6, 6) - 1.0f) > tolerance)
        return false;
    if (std::fabs(dot(0, 3)) > tolerance || std::fabs(dot(0, 6)) > tolerance || std::fabs(dot(3, 6)) > tolerance)
        return false;
    const float det = r[0] * (r[4] * r[8] - r[5] * r[7]) - r[1] * (r[3] * r[8] - r[5] * r[6]) +
                      r[2] * (r[3] * r[7] - r[4] * r[6]);
    return det > 0.0f;
}

} // namespace gmhfr
