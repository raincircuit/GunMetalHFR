#include "hook/hud_textures.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "common/vector_upscale.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gmhfr {
namespace {

// IDirect3DDevice9 vtable slots.
constexpr int kSetTextureSlot = 65;
constexpr int kDrawPrimitiveSlot = 81;
constexpr int kDrawIndexedPrimitiveSlot = 82;
constexpr int kDrawPrimitiveUPSlot = 83;
constexpr int kDrawIndexedPrimitiveUPSlot = 84;

using SetTextureFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
using DrawPrimitiveFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DrawIndexedPrimitiveFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DrawPrimitiveUPFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
using DrawIndexedPrimitiveUPFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT,
                                                             const void*, D3DFORMAT, const void*, UINT);
SetTextureFn g_setTexture = nullptr;
DrawPrimitiveFn g_drawPrimitive = nullptr;
DrawIndexedPrimitiveFn g_drawIndexedPrimitive = nullptr;
DrawPrimitiveUPFn g_drawPrimitiveUP = nullptr;
DrawIndexedPrimitiveUPFn g_drawIndexedPrimitiveUP = nullptr;

bool g_enabled = false;
bool g_inScope = false;
bool g_hooked = false;
bool g_unsupported = false; // device cannot run the shader: originals are used
IDirect3DDevice9* g_device = nullptr;
IDirect3DPixelShader9* g_shader = nullptr;

struct Entry {
    IDirect3DBaseTexture9* original; // referenced while the entry exists
    UINT width, height;
    D3DFORMAT format;
    IDirect3DTexture9* colour; // nullptr: not converted (the original is used)
    IDirect3DTexture9* aux;
    DistanceFieldInfo info;
    // Colour is black wherever alpha is ~0, so additive draws (which ignore
    // alpha) can take the outlined coverage. False for sheets with colour-only
    // art (the spinning reticle ring): their additive draws keep the original.
    bool additiveSafe;
};
std::vector<Entry> g_cache;
const Entry* g_bound = nullptr; // distance-field entry bound on stage 0
bool g_dump = false;            // test runs: write each original texture as GunMetalHFR-test-tex-NN.bmp
int g_dumpIndex = 0;
int g_fallbackLogs = 0;
int g_drawLogs = 0; // first outline draws are logged with their states

using Rgba = Texel; // same layout as the outline builder's input

Rgba Expand565(std::uint16_t c) {
    return {((c >> 11) & 31) / 31.0f, ((c >> 5) & 63) / 63.0f, (c & 31) / 31.0f, 1.0f};
}

