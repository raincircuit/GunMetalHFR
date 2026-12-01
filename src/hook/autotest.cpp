#include "hook/autotest.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/guard.h"
#include "hook/patch.h"
#include "hook/trace.h"
#include "hook/timeline.h"
#include "hook/hud_scale.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" void GmHfr_SkipDraw8();

namespace gmhfr {
namespace {

Config g_config;
std::string g_dir;
bool g_enabled = false;
int g_frontEndFrames = 0;
bool g_started = false;
double g_gameplayMs = 0.0;
bool g_finished = false;
bool g_traceStarted = false;

// Input script state.
LARGE_INTEGER g_freq{};
std::size_t g_keyIndex = 0;
LONGLONG g_keyStart = 0;
const Config::TestKey* g_active = nullptr;

// Screenshots.
LONGLONG g_lastShot = 0;
int g_shots = 0;

using GetKeyboardStateFn = bool(__cdecl*)(std::uint8_t* keys);
GetKeyboardStateFn g_getKeyboardState = nullptr; // trampoline
using IsKeyDownFn = bool(__cdecl*)(int key, int poll);
IsKeyDownFn g_isKeyDown = nullptr; // trampoline
using MousePollFn = std::uint8_t(__cdecl*)();
const MousePollFn kMousePollFn = reinterpret_cast<MousePollFn>(addr::kDinputPoll);
using RendererProjectionFn = void(__attribute__((thiscall))*)(void* r, float zn, float zf, float h, float v, int force);
RendererProjectionFn g_rendererProjection = nullptr;
int g_projLogged = 0;
bool g_hudLogged = false;
using FrontEndFrameFn = int(__attribute__((thiscall))*)(void* fe, void* menu, int flag);
const FrontEndFrameFn kFrontEndFrameFn = reinterpret_cast<FrontEndFrameFn>(addr::kFrontEndFrame);

// ---- [test] draw_log: every Direct3D draw call while a trace runs ----------------------
// Logs the game code that issued the draw, the stage-0 texture, the world translation and
// the first vertex (vertices passed directly). Finds draws placed at the tick position while
// the interpolated objects around them move. Patches the device vtable (outside the game
// image) and only in test builds.
using DrawPrimitiveFn = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
using DrawIndexedPrimitiveFn = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DrawPrimitiveUPFn = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
using DrawIndexedPrimitiveUPFn = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*,
                                                  D3DFORMAT, const void*, UINT);
DrawPrimitiveFn g_drawPrimitive = nullptr;
DrawIndexedPrimitiveFn g_drawIndexedPrimitive = nullptr;
DrawPrimitiveUPFn g_drawPrimitiveUP = nullptr;
DrawIndexedPrimitiveUPFn g_drawIndexedPrimitiveUP = nullptr;
bool g_drawLogInstalled = false;

// Records are kept in memory during the trace and written once it ends (logging every draw
// directly slowed the game to ~25 fps and hid the effect being measured).
struct DrawRecord {
    std::uint32_t frame;
    const char* kind;
    void* caller;
    void* texture;
    void* caller2; // next game return address up the stack (the caller of a draw wrapper)
    UINT count;
    float w[3], v[3];
};
std::vector<DrawRecord> g_drawRecords;

// First return address on the stack that points into the game's code right after a call
// (draws reach the device through other layers, e.g. overlays, so the direct caller is not
// the game).
void* GameCaller(const void* frame, int skip = 0) {
    const auto* sp = static_cast<const std::uint32_t*>(frame);
    for (int i = 0; i < 512; ++i) {
        if (!Readable(sp + i, 4)) break;
        const std::uint32_t r = sp[i];
        if (r < 0x00401006 || r >= 0x005e5a55) continue;
        const auto* b = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(r));
        if (b[-5] == 0xe8 || (b[-6] == 0xff && (b[-5] & 0x38) == 0x10) || (b[-3] == 0xff && (b[-2] & 0x38) == 0x10) ||
            (b[-2] == 0xff && (b[-1] & 0x38) == 0x10)) {
            if (skip-- > 0) continue;
            return reinterpret_cast<void*>(static_cast<std::uintptr_t>(r));
        }
    }
    return nullptr;
}

