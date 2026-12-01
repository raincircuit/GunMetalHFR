#pragma once

#include <cstdint>

namespace gmhfr {

struct Texel {
    float r, g, b, a; // 0..1, straight (not premultiplied) alpha
};

// Vector outlines for the game's bitmap fonts and icons, as distance fields.
//
// The bitmap is treated as samples of a smooth shape (what a tracer such as
// potrace does): a Mitchell cubic turns pixel staircases into straight slopes
// and curves, and the outline is the level where that smooth field crosses
// half the local stroke strength (higher for thin strokes and dots, so they
// keep their width). Each texel stores its distance to that outline, so a
// pixel shader can cut the edge exactly at screen resolution: sharp at any
// size, no pixel steps.
//
// Two outlines are extracted:
//   - coverage (alpha): the outer shape;
//   - for two-tone sheets (e.g. white lettering in a black halo): the bright
//     fill inside it, drawn with the sheet's two colours.
// Soft areas (glows, translucent panels) keep their smooth coverage, and
// shaded/gradient colours are not cut (cutting them makes specks).

struct DistanceFieldInfo {
    bool twoTone = false;
    float lo[3] = {0, 0, 0}, hi[3] = {1, 1, 1}; // two-tone colours (dark, bright)
};

// 2x the source (1x for sheets larger than 512): the field is smooth, so the
// GPU's bilinear interpolation reproduces the curves.
int DistanceFieldFactor(unsigned w, unsigned h);

// Outputs are (w*f) x (h*f) A8R8G8B8 with pitch outPitch (pixels):
//   colour: RGB = smoothed colour, A = smooth (uncut) coverage for soft areas;
//   aux:    R = coverage outline distance (0.5 on the edge, inside > 0.5),
//           G = 1 near hard coverage edges (cut there; soft areas use colour.A),
//           B = the shape's opacity inside the outline,
//           A = bright-fill outline distance (two-tone sheets only).
DistanceFieldInfo VectorDistanceField(const Texel* in, int w, int h, int f, std::uint32_t* colour, std::uint32_t* aux,
                                      int outPitch);

// Smoothing kernel (Mitchell-Netravali B, C); default 0.6, 0.2. Host tool tuning.
void VectorOutlineKernel(float B, float C);

// CPU-only form (outline cut at the output resolution); used by the host tool.
int VectorUpscaleFactor(unsigned w, unsigned h);
void VectorUpscale(const Texel* in, int w, int h, int f, std::uint32_t* out, int outPitch);

} // namespace gmhfr