// Decodes level 0 into floats; false for formats not handled.
bool Decode(const D3DLOCKED_RECT& rect, UINT w, UINT h, D3DFORMAT fmt, std::vector<Rgba>& out) {
    out.assign(static_cast<std::size_t>(w) * h, Rgba{0, 0, 0, 0});
    const auto* base = static_cast<const std::uint8_t*>(rect.pBits);
    if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A4R4G4B4 || fmt == D3DFMT_A1R5G5B5 ||
        fmt == D3DFMT_X1R5G5B5 || fmt == D3DFMT_R5G6B5) {
        for (UINT y = 0; y < h; ++y) {
            const std::uint8_t* row = base + y * rect.Pitch;
            for (UINT x = 0; x < w; ++x) {
                Rgba& o = out[y * w + x];
                if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8) {
                    o = {row[x * 4 + 2] / 255.0f, row[x * 4 + 1] / 255.0f, row[x * 4] / 255.0f,
                         fmt == D3DFMT_A8R8G8B8 ? row[x * 4 + 3] / 255.0f : 1.0f};
                } else {
                    const std::uint16_t c = reinterpret_cast<const std::uint16_t*>(row)[x];
                    if (fmt == D3DFMT_A4R4G4B4)
                        o = {((c >> 8) & 15) / 15.0f, ((c >> 4) & 15) / 15.0f, (c & 15) / 15.0f, (c >> 12) / 15.0f};
                    else if (fmt == D3DFMT_R5G6B5)
                        o = Expand565(c);
                    else
                        o = {((c >> 10) & 31) / 31.0f, ((c >> 5) & 31) / 31.0f, (c & 31) / 31.0f,
                             fmt == D3DFMT_A1R5G5B5 ? static_cast<float>(c >> 15) : 1.0f};
                }
            }
        }
        return true;
    }
    if (fmt != D3DFMT_DXT1 && fmt != D3DFMT_DXT3 && fmt != D3DFMT_DXT5) return false;
    const int blockBytes = fmt == D3DFMT_DXT1 ? 8 : 16;
    for (UINT by = 0; by < (h + 3) / 4; ++by) {
        const std::uint8_t* row = base + by * rect.Pitch;
        for (UINT bx = 0; bx < (w + 3) / 4; ++bx) {
            const std::uint8_t* blk = row + bx * blockBytes;
            float alpha[16];
            const std::uint8_t* colour = blk;
            if (fmt == D3DFMT_DXT3) {
                for (int i = 0; i < 16; ++i) alpha[i] = ((blk[i / 2] >> ((i & 1) * 4)) & 15) / 15.0f;
                colour = blk + 8;
            } else if (fmt == D3DFMT_DXT5) {
                float a[8];
                a[0] = blk[0] / 255.0f;
                a[1] = blk[1] / 255.0f;
                if (blk[0] > blk[1])
                    for (int i = 2; i < 8; ++i) a[i] = ((8 - i) * a[0] + (i - 1) * a[1]) / 7.0f;
                else {
                    for (int i = 2; i < 6; ++i) a[i] = ((6 - i) * a[0] + (i - 1) * a[1]) / 5.0f;
                    a[6] = 0.0f;
                    a[7] = 1.0f;
                }
                std::uint64_t bits = 0;
                for (int i = 0; i < 6; ++i) bits |= static_cast<std::uint64_t>(blk[2 + i]) << (8 * i);
                for (int i = 0; i < 16; ++i) alpha[i] = a[(bits >> (3 * i)) & 7];
                colour = blk + 8;
            } else {
                for (float& v : alpha) v = 1.0f;
            }
            const std::uint16_t c0 = colour[0] | (colour[1] << 8), c1 = colour[2] | (colour[3] << 8);
            Rgba pal[4] = {Expand565(c0), Expand565(c1), {}, {}};
            const bool fourColour = fmt != D3DFMT_DXT1 || c0 > c1;
            if (fourColour) {
                pal[2] = {(2 * pal[0].r + pal[1].r) / 3, (2 * pal[0].g + pal[1].g) / 3, (2 * pal[0].b + pal[1].b) / 3, 1};
                pal[3] = {(pal[0].r + 2 * pal[1].r) / 3, (pal[0].g + 2 * pal[1].g) / 3, (pal[0].b + 2 * pal[1].b) / 3, 1};
            } else {
                pal[2] = {(pal[0].r + pal[1].r) / 2, (pal[0].g + pal[1].g) / 2, (pal[0].b + pal[1].b) / 2, 1};
                pal[3] = {0, 0, 0, 0}; // DXT1 transparent
            }
            const std::uint32_t idx = colour[4] | (colour[5] << 8) | (colour[6] << 16) | (static_cast<std::uint32_t>(colour[7]) << 24);
            for (int i = 0; i < 16; ++i) {
                const UINT x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x >= w || y >= h) continue;
                Rgba p = pal[(idx >> (2 * i)) & 3];
                p.a = std::min(p.a, alpha[i]);
                out[y * w + x] = p;
            }
        }
    }
    return true;
}

void DumpBmp(const std::vector<Rgba>& px, UINT w, UINT h) {
    char name[64];
    std::snprintf(name, sizeof(name), "GunMetalHFR-test-tex-%02d.bmp", g_dumpIndex++);
    FILE* f = std::fopen(name, "wb");
    if (f == nullptr) return;
    const std::uint32_t size = 54 + w * h * 4;
    std::uint8_t hdr[54] = {'B', 'M'};
    auto put = [&](int at, std::uint32_t v) { std::memcpy(hdr + at, &v, 4); };
    put(2, size);
    put(10, 54);
    put(14, 40);
    put(18, w);
    put(22, static_cast<std::uint32_t>(-static_cast<int>(h)));
    hdr[26] = 1;
    hdr[28] = 32;
    std::fwrite(hdr, 1, 54, f);
    for (const Rgba& p : px) {
        const std::uint8_t b[4] = {static_cast<std::uint8_t>(p.b * 255 + 0.5f), static_cast<std::uint8_t>(p.g * 255 + 0.5f),
                                   static_cast<std::uint8_t>(p.r * 255 + 0.5f), static_cast<std::uint8_t>(p.a * 255 + 0.5f)};
        std::fwrite(b, 1, 4, f);
    }
    std::fclose(f);
}