// First vertex of a draw from stream 0 (read-only lock of that one vertex). For small
// world-space draws only (identity world matrix), whose position is otherwise unknown.
bool StreamVertex(IDirect3DDevice9* d, UINT firstVertex, float out[3]) {
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT offset = 0, stride = 0;
    if (FAILED(d->GetStreamSource(0, &vb, &offset, &stride)) || vb == nullptr) return false;
    bool ok = false;
    void* p = nullptr;
    if (stride >= 12 && SUCCEEDED(vb->Lock(offset + firstVertex * stride, 12, &p, D3DLOCK_READONLY)) && p != nullptr) {
        std::memcpy(out, p, 12);
        vb->Unlock();
        ok = true;
    }
    vb->Release();
    return ok;
}

thread_local INT g_drawFirstVertex = -1; // set by the DP/DIP hooks for the current draw

void LogDraw(const char* kind, void* caller, IDirect3DDevice9* d, UINT count, const void* vertices, UINT stride) {
    if (!g_trace.active) return;
    if (void* game = GameCaller(__builtin_frame_address(0))) caller = game;
    void* caller2 = GameCaller(__builtin_frame_address(0), 1);
    if (g_drawRecords.capacity() == 0) g_drawRecords.reserve(1 << 20);
    if (g_drawRecords.size() >= (1u << 20)) return;
    DrawRecord r{};
    r.frame = g_timeline.frameSerial;
    r.kind = kind;
    r.caller = caller;
    r.caller2 = caller2;
    r.count = count;
    D3DMATRIX w{};
    d->GetTransform(D3DTS_WORLD, &w);
    r.w[0] = w._41;
    r.w[1] = w._42;
    r.w[2] = w._43;
    IDirect3DBaseTexture9* tex = nullptr;
    d->GetTexture(0, &tex);
    if (tex != nullptr) tex->Release();
    r.texture = tex;
    if (vertices != nullptr && stride >= 12) std::memcpy(r.v, vertices, sizeof(r.v));
    // Only draws near the camera (game camera position at 0x72f1e0): the jet and its flame.
    // Identity world matrix and no vertex data (indexed draw of world-space geometry): the
    // position is unknown, keep it.
    const bool unknown = r.w[0] == 0.0f && r.w[1] == 0.0f && r.w[2] == 0.0f && r.v[0] == 0.0f && r.v[1] == 0.0f &&
                         r.v[2] == 0.0f;
    if (unknown && count > 64) return; // large world-space geometry (terrain, level): not a flame
    // Small draws: read the first vertex. Its drawn position is vertex + world translation
    // (world-space geometry drawn with an offset world matrix, e.g. moved trails).
    if ((unknown || count <= 64) && g_drawFirstVertex >= 0 && StreamVertex(d, static_cast<UINT>(g_drawFirstVertex), r.v)) {
        const auto* cam = reinterpret_cast<const float*>(static_cast<std::uintptr_t>(0x0072f1e0));
        const float px = r.v[0] + r.w[0], py = r.v[1] + r.w[1], pz = r.v[2] + r.w[2];
        const float dx = px - cam[0], dy = py - cam[1], dz = pz - cam[2];
        if (dx * dx + dy * dy + dz * dz <= 600.0f * 600.0f) {
            r.kind = kind[1] == 'I' ? "DIPV" : "DPV"; // position read from the vertex buffer
            g_drawRecords.push_back(r);
            return;
        }
        if (unknown) return;
        r.v[0] = r.v[1] = r.v[2] = 0.0f; // object-space vertex: use the world translation below
    }
    if (!unknown) {
        const float* p = (r.w[0] != 0.0f || r.w[1] != 0.0f || r.w[2] != 0.0f) ? r.w : r.v;
        const auto* cam = reinterpret_cast<const float*>(static_cast<std::uintptr_t>(0x0072f1e0));
        const float dx = p[0] - cam[0], dy = p[1] - cam[1], dz = p[2] - cam[2];
        if (dx * dx + dy * dy + dz * dz > 600.0f * 600.0f) return;
    }
    g_drawRecords.push_back(r);
}

