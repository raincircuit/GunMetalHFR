#include "common/vector_upscale.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gmhfr {
namespace {

// Mitchell-Netravali cubic (B = 0.6, C = 0.2): smooths pixel staircases into
// curves while keeping corners reasonably crisp (B = 1 would be the B-spline).
float kB = 0.6f, kC = 0.2f; // tunable from the host tool
// Thin strokes and dots are cut at a higher level so they keep their width.
constexpr float kThin = 0.66f;
// Distance ramp stored per source pixel (0.5 = outline).
constexpr float kRamp = 0.7f;

float Cubic(float t) {
    t = std::fabs(t);
    if (t < 1.0f)
        return ((12 - 9 * kB - 6 * kC) * t * t * t + (-18 + 12 * kB + 6 * kC) * t * t + (6 - 2 * kB)) / 6.0f;
    if (t < 2.0f)
        return ((-kB - 6 * kC) * t * t * t + (6 * kB + 30 * kC) * t * t + (-12 * kB - 48 * kC) * t + (8 * kB + 24 * kC)) /
               6.0f;
    return 0.0f;
}

std::uint32_t Q(float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

float Lum(const Texel& p) { return 0.3f * p.r + 0.59f * p.g + 0.11f * p.b; }

// A coverage channel (alpha, or the bright fill of a two-tone sheet) prepared
// for outline extraction: the smooth field's stroke strength per texel.
struct Coverage {
    int w = 0, h = 0;
    std::vector<float> v, strength;

    float At(int x, int y) const {
        return v[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)];
    }
    float StrengthAt(int x, int y) const {
        return strength[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)];
    }
    void Prepare() {
        // Field at texel centres, maximum over the 3x3 neighbourhood: 1 inside
        // thick shapes, less on 1-pixel lines and single pixels.
        std::vector<float> field(v.size());
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float s = 0.0f;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                        s += At(x + i, y + j) * Cubic(static_cast<float>(i)) * Cubic(static_cast<float>(j));
                field[static_cast<std::size_t>(y) * w + x] = s;
            }
        strength.assign(v.size(), 0.0f);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float m = 0.0f;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                        m = std::max(m, field[static_cast<std::size_t>(std::clamp(y + j, 0, h - 1)) * w +
                                              std::clamp(x + i, 0, w - 1)]);
                strength[static_cast<std::size_t>(y) * w + x] = std::max(m, 0.2f);
            }
    }
    // Smooth value at an output position (weights wx/wy for the 4x4 support
    // starting at x0-1, y0-1) and its distance ramp (0.5 on the outline).
    float Ramp(int x0, int y0, const float* wx, const float* wy, float fx, float fy, float* smooth) const {
        float a = 0.0f;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) a += At(x0 + i - 1, y0 + j - 1) * wx[i] * wy[j];
        const float s = (1 - fx) * (1 - fy) * StrengthAt(x0, y0) + fx * (1 - fy) * StrengthAt(x0 + 1, y0) +
                        (1 - fx) * fy * StrengthAt(x0, y0 + 1) + fx * fy * StrengthAt(x0 + 1, y0 + 1);
        const float level = s * (0.5f + std::clamp((1.0f - s) * kThin, 0.0f, 0.22f));
        if (smooth != nullptr) *smooth = a;
        return (a - level) / s * kRamp + 0.5f;
    }
};