// Pixel shader (ps_2_x, gradient instructions), hand-assembled:
//   r0 = colour copy (smooth colour, soft coverage)    r1 = aux (outline distances)
//   width = |ddx| + |ddy| of the distances: the edge is cut over one screen pixel.
//   alpha = lerp(soft coverage, cut(outline) * opacity, hard mask)
//   rgb   = two-tone sheets: lerp(c2, c3, cut(fill)); others: the colour copy;
//           premultiplied by alpha when c4.y = 1 (additive text: the original
//           sheets are black where transparent, so colour carries the coverage)
//   then the fixed-function stage 0 modulate is reproduced:
//           * lerp(1, source, c1), source = lerp(diffuse, texture factor c5, c6)
DWORD F(float f) {
    DWORD d;
    std::memcpy(&d, &f, 4);
    return d;
}
const DWORD kShader[] = {
    0xFFFF0201,                                                 // ps_2_x
    0x05000051, 0xA00F0000, F(0.5f), F(1.0f), F(1e-4f), F(0.0f), // def c0, 0.5, 1, 1e-4, 0
    0x0200001F, 0x80000000, 0xB0030000,                         // dcl t0.xy
    0x0200001F, 0x80000000, 0x900F0000,                         // dcl v0
    0x0200001F, 0x90000000, 0xA00F0800,                         // dcl_2d s0
    0x0200001F, 0x90000000, 0xA00F0801,                         // dcl_2d s1
    0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800,             // texld r0, t0, s0
    0x03000042, 0x800F0001, 0xB0E40000, 0xA0E40801,             // texld r1, t0, s1
    0x0200005B, 0x800F0002, 0x80E40001,                         // dsx r2, r1
    0x0200005C, 0x800F0003, 0x80E40001,                         // dsy r3, r1
    0x02000023, 0x800F0002, 0x80E40002,                         // abs r2, r2
    0x02000023, 0x800F0003, 0x80E40003,                         // abs r3, r3
    0x03000002, 0x800F0002, 0x80E40002, 0x80E40003,             // add r2, r2, r3
    0x0300000B, 0x800F0002, 0x80E40002, 0xA0AA0000,             // max r2, r2, c0.z
    0x02000006, 0x80010004, 0x80000002,                         // rcp r4.x, r2.x
    0x02000006, 0x80080004, 0x80FF0002,                         // rcp r4.w, r2.w
    0x03000003, 0x800F0003, 0x80E40001, 0xA0000000,             // sub r3, r1, c0.x
    0x04000004, 0x80110005, 0x80000003, 0x80000004, 0xA0000000, // mad_sat r5.x, r3.x, r4.x, c0.x
    0x04000004, 0x80180005, 0x80FF0003, 0x80FF0004, 0xA0000000, // mad_sat r5.w, r3.w, r4.w, c0.x
    0x03000005, 0x80010005, 0x80000005, 0x80AA0001,             // mul r5.x, r5.x, r1.z
    0x04000012, 0x80080006, 0x80550001, 0x80000005, 0x80FF0000, // lrp r6.w, r1.y, r5.x, r0.w
    0x02000001, 0x800F0007, 0xA0E40003,                         // mov r7, c3
    0x02000001, 0x800F0008, 0xA0E40002,                         // mov r8, c2
    0x04000012, 0x800F0009, 0x80FF0005, 0x80E40007, 0x80E40008, // lrp r9, r5.w, r7, r8
    0x02000001, 0x800F000A, 0xA0E40004,                         // mov r10, c4
    0x04000012, 0x80070006, 0x8000000A, 0x80E40009, 0x80E40000, // lrp r6.xyz, r10.x, r9, r0
    0x03000005, 0x800F0007, 0x80E40006, 0x80FF0006,             // mul r7, r6, r6.w
    0x04000012, 0x80070009, 0x8055000A, 0x80E40007, 0x80E40006, // lrp r9.xyz, r10.y, r7, r6
    0x02000001, 0x80080009, 0x80FF0006,                         // mov r9.w, r6.w
    0x02000001, 0x800F0007, 0xA0E40005,                         // mov r7, c5
    0x02000001, 0x800F0008, 0xA0E40006,                         // mov r8, c6
    0x04000012, 0x800F000A, 0x80E40008, 0x80E40007, 0x90E40000, // lrp r10, r8, r7, v0
    0x02000001, 0x800F000B, 0xA0E40001,                         // mov r11, c1
    0x04000012, 0x800F0004, 0x80E4000B, 0x80E4000A, 0xA0550000, // lrp r4, r11, r10, c0.y
    0x03000005, 0x800F0000, 0x80E40009, 0x80E40004,             // mul r0, r9, r4
    0x02000001, 0x800F0800, 0x80E40000,                         // mov oC0, r0
    0x0000FFFF,                                                 // end
};