// Written to GunMetalHFR-draws.txt (appended), at most 3000 records per presented frame:
// writing all of them at once stalled a frame long enough for the trace to restart.
std::size_t g_flushPos = 0;
void FlushDrawLog() {
    if (g_trace.active || g_drawRecords.empty()) return;
    const std::string path = g_dir + "GunMetalHFR-draws.txt";
    if (FILE* f = std::fopen(path.c_str(), "a")) {
        static char buffer[1 << 16];
        std::setvbuf(f, buffer, _IOFBF, sizeof(buffer));
        const std::size_t end = std::min(g_drawRecords.size(), g_flushPos + 3000);
        for (; g_flushPos < end; ++g_flushPos) {
            const DrawRecord& r = g_drawRecords[g_flushPos];
            std::fprintf(f, "DC frame=%u %s ret=%p tex=%p n=%u w=(%.1f %.1f %.1f) v=(%.1f %.1f %.1f) ret2=%p\n", r.frame,
                         r.kind, r.caller, r.texture, r.count, r.w[0], r.w[1], r.w[2], r.v[0], r.v[1], r.v[2], r.caller2);
        }
        std::fclose(f);
    }
    if (g_flushPos < g_drawRecords.size()) return;
    Log("test: draw log: %u draws written to GunMetalHFR-draws.txt", static_cast<unsigned>(g_drawRecords.size()));
    g_drawRecords.clear();
    g_flushPos = 0;
}

HRESULT WINAPI DrawPrimitiveHook(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT count) {
    g_drawFirstVertex = static_cast<INT>(start);
    LogDraw("DP", __builtin_return_address(0), d, count, nullptr, 0);
    g_drawFirstVertex = -1;
    return g_drawPrimitive(d, t, start, count);
}
HRESULT WINAPI DrawIndexedPrimitiveHook(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT base, UINT minIndex, UINT num,
                                        UINT start, UINT count) {
    g_drawFirstVertex = base + static_cast<INT>(minIndex);
    LogDraw("DIP", __builtin_return_address(0), d, count, nullptr, 0);
    g_drawFirstVertex = -1;
    return g_drawIndexedPrimitive(d, t, base, minIndex, num, start, count);
}
HRESULT WINAPI DrawPrimitiveUPHook(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT count, const void* data, UINT stride) {
    LogDraw("DPUP", __builtin_return_address(0), d, count, data, stride);
    return g_drawPrimitiveUP(d, t, count, data, stride);
}
HRESULT WINAPI DrawIndexedPrimitiveUPHook(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT minIndex, UINT num, UINT count,
                                          const void* indices, D3DFORMAT fmt, const void* data, UINT stride) {
    LogDraw("DIPUP", __builtin_return_address(0), d, count, data, stride);
    return g_drawIndexedPrimitiveUP(d, t, minIndex, num, count, indices, fmt, data, stride);
}

void InstallDrawLog() {
    if (g_drawLogInstalled) return;
    auto* device = *reinterpret_cast<IDirect3DDevice9**>(static_cast<std::uintptr_t>(addr::kD3DDevice));
    if (device == nullptr) return;
    void** vtbl = *reinterpret_cast<void***>(device);
    constexpr int kFirst = 81; // DrawPrimitive, DrawIndexedPrimitive, DrawPrimitiveUP, DrawIndexedPrimitiveUP
    DWORD old = 0;
    if (!VirtualProtect(vtbl + kFirst, 4 * sizeof(void*), PAGE_READWRITE, &old)) {
        Log("test: draw log: cannot unprotect the device vtable");
        g_drawLogInstalled = true;
        return;
    }
    g_drawPrimitive = reinterpret_cast<DrawPrimitiveFn>(vtbl[81]);
    g_drawIndexedPrimitive = reinterpret_cast<DrawIndexedPrimitiveFn>(vtbl[82]);
    g_drawPrimitiveUP = reinterpret_cast<DrawPrimitiveUPFn>(vtbl[83]);
    g_drawIndexedPrimitiveUP = reinterpret_cast<DrawIndexedPrimitiveUPFn>(vtbl[84]);
    vtbl[81] = reinterpret_cast<void*>(&DrawPrimitiveHook);
    vtbl[82] = reinterpret_cast<void*>(&DrawIndexedPrimitiveHook);
    vtbl[83] = reinterpret_cast<void*>(&DrawPrimitiveUPHook);
    vtbl[84] = reinterpret_cast<void*>(&DrawIndexedPrimitiveUPHook);
    VirtualProtect(vtbl + kFirst, 4 * sizeof(void*), old, &old);
    g_drawLogInstalled = true;
    Log("test: draw log installed on device %p", static_cast<void*>(device));
}