// Whole-sheet test: is the art two colours with anti-aliasing between them
// (white lettering in a black halo, bevelled digits)? Shaded or gradient art
// also has in-between colours, but inside regions rather than only where the
// two colours meet, so it fails the transition test and keeps its colours.
bool TwoTone(const Texel* in, int w, int h, float lo[3], float hi[3]) {
    const int n = w * h;
    float lmin = 1.0f, lmax = 0.0f;
    int visible = 0;
    for (int i = 0; i < n; ++i)
        if (in[i].a > 0.25f) {
            lmin = std::min(lmin, Lum(in[i]));
            lmax = std::max(lmax, Lum(in[i]));
            ++visible;
        }
    if (visible < 64 || lmax - lmin < 0.4f) return false;
    const float tol = 0.15f * (lmax - lmin);
    auto cls = [&](int x, int y) { // -1 invisible, 0 dark, 1 between, 2 bright
        const Texel& p = in[static_cast<std::size_t>(y) * w + x];
        if (p.a <= 0.25f) return -1;
        const float l = Lum(p);
        return l <= lmin + tol ? 0 : (l >= lmax - tol ? 2 : 1);
    };
    double sl[4] = {0, 0, 0, 0}, sh[4] = {0, 0, 0, 0};
    int between = 0, transition = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int c = cls(x, y);
            if (c < 0) continue;
            const Texel& p = in[static_cast<std::size_t>(y) * w + x];
            if (c == 1) {
                ++between;
                bool dark = false, bright = false;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i) {
                        const int xx = x + i, yy = y + j;
                        if ((i == 0 && j == 0) || xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        const int k = cls(xx, yy);
                        dark |= k <= 0; // dark or transparent side
                        bright |= k == 2;
                    }
                if (dark && bright) ++transition;
                continue;
            }
            double* acc = c == 0 ? sl : sh;
            acc[0] += p.r;
            acc[1] += p.g;
            acc[2] += p.b;
            acc[3] += 1.0;
        }
    if (sl[3] < 16 || sh[3] < 16) return false;
    if (between > visible * 2 / 5 || transition < between * 4 / 5) return false;
    for (int c = 0; c < 3; ++c) {
        lo[c] = static_cast<float>(sl[c] / sl[3]);
        hi[c] = static_cast<float>(sh[c] / sh[3]);
    }
    return true;
}

} // namespace

void VectorOutlineKernel(float B, float C) {
    kB = B;
    kC = C;
}

int VectorUpscaleFactor(unsigned w, unsigned h) {
    const unsigned m = std::max(w, h);
    const int f = m > 0 ? static_cast<int>(1024 / m) : 1;
    return std::clamp(f, 1, 8);
}

int DistanceFieldFactor(unsigned w, unsigned h) { return std::max(w, h) <= 512 ? 2 : 1; }