void Release(IUnknown* p) {
    if (p != nullptr) p->Release();
}

// Builds the colour copy and the outline texture for one sheet.
bool MakeDistanceField(IDirect3DDevice9* dev, IDirect3DTexture9* src, Entry& e) {
    const int f = DistanceFieldFactor(e.width, e.height);
    D3DLOCKED_RECT rect{};
    if (FAILED(src->LockRect(0, &rect, nullptr, D3DLOCK_READONLY))) return false;
    std::vector<Rgba> in;
    const bool ok = Decode(rect, e.width, e.height, e.format, in);
    src->UnlockRect(0);
    if (!ok) return false;
    if (g_dump) DumpBmp(in, e.width, e.height);
    // The outlines come from the alpha channel. Sheets without an alpha shape
    // (image only in the colour, drawn additively: e.g. the spinning reticle)
    // are kept as they are.
    std::size_t shaped = 0;
    for (const Rgba& p : in) shaped += p.a > 0.25f ? 1 : 0;
    if (shaped * 100 < in.size()) return false;
    std::size_t hidden = 0;
    for (const Rgba& p : in) hidden += p.a < 0.1f && 0.3f * p.r + 0.59f * p.g + 0.11f * p.b > 0.2f ? 1 : 0;
    e.additiveSafe = hidden == 0;
    const UINT W = e.width * f, H = e.height * f;
    std::vector<std::uint32_t> colour(static_cast<std::size_t>(W) * H), aux(colour.size());
    e.info = VectorDistanceField(in.data(), static_cast<int>(e.width), static_cast<int>(e.height), f, colour.data(),
                                 aux.data(), static_cast<int>(W));
    IDirect3DTexture9* tex[2] = {nullptr, nullptr};
    const std::vector<std::uint32_t>* data[2] = {&colour, &aux};
    for (int i = 0; i < 2; ++i) {
        D3DLOCKED_RECT out{};
        if (FAILED(dev->CreateTexture(W, H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex[i], nullptr)) ||
            FAILED(tex[i]->LockRect(0, &out, nullptr, 0))) {
            Release(tex[0]);
            Release(tex[1]);
            return false;
        }
        for (UINT y = 0; y < H; ++y)
            std::memcpy(static_cast<std::uint8_t*>(out.pBits) + y * out.Pitch, data[i]->data() + static_cast<std::size_t>(y) * W,
                        W * 4);
        tex[i]->UnlockRect(0);
    }
    e.colour = tex[0];
    e.aux = tex[1];
    return true;
}

const Entry* Lookup(IDirect3DDevice9* dev, IDirect3DBaseTexture9* tex) {
    if (tex == nullptr || tex->GetType() != D3DRTYPE_TEXTURE) return nullptr;
    auto* t = static_cast<IDirect3DTexture9*>(tex);
    D3DSURFACE_DESC desc{};
    if (FAILED(t->GetLevelDesc(0, &desc))) return nullptr;
    for (const Entry& e : g_cache)
        if (e.original == tex && e.width == desc.Width && e.height == desc.Height && e.format == desc.Format)
            return e.colour != nullptr ? &e : nullptr;
    // Free entries of textures the game has released (only our reference is left).
    for (std::size_t i = 0; i < g_cache.size();) {
        Entry& e = g_cache[i];
        e.original->AddRef();
        if (e.original->Release() == 1) {
            Release(e.colour);
            Release(e.aux);
            e.original->Release();
            g_cache[i] = g_cache.back();
            g_cache.pop_back();
        } else {
            ++i;
        }
    }
    if (g_cache.size() >= 64) return nullptr;
    Entry e{tex, desc.Width, desc.Height, desc.Format, nullptr, nullptr, {}, false};
    const bool ok = MakeDistanceField(dev, t, e);
    Log("hudtex: %ux%u format %d -> %s", desc.Width, desc.Height, static_cast<int>(desc.Format),
        ok ? (e.info.twoTone ? "vector outlines (two-tone)" : "vector outlines") : "kept (no alpha shape or unsupported format)");
    tex->AddRef(); // keeps the address from being reused while the entry exists
    g_cache.push_back(e);
    return ok ? &g_cache.back() : nullptr;
}