// The startup movies read keys from window messages, not DirectInput: key steps are also
// posted to the game window (down when the step starts, up when it ends).
BOOL CALLBACK FindGameWindow(HWND h, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h)) {
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
    }
    return TRUE;
}

void PostScriptKey(int code, bool down) {
    if (code <= 0 || code >= 0x100) return;
    HWND window = nullptr;
    EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&window));
    if (window == nullptr) return;
    UINT vk = MapVirtualKeyA(static_cast<UINT>(code & 0x7f), MAPVK_VSC_TO_VK);
    switch (code) { // extended keys (DirectInput codes 0xc8.. map to the numpad otherwise)
    case 0xc8: vk = VK_UP; break;
    case 0xd0: vk = VK_DOWN; break;
    case 0xcb: vk = VK_LEFT; break;
    case 0xcd: vk = VK_RIGHT; break;
    default: break;
    }
    LPARAM lp = 1 | (static_cast<LPARAM>(code & 0x7f) << 16) | ((code & 0x80) ? (1 << 24) : 0);
    if (!down) lp |= static_cast<LPARAM>(0xc0000000u);
    PostMessageA(window, down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
}

// Input script: steps are (wait ms after the previous step ended, key or mouse
// input, hold ms). Returns the step held right now, or nullptr.
const Config::TestKey* ScriptStep() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_keyStart == 0) g_keyStart = now.QuadPart;
    const double ms = (now.QuadPart - g_keyStart) * 1000.0 / g_freq.QuadPart;
    if (g_active != nullptr) {
        if (ms < g_active->holdMs) return g_active;
        PostScriptKey(g_active->code, false);
        g_active = nullptr;
        g_keyStart = now.QuadPart;
        return nullptr;
    }
    if (g_keyIndex < g_config.testKeys.size() && ms >= g_config.testKeys[g_keyIndex].waitMs) {
        if (g_config.testKeys[g_keyIndex].code == Config::kTestWaitGameplay) {
            // No input: hold the script until the game is in gameplay (main loop state 0xe).
            if (*reinterpret_cast<int*>(static_cast<std::uintptr_t>(addr::kMainLoopState)) != 0xe) return nullptr;
            Log("test: gameplay reached (script step %u)", static_cast<unsigned>(g_keyIndex));
            ++g_keyIndex;
            g_keyStart = now.QuadPart;
            return nullptr;
        }
        g_active = &g_config.testKeys[g_keyIndex];
        g_keyStart = now.QuadPart;
        Log("test: input 0x%03x dx=%d dy=%d for %d ms (script step %u)", g_active->code, g_active->dx, g_active->dy,
            g_active->holdMs, static_cast<unsigned>(g_keyIndex));
        PostScriptKey(g_active->code, true);
        ++g_keyIndex;
        return g_active;
    }
    return nullptr;
}

// Keyboard code of the step held now (0 when none or a mouse step).
int ScriptKey() {
    const Config::TestKey* k = ScriptStep();
    return k != nullptr && k->code > 0 && k->code < 0x100 ? k->code : 0;
}

bool WriteBmp(const char* path, const std::uint8_t* bgr, int w, int h) {
    const int stride = (w * 3 + 3) & ~3;
    const std::uint32_t size = 54 + stride * h;
    std::vector<std::uint8_t> file(size, 0);
    auto put32 = [&](int at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) file[at + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xff);
    };
    file[0] = 'B';
    file[1] = 'M';
    put32(2, size);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w));
    put32(22, static_cast<std::uint32_t>(h));
    file[26] = 1;
    file[28] = 24;
    for (int y = 0; y < h; ++y) std::memcpy(&file[54 + (h - 1 - y) * stride], bgr + y * w * 3, w * 3);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    WriteFile(f, file.data(), size, &written, nullptr);
    CloseHandle(f);
    return written == size;
}