DistanceFieldInfo VectorDistanceField(const Texel* in, int w, int h, int f, std::uint32_t* colour, std::uint32_t* aux,
                                      int outPitch) {
    DistanceFieldInfo info;
    auto at = [&](int x, int y) -> const Texel& {
        return in[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)];
    };
    const std::size_t n = static_cast<std::size_t>(w) * h;
    Coverage alpha{w, h, std::vector<float>(n), {}};
    for (std::size_t i = 0; i < n; ++i) alpha.v[i] = in[i].a;
    alpha.Prepare();

    info.twoTone = TwoTone(in, w, h, info.lo, info.hi);
    Coverage fill;
    if (info.twoTone) {
        // Bright-fill coverage: how much of each texel is the bright colour.
        const float llo = 0.3f * info.lo[0] + 0.59f * info.lo[1] + 0.11f * info.lo[2];
        const float lhi = 0.3f * info.hi[0] + 0.59f * info.hi[1] + 0.11f * info.hi[2];
        fill = {w, h, std::vector<float>(n), {}};
        for (std::size_t i = 0; i < n; ++i)
            fill.v[i] = in[i].a * std::clamp((Lum(in[i]) - llo) / (lhi - llo), 0.0f, 1.0f);
        fill.Prepare();
    }

    std::vector<float> wt(static_cast<std::size_t>(f) * 4), lin(static_cast<std::size_t>(f));
    for (int s = 0; s < f; ++s) {
        const float ph = (s + 0.5f) / f - 0.5f;
        const float fr = ph - std::floor(ph);
        for (int t = 0; t < 4; ++t) wt[s * 4 + t] = Cubic(fr - (t - 1));
        lin[s] = fr;
    }
    for (int y = 0; y < h * f; ++y) {
        const int y0 = static_cast<int>(std::floor((y + 0.5f) / f - 0.5f));
        const float* wy = &wt[(y % f) * 4];
        const float fy = lin[y % f];
        for (int x = 0; x < w * f; ++x) {
            const int x0 = static_cast<int>(std::floor((x + 0.5f) / f - 0.5f));
            const float* wx = &wt[(x % f) * 4];
            const float fx = lin[x % f];
            // Smooth colour, weighted by coverage so edges do not darken.
            float sa = 0, pr = 0, pg = 0, pb = 0, hardLo = 1, hardHi = 0;
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const Texel& p = at(x0 + i - 1, y0 + j - 1);
                    const float k = wx[i] * wy[j];
                    sa += p.a * k;
                    pr += p.r * p.a * k;
                    pg += p.g * p.a * k;
                    pb += p.b * p.a * k;
                    hardLo = std::min(hardLo, p.a);
                    hardHi = std::max(hardHi, p.a);
                }
            const float c[3] = {sa > 1e-4f ? pr / sa : 0.0f, sa > 1e-4f ? pg / sa : 0.0f, sa > 1e-4f ? pb / sa : 0.0f};
            float smoothA = 0.0f;
            const float sdfA = alpha.Ramp(x0, y0, wx, wy, fx, fy, &smoothA);
            const float sdfF = info.twoTone ? fill.Ramp(x0, y0, wx, wy, fx, fy, nullptr) : 0.5f;
            const bool hard = hardLo < 0.12f && hardHi > 0.88f;
            const std::size_t o = static_cast<std::size_t>(y) * outPitch + x;
            colour[o] = (Q(smoothA) << 24) | (Q(c[0]) << 16) | (Q(c[1]) << 8) | Q(c[2]);
            aux[o] = (Q(sdfF) << 24) | (Q(sdfA) << 16) | ((hard ? 255u : 0u) << 8) | Q(hardHi);
        }
    }
    return info;
}

void VectorUpscale(const Texel* in, int w, int h, int f, std::uint32_t* out, int outPitch) {
    // CPU-only form: the distance field cut at this resolution (no shader).
    std::vector<std::uint32_t> aux(static_cast<std::size_t>(w * f) * h * f);
    const DistanceFieldInfo info = VectorDistanceField(in, w, h, f, out, aux.data(), outPitch);
    const float slope = static_cast<float>(f) / kRamp; // ~1 output pixel transition
    for (int y = 0; y < h * f; ++y)
        for (int x = 0; x < w * f; ++x) {
            std::uint32_t& px = out[static_cast<std::size_t>(y) * outPitch + x];
            const std::uint32_t ax = aux[static_cast<std::size_t>(y) * outPitch + x];
            const float sdfA = ((ax >> 16) & 255) / 255.0f, mask = ((ax >> 8) & 255) / 255.0f,
                        opacity = (ax & 255) / 255.0f, sdfF = (ax >> 24) / 255.0f;
            const float cut = std::clamp((sdfA - 0.5f) * slope + 0.5f, 0.0f, 1.0f) * opacity;
            const float a = mask * cut + (1 - mask) * (px >> 24) / 255.0f;
            float rgb[3] = {((px >> 16) & 255) / 255.0f, ((px >> 8) & 255) / 255.0f, (px & 255) / 255.0f};
            if (info.twoTone) {
                const float t = std::clamp((sdfF - 0.5f) * slope + 0.5f, 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) rgb[c] = info.lo[c] + (info.hi[c] - info.lo[c]) * t;
            }
            px = (Q(a) << 24) | (Q(rgb[0]) << 16) | (Q(rgb[1]) << 8) | Q(rgb[2]);
        }
}

} // namespace gmhfr