HRESULT STDMETHODCALLTYPE HookSetTexture(IDirect3DDevice9* dev, DWORD stage, IDirect3DBaseTexture9* tex) {
    if (stage != 0) return g_setTexture(dev, stage, tex);
    g_bound = nullptr;
    if (g_inScope && !g_unsupported && dev == g_device) {
        const Entry* e = Lookup(dev, tex);
        if (e != nullptr) {
            g_bound = e;
            return g_setTexture(dev, 0, e->colour);
        }
    }
    return g_setTexture(dev, 0, tex);
}

// The shader reproduces stage 0 = texture, optionally modulated by the vertex
// colour or the texture factor, with stage 1 disabled; anything else draws
// with the original texture.
bool StagesSupported(IDirect3DDevice9* dev, float& colourMod, float& alphaMod, bool& useFactor) {
    DWORD v[8] = {};
    const D3DTEXTURESTAGESTATETYPE s[] = {D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
                                         D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX,
                                         D3DTSS_TEXTURETRANSFORMFLAGS};
    for (int i = 0; i < 8; ++i)
        if (FAILED(dev->GetTextureStageState(0, s[i], &v[i]))) return false;
    DWORD stage1 = 0;
    if (FAILED(dev->GetTextureStageState(1, D3DTSS_COLOROP, &stage1)) || stage1 != D3DTOP_DISABLE) return false;
    // Texture transforms (the spinning reticle rotates its UVs this way) are not
    // applied to the shader's coordinates for pretransformed sprites: keep the
    // original texture for those draws.
    if (v[6] != 0 || v[7] != D3DTTFF_DISABLE) return false;
    int source[2] = {-1, -1}; // per colour/alpha: 0 = vertex colour, 1 = texture factor
    auto mode = [](DWORD op, DWORD a1, DWORD a2, float& mod, int& src) {
        auto other = [](DWORD a) { return a == D3DTA_DIFFUSE || a == D3DTA_CURRENT ? 0 : (a == D3DTA_TFACTOR ? 1 : -1); };
        if (op == D3DTOP_MODULATE) {
            src = a1 == D3DTA_TEXTURE ? other(a2) : (a2 == D3DTA_TEXTURE ? other(a1) : -1);
            mod = 1.0f;
            return src >= 0;
        }
        if ((op == D3DTOP_SELECTARG1 && a1 == D3DTA_TEXTURE) || (op == D3DTOP_SELECTARG2 && a2 == D3DTA_TEXTURE)) {
            mod = 0.0f;
            return true;
        }
        return false;
    };
    if (!mode(v[0], v[1], v[2], colourMod, source[0]) || !mode(v[3], v[4], v[5], alphaMod, source[1])) return false;
    if (source[0] >= 0 && source[1] >= 0 && source[0] != source[1]) return false; // one source for both
    useFactor = source[0] == 1 || source[1] == 1;
    return true;
}