// Copies the back buffer (resolving multisampling) through a system-memory surface.
bool Screenshot(const char* path) {
    auto* device = *reinterpret_cast<IDirect3DDevice9**>(static_cast<std::uintptr_t>(addr::kD3DDevice));
    if (device == nullptr) return false;
    IDirect3DSurface9* back = nullptr;
    const HRESULT bhr = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    if (FAILED(bhr) || back == nullptr) {
        Log("test: GetBackBuffer failed hr=%08lx", static_cast<unsigned long>(bhr));
        return false;
    }
    D3DSURFACE_DESC desc{};
    back->GetDesc(&desc);
    IDirect3DSurface9* source = back;
    IDirect3DSurface9* resolved = nullptr;
    HRESULT hr = S_OK;
    if (desc.MultiSampleType != D3DMULTISAMPLE_NONE) {
        hr = device->CreateRenderTarget(desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &resolved,
                                        nullptr);
        if (SUCCEEDED(hr)) hr = device->StretchRect(back, nullptr, resolved, nullptr, D3DTEXF_NONE);
        if (SUCCEEDED(hr)) source = resolved;
    }
    IDirect3DSurface9* copy = nullptr;
    bool ok = false;
    if (SUCCEEDED(hr))
        hr = device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr);
    if (SUCCEEDED(hr)) hr = device->GetRenderTargetData(source, copy);
    if (FAILED(hr))
        Log("test: screenshot failed hr=%08lx (%ux%u fmt=%d ms=%d)", static_cast<unsigned long>(hr), desc.Width,
            desc.Height, static_cast<int>(desc.Format), static_cast<int>(desc.MultiSampleType));
    D3DLOCKED_RECT rect{};
    if (SUCCEEDED(hr) && SUCCEEDED(copy->LockRect(&rect, nullptr, D3DLOCK_READONLY))) {
        const int w = static_cast<int>(desc.Width), h = static_cast<int>(desc.Height);
        std::vector<std::uint8_t> bgr(static_cast<std::size_t>(w) * h * 3);
        for (int y = 0; y < h; ++y) {
            const auto* row = static_cast<const std::uint8_t*>(rect.pBits) + y * rect.Pitch;
            for (int x = 0; x < w; ++x) {
                std::uint8_t* o = &bgr[(static_cast<std::size_t>(y) * w + x) * 3];
                if (desc.Format == D3DFMT_R5G6B5) {
                    const std::uint16_t p = reinterpret_cast<const std::uint16_t*>(row)[x];
                    o[0] = static_cast<std::uint8_t>((p & 0x1f) << 3);
                    o[1] = static_cast<std::uint8_t>(((p >> 5) & 0x3f) << 2);
                    o[2] = static_cast<std::uint8_t>(((p >> 11) & 0x1f) << 3);
                } else if (desc.Format == D3DFMT_X1R5G5B5 || desc.Format == D3DFMT_A1R5G5B5) {
                    const std::uint16_t p = reinterpret_cast<const std::uint16_t*>(row)[x];
                    o[0] = static_cast<std::uint8_t>((p & 0x1f) << 3);
                    o[1] = static_cast<std::uint8_t>(((p >> 5) & 0x1f) << 3);
                    o[2] = static_cast<std::uint8_t>(((p >> 10) & 0x1f) << 3);
                } else { // X8R8G8B8 / A8R8G8B8
                    o[0] = row[x * 4];
                    o[1] = row[x * 4 + 1];
                    o[2] = row[x * 4 + 2];
                }
            }
        }
        copy->UnlockRect();
        ok = WriteBmp(path, bgr.data(), w, h);
    }
    if (copy) copy->Release();
    if (resolved) resolved->Release();
    back->Release();
    return ok;
}

} // namespace
} // namespace gmhfr

using namespace gmhfr;

// Main-loop state 10. Result 2 = start the game with the front end's current
// selection (the state machine then reloads that configuration and loads).
// Only usable when that configuration is complete; the input script is the
// reliable way into a mission.
extern "C" int __attribute__((thiscall)) GmHfr_FrontEndFrame(void* fe, void* menu, int flag) {
    const int result = kFrontEndFrameFn(fe, menu, flag);
    if (!g_enabled || g_started) return result;
    if (result != 0 && result != 1) return result; // 0/1: menu still running
    if (++g_frontEndFrames < g_config.testStartAfterFrames) return result;
    g_started = true;
    Log("test: starting the game from the front end after %d frames", g_frontEndFrames);
    return 2;
}