template <class Draw>
HRESULT DrawWithOutlines(IDirect3DDevice9* dev, Draw draw) {
    if (g_bound == nullptr || dev != g_device) return draw();
    const Entry& e = *g_bound;
    float cm = 1.0f, am = 1.0f;
    bool useFactor = false;
    DWORD blendOn = FALSE, srcBlend = D3DBLEND_SRCALPHA;
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blendOn);
    dev->GetRenderState(D3DRS_SRCBLEND, &srcBlend);
    const bool premultiply = blendOn && srcBlend != D3DBLEND_SRCALPHA;
    if (premultiply && !e.additiveSafe) { // colour-only art: alpha must not touch it
        g_setTexture(dev, 0, e.original);
        const HRESULT r = draw();
        g_setTexture(dev, 0, e.colour);
        return r;
    }
    if (!StagesSupported(dev, cm, am, useFactor)) {
        if (g_fallbackLogs < 8) {
            ++g_fallbackLogs;
            DWORD v[9] = {};
            const D3DTEXTURESTAGESTATETYPE t[] = {D3DTSS_COLOROP,       D3DTSS_COLORARG1, D3DTSS_COLORARG2,
                                                 D3DTSS_ALPHAOP,       D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2,
                                                 D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};
            for (int i = 0; i < 8; ++i) dev->GetTextureStageState(0, t[i], &v[i]);
            dev->GetTextureStageState(1, D3DTSS_COLOROP, &v[8]);
            Log("hudtex: stage setup not reproduced (original texture used): colour op %lu (%lu,%lu) alpha op %lu "
                "(%lu,%lu) tci %lu ttf %lu stage1 %lu",
                v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
        }
        g_setTexture(dev, 0, e.original);
        const HRESULT r = draw();
        g_setTexture(dev, 0, e.colour);
        return r;
    }
    IDirect3DPixelShader9* prevShader = nullptr;
    IDirect3DBaseTexture9* prevTex1 = nullptr;
    dev->GetPixelShader(&prevShader);
    dev->GetTexture(1, &prevTex1);
    const D3DSAMPLERSTATETYPE st[] = {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU,
                                      D3DSAMP_ADDRESSV};
    DWORD prev0[5] = {}, prev1[5] = {};
    for (int i = 0; i < 5; ++i) {
        dev->GetSamplerState(0, st[i], &prev0[i]);
        dev->GetSamplerState(1, st[i], &prev1[i]);
    }
    const DWORD filter[3] = {D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_NONE};
    for (int i = 0; i < 3; ++i) {
        dev->SetSamplerState(0, st[i], filter[i]);
        dev->SetSamplerState(1, st[i], filter[i]);
    }
    dev->SetSamplerState(1, D3DSAMP_ADDRESSU, prev0[3]);
    dev->SetSamplerState(1, D3DSAMP_ADDRESSV, prev0[4]);
    g_setTexture(dev, 1, e.aux);
    DWORD factor = 0xffffffff;
    dev->GetRenderState(D3DRS_TEXTUREFACTOR, &factor);
    const float sel = useFactor ? 1.0f : 0.0f;
    const float c[24] = {cm, cm, cm, am,
                         e.info.lo[0], e.info.lo[1], e.info.lo[2], 1.0f,
                         e.info.hi[0], e.info.hi[1], e.info.hi[2], 1.0f,
                         e.info.twoTone ? 1.0f : 0.0f, premultiply ? 1.0f : 0.0f, 0.0f, 0.0f,
                         ((factor >> 16) & 255) / 255.0f, ((factor >> 8) & 255) / 255.0f, (factor & 255) / 255.0f,
                         (factor >> 24) / 255.0f,
                         sel, sel, sel, sel};
    dev->SetPixelShaderConstantF(1, c, 6);
    dev->SetPixelShader(g_shader);
    // Alpha test would turn the anti-aliased edge back into pixel steps: with
    // blending on, only fully transparent pixels are discarded during this draw.
    DWORD alphaTest = FALSE, blend = FALSE, alphaRef = 0;
    dev->GetRenderState(D3DRS_ALPHATESTENABLE, &alphaTest);
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
    dev->GetRenderState(D3DRS_ALPHAREF, &alphaRef);
    const bool lowerRef = alphaTest && blend && alphaRef > 1;
    if (lowerRef) dev->SetRenderState(D3DRS_ALPHAREF, 1);
    if (g_drawLogs < 3) {
        ++g_drawLogs;
        DWORD func = 0, src = 0, dst = 0;
        dev->GetRenderState(D3DRS_ALPHAFUNC, &func);
        dev->GetRenderState(D3DRS_SRCBLEND, &src);
        dev->GetRenderState(D3DRS_DESTBLEND, &dst);
        Log("hudtex: outline draw (%s): colour x%.0f alpha x%.0f, alpha test %lu (func %lu ref %lu), blend %lu (%lu,%lu)%s",
            useFactor ? "texture factor" : "vertex colour", cm, am, alphaTest, func, alphaRef, blend, src, dst, e.info.twoTone ? ", two-tone" : "");
    }
    const HRESULT r = draw();
    if (lowerRef) dev->SetRenderState(D3DRS_ALPHAREF, alphaRef);
    dev->SetPixelShader(prevShader);
    g_setTexture(dev, 1, prevTex1);
    for (int i = 0; i < 5; ++i) {
        dev->SetSamplerState(0, st[i], prev0[i]);
        dev->SetSamplerState(1, st[i], prev1[i]);
    }
    Release(prevShader);
    Release(prevTex1);
    return r;
}