// Front end and briefing: Input_GetKeyboardState(buffer).
extern "C" bool __cdecl GmHfr_GetKeyboardState(std::uint8_t* keys) {
    const bool ok = g_getKeyboardState(keys);
    const int k = ScriptKey();
    if (k == 0) return ok;
    keys[k] = 0x80;
    return true;
}

// Game: Input_IsKeyDown(key, poll) refreshes 0x72b110, which gameplay reads directly.
extern "C" bool __cdecl GmHfr_IsKeyDown(int key, int poll) {
    const bool down = g_isKeyDown(key, poll);
    const int k = ScriptKey();
    if (k == 0) return down;
    reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(addr::kGameKeyState))[k] = 0x80;
    return down || key == k;
}

// Game: DirectInput mouse poll (per tick, inside FUN_00447b30) fills the
// DIMOUSESTATE at 0x72b224 (lX, lY, lZ, buttons[4]).
extern "C" std::uint8_t __cdecl GmHfr_TestMousePoll() {
    const std::uint8_t ok = kMousePollFn();
    const Config::TestKey* k = ScriptStep();
    if (k == nullptr || (k->code > 0 && k->code < 0x100)) return ok;
    auto* state = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(addr::kMouseState));
    if (!ok) {
        state[0] = state[1] = state[2] = 0;
        state[3] = 0;
    }
    state[0] += k->dx;
    state[1] += k->dy;
    if (k->code >= 0x100 && k->code < 0x104) reinterpret_cast<std::uint8_t*>(state + 3)[k->code - 0x100] = 0x80;
    return 1;
}


extern "C" void __attribute__((thiscall))
GmHfr_RendererProjection(void* r, float zn, float zf, float h, float v, int force) {
    static float s_lastH = 0, s_lastV = 0;
    static void* s_lastCaller = nullptr;
    void* caller = __builtin_return_address(0);
    const bool changed = h != s_lastH || v != s_lastV || caller != s_lastCaller;
    s_lastH = h;
    s_lastV = v;
    s_lastCaller = caller;
    if (changed && g_projLogged < 400 && *reinterpret_cast<int*>(static_cast<std::uintptr_t>(addr::kMainLoopState)) == 0xe) {
        ++g_projLogged;
        Log("proj: caller=%p near=%.2f far=%.1f h=%.3f v=%.3f h/v=%.3f force=%d", __builtin_return_address(0), zn, zf,
            h, v, v != 0.0f ? h / v : 0.0f, force & 0xff);
    }
    g_rendererProjection(r, zn, zf, h, v, force);
}

namespace gmhfr {

void AutotestBeforePresent() {
    if (g_enabled && g_config.testDrawLog) {
        InstallDrawLog();
        FlushDrawLog();
    }
    if (!g_enabled || g_config.testScreenshotMs <= 0 || g_shots >= g_config.testScreenshotMax) return;
    // Only in the front end (10) and in game (14): reading the back buffer while
    // a level loads coincided with a crash inside d3d9.
    const int state = *reinterpret_cast<int*>(static_cast<std::uintptr_t>(addr::kMainLoopState));
    if (state != 10 && state != 0xe) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_config.testScreenshotFromMs > 0) {
        // Wall time since gameplay began (the gameplay clock does not run in [test] native).
        static LONGLONG gameplayStart = 0;
        if (state != 0xe) return;
        if (gameplayStart == 0) gameplayStart = now.QuadPart;
        if ((now.QuadPart - gameplayStart) * 1000 / g_freq.QuadPart < g_config.testScreenshotFromMs) return;
    }
    if (g_lastShot != 0 && (now.QuadPart - g_lastShot) * 1000 / g_freq.QuadPart < g_config.testScreenshotMs) return;
    g_lastShot = now.QuadPart;
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%sGunMetalHFR-test-%03d.bmp", g_dir.c_str(), g_shots);
    const bool ok = Screenshot(path);
    Log("test: screenshot %03d %s (state %d)", g_shots, ok ? "saved" : "FAILED",
        *reinterpret_cast<int*>(static_cast<std::uintptr_t>(addr::kMainLoopState)));
    ++g_shots;
}