HRESULT STDMETHODCALLTYPE HookDrawPrimitive(IDirect3DDevice9* dev, D3DPRIMITIVETYPE t, UINT start, UINT count) {
    return DrawWithOutlines(dev, [&] { return g_drawPrimitive(dev, t, start, count); });
}
HRESULT STDMETHODCALLTYPE HookDrawIndexedPrimitive(IDirect3DDevice9* dev, D3DPRIMITIVETYPE t, INT base, UINT minIndex,
                                                   UINT verts, UINT start, UINT count) {
    return DrawWithOutlines(dev, [&] { return g_drawIndexedPrimitive(dev, t, base, minIndex, verts, start, count); });
}
HRESULT STDMETHODCALLTYPE HookDrawPrimitiveUP(IDirect3DDevice9* dev, D3DPRIMITIVETYPE t, UINT count, const void* data,
                                              UINT stride) {
    return DrawWithOutlines(dev, [&] { return g_drawPrimitiveUP(dev, t, count, data, stride); });
}
HRESULT STDMETHODCALLTYPE HookDrawIndexedPrimitiveUP(IDirect3DDevice9* dev, D3DPRIMITIVETYPE t, UINT minIndex,
                                                     UINT verts, UINT count, const void* indices, D3DFORMAT fmt,
                                                     const void* data, UINT stride) {
    return DrawWithOutlines(
        dev, [&] { return g_drawIndexedPrimitiveUP(dev, t, minIndex, verts, count, indices, fmt, data, stride); });
}

template <class Fn>
bool HookSlot(void** vtbl, int slot, void* hook, Fn& original) {
    DWORD old = 0;
    if (!VirtualProtect(&vtbl[slot], sizeof(void*), PAGE_READWRITE, &old)) return false;
    original = reinterpret_cast<Fn>(vtbl[slot]);
    vtbl[slot] = hook;
    VirtualProtect(&vtbl[slot], sizeof(void*), old, &old);
    return true;
}

// (Re)creates the shader for the game's current device.
void UseDevice(IDirect3DDevice9* dev) {
    if (dev == g_device) return;
    // A new device (the old one is gone): its objects cannot be released safely.
    g_cache.clear();
    g_bound = nullptr;
    g_shader = nullptr;
    g_device = dev;
    D3DCAPS9 caps{};
    g_unsupported = FAILED(dev->GetDeviceCaps(&caps)) || caps.PixelShaderVersion < D3DPS_VERSION(2, 0) ||
                    (caps.PS20Caps.Caps & D3DPS20CAPS_GRADIENTINSTRUCTIONS) == 0 ||
                    FAILED(dev->CreatePixelShader(kShader, &g_shader));
    Log("hudtex: %s", g_unsupported ? "device cannot run the outline shader, original textures kept"
                                    : "vector outline shader ready");
}

void HookDevice() {
    auto* dev = *reinterpret_cast<IDirect3DDevice9**>(static_cast<std::uintptr_t>(addr::kD3DDevice));
    if (dev == nullptr) return;
    if (!g_hooked) {
        void** vtbl = *reinterpret_cast<void***>(dev);
        g_hooked = HookSlot(vtbl, kSetTextureSlot, reinterpret_cast<void*>(&HookSetTexture), g_setTexture) &&
                   HookSlot(vtbl, kDrawPrimitiveSlot, reinterpret_cast<void*>(&HookDrawPrimitive), g_drawPrimitive) &&
                   HookSlot(vtbl, kDrawIndexedPrimitiveSlot, reinterpret_cast<void*>(&HookDrawIndexedPrimitive),
                            g_drawIndexedPrimitive) &&
                   HookSlot(vtbl, kDrawPrimitiveUPSlot, reinterpret_cast<void*>(&HookDrawPrimitiveUP), g_drawPrimitiveUP) &&
                   HookSlot(vtbl, kDrawIndexedPrimitiveUPSlot, reinterpret_cast<void*>(&HookDrawIndexedPrimitiveUP),
                            g_drawIndexedPrimitiveUP);
        if (!g_hooked) {
            Log("hudtex: could not hook the device, vector outlines off");
            g_enabled = false;
            return;
        }
    }
    UseDevice(dev);
}

} // namespace

void InitHudTextures(const Config& config) {
    g_enabled = config.hudSharpText;
    g_dump = config.testScreenshotMs > 0;
}

void HudTexturesScope(bool on) {
    if (!g_enabled) return;
    if (on) HookDevice();
    g_inScope = on && g_hooked;
}

} // namespace gmhfr