bool InstallAutotest(const Config& config, const std::string& dir) {
    g_config = config;
    g_dir = dir;
    g_enabled = config.testStartAfterFrames > 0 || config.testRunSeconds > 0 || !config.testKeys.empty() ||
                config.testScreenshotMs > 0 || config.testTraceAtSeconds > 0 || config.testDiagProjection ||
                config.testDiagHudAtMs > 0;
    if (!g_enabled) return true;
    QueryPerformanceFrequency(&g_freq);
    if (config.testStartAfterFrames > 0 &&
        !RedirectCall(addr::kFrontEndFrameCall, reinterpret_cast<const void*>(&GmHfr_FrontEndFrame)))
        return false;
    if (!config.testKeys.empty()) {
        void* t = MakeTrampoline(addr::kGetKeyboardState, addr::kGetKeyboardStatePrologueLen);
        if (t == nullptr) return false;
        g_getKeyboardState = reinterpret_cast<GetKeyboardStateFn>(t);
        if (!WriteJump(addr::kGetKeyboardState, reinterpret_cast<void*>(&GmHfr_GetKeyboardState),
                       addr::kGetKeyboardStatePrologueLen))
            return false;
        if (config.testDisable & 16) { // diagnosis: hide effect component class 0x5ed348
        const void* skip = reinterpret_cast<const void*>(&GmHfr_SkipDraw8);
        if (!WriteCode(0x005ed350, &skip, 4)) return false;
        Log("test: effect component 0x5ed348 draw disabled");
    }
    void* k = MakeTrampoline(addr::kIsKeyDown, addr::kIsKeyDownPrologueLen);
        if (k == nullptr) return false;
        g_isKeyDown = reinterpret_cast<IsKeyDownFn>(k);
        if (!WriteJump(addr::kIsKeyDown, reinterpret_cast<void*>(&GmHfr_IsKeyDown), addr::kIsKeyDownPrologueLen))
            return false;
        // Mouse steps use the mouse-aim poll site; mouse aim owns it when enabled.
        if (config.mouseAim) {
            Log("test: mouse aim enabled, scripted mouse input disabled");
        } else if (!RedirectCall(addr::kMousePollCall, reinterpret_cast<const void*>(&GmHfr_TestMousePoll))) {
            return false;
        }
    }
    if (config.testDiagProjection) {
        void* p = MakeTrampoline(addr::kRendererProjection, addr::kRendererProjectionPrologueLen);
        if (p == nullptr) return false;
        g_rendererProjection = reinterpret_cast<RendererProjectionFn>(p);
        if (!WriteJump(addr::kRendererProjection, reinterpret_cast<void*>(&GmHfr_RendererProjection),
                       addr::kRendererProjectionPrologueLen))
            return false;
    }
    Log("test: %u scripted inputs, run %d gameplay seconds, screenshots every %d ms, trace at %d s",
        static_cast<unsigned>(config.testKeys.size()), config.testRunSeconds, config.testScreenshotMs,
        config.testTraceAtSeconds);
    return true;
}

bool AutotestEnabled() { return g_enabled; }

void AutotestOnGameplayFrame(double frameMs) {
    if (!g_enabled || g_finished) return;
    // Skip the long frame(s) after loading.
    if (frameMs < 250.0) g_gameplayMs += frameMs;
    if (g_config.testDiagHudAtMs > 0 && !g_hudLogged && g_gameplayMs >= g_config.testDiagHudAtMs) {
        g_hudLogged = true;
        HudScaleLogFrame(static_cast<int>(g_timeline.frameSerial) + 1);
        Log("hudbatch: logging frame %u", g_timeline.frameSerial + 1);
    }
    if (!g_traceStarted && g_config.testTraceAtSeconds > 0 && g_gameplayMs >= g_config.testTraceAtSeconds * 1000.0) {
        g_traceStarted = true;
        StartTrace("test schedule");
    }
    if (g_config.testRunSeconds <= 0 || g_gameplayMs < g_config.testRunSeconds * 1000.0) return;
    g_finished = true;
    Log("test: done after %.1f gameplay seconds", g_gameplayMs / 1000.0);
    HANDLE f = CreateFileA((g_dir + "GunMetalHFR-test.done").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    CloseLog();
    TerminateProcess(GetCurrentProcess(), 0);
}

} // namespace gmhfr
