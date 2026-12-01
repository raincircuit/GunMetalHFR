#include "hook/trace.h"

#include "common/log.h"
#include "hook/guard.h"
#include "hook/interp_math.h"
#include "hook/timeline.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>

extern "C" std::uint8_t* g_gmhfrHudPlayer;

namespace gmhfr {

Trace g_trace;

namespace {
unsigned int g_key = 0;
bool g_keyDown = false;
constexpr std::uint32_t kTraceFrames = 540; // a few seconds at high frame rates
constexpr int kMaxObjectsPerFrame = 160;
constexpr float kObjectRadiusSq = 3000.0f * 3000.0f;
} // namespace

// Render-time write detector: snapshots simulation objects at every frame
// start and records which dwords changed across frames that ran no tick
// (only rendering happened in between).
struct Region {
    const char* name;
    std::uint32_t size;
    std::uint8_t* base = nullptr;
    std::vector<std::uint8_t> snap;
};
// "globals" is the game's .data/.bss (0x61c000..0x776a1a): finds per-render state outside the
// player objects (effects, renderer timers).
constexpr std::uint32_t kGlobalsBase = 0x0061c000, kGlobalsSize = 0x0015aa18;
Region g_regions[] = {{"player", 0x800, nullptr, {}}, {"pobj", 0x3800, nullptr, {}}, {"aim", 0x200, nullptr, {}},
                      {"weapon", 0x600, nullptr, {}}, {"globals", kGlobalsSize, nullptr, {}}};
struct Change {
    std::uint32_t region, offset, count;
    std::uint32_t before, after;
};
std::vector<Change> g_changes;
std::unordered_map<std::uint64_t, std::size_t> g_changeIndex; // (region << 32 | offset) -> g_changes
bool g_scanGlobals = false; // [test] scan_globals
int g_prevTicks = -1;

std::uint8_t* ReadPtr(const std::uint8_t* base, std::uint32_t off) {
    if (base == nullptr || !Readable(base + off, 4)) return nullptr;
    return *reinterpret_cast<std::uint8_t* const*>(base + off);
}

void DiffFrame(int ticks) {
    std::uint8_t* player = g_gmhfrHudPlayer;
    std::uint8_t* pobj = ReadPtr(player, 0x174);
    std::uint8_t* bases[] = {player, pobj, ReadPtr(pobj, 0x3738), ReadPtr(pobj, 0x373c),
                             reinterpret_cast<std::uint8_t*>(kGlobalsBase)};
    const bool renderOnly = g_prevTicks == 0;
    for (std::uint32_t r = 0; r < sizeof(g_regions) / sizeof(g_regions[0]); ++r) {
        Region& g = g_regions[r];
        std::uint8_t* b = bases[r];
        if (r == 4 && !g_scanGlobals) b = nullptr;
        if (b == nullptr || !Readable(b, g.size)) {
            g.base = nullptr;
            continue;
        }
        if (g.base == b && renderOnly && g.snap.size() == g.size) {
            for (std::uint32_t off = 0; off + 4 <= g.size; off += 4) {
                std::uint32_t before, after;
                std::memcpy(&before, &g.snap[off], 4);
                std::memcpy(&after, b + off, 4);
                if (before == after) continue;
                const std::uint64_t key = (static_cast<std::uint64_t>(r) << 32) | off;
                auto it = g_changeIndex.find(key);
                if (it == g_changeIndex.end()) {
                    g_changeIndex.emplace(key, g_changes.size());
                    g_changes.push_back({r, off, 1, before, after});
                } else {
                    Change& c = g_changes[it->second];
                    ++c.count;
                    c.before = before;
                    c.after = after;
                }
            }
        }
        g.base = b;
        g.snap.assign(b, b + g.size);
    }
    g_prevTicks = ticks;
}

void DumpChanges() {
    std::sort(g_changes.begin(), g_changes.end(), [](const Change& a, const Change& b) { return a.count > b.count; });
    Log("trace: render-time writes (dwords changed across frames without a tick), %u found",
        static_cast<unsigned>(g_changes.size()));
    std::size_t n = 0;
    for (const Change& c : g_changes) {
        if (++n > 400) break;
        float fb, fa;
        std::memcpy(&fb, &c.before, 4);
        std::memcpy(&fa, &c.after, 4);
        if (c.region == 4) // globals: absolute address
            Log("D globals@%08x count=%u last %08x -> %08x (%g -> %g)", kGlobalsBase + c.offset, c.count, c.before,
                c.after, fb, fa);
        else
            Log("D %s+0x%x count=%u last %08x -> %08x (%g -> %g)", g_regions[c.region].name, c.offset, c.count,
                c.before, c.after, fb, fa);
    }
    g_changes.clear();
    g_changeIndex.clear();
}

void InitTrace(const Config& config) {
    g_key = config.traceVirtualKey;
    g_scanGlobals = config.testScanGlobals;
}

const char* g_cameraReason = "";

void StartTrace(const char* why) {
    if (g_key == 0 || g_trace.active) return;
    g_trace.active = true;
    g_trace.framesLeft = kTraceFrames;
    Log("trace: start (%u frames, %s)", kTraceFrames, why);
}

void TraceFrame(int ticks) {
    if (g_key != 0) {
        const bool down = (GetAsyncKeyState(static_cast<int>(g_key)) & 0x8000) != 0;
        if (down && !g_keyDown && !g_trace.active) {
            g_trace.active = true;
            g_trace.framesLeft = kTraceFrames;
            Log("trace: start (%u frames)", kTraceFrames);
        }
        g_keyDown = down;
    }
    if (!g_trace.active) return;
    if (g_trace.framesLeft == 0) {
        g_trace.active = false;
        DumpChanges();
        g_prevTicks = -1;
        Log("trace: end");
        return;
    }
    --g_trace.framesLeft;
    DiffFrame(ticks);
    g_trace.objectsThisFrame = 0;
    Log("F frame=%u tick=%u n=%d alpha=%.3f t=%.1f", g_timeline.frameSerial, g_timeline.tickSerial, ticks,
        g_timeline.alpha, g_timeline.presentMs);
    // Mouse state (FUN_00447b30): raw DIMOUSESTATE lX/lY, last scaled delta, accumulated cursor.
    const auto i32 = [](std::uint32_t a) { return *reinterpret_cast<const std::int32_t*>(a); };
    const auto f32 = [](std::uint32_t a) { return *reinterpret_cast<const float*>(a); };
    Log("M raw=(%d %d) delta=(%.2f %.2f) cursor=(%.2f %.2f)", i32(0x72b224), i32(0x72b228), f32(0x665114),
        f32(0x665118), f32(0x66511c), f32(0x665120));
}

void TraceCamera(int kind, const void* key, const float* in, const float* out, bool blended) {
    if (!g_trace.active) return;
    if (!g_trace.cameraValid || true) {
        g_trace.cameraPos[0] = in[0];
        g_trace.cameraPos[1] = in[1];
        g_trace.cameraPos[2] = in[2];
        g_trace.cameraValid = true;
    }
    // Rotation: third row (forward for these cameras) or the euler angles.
    const float* ri = kind == 0 ? in + 3 : in + 9;
    const float* ro = kind == 0 ? out + 3 : out + 9;
    Log("C kind=%d key=%p in=(%.2f %.2f %.2f) out=(%.2f %.2f %.2f) rin=(%.4f %.4f %.4f) rout=(%.4f %.4f %.4f) %s %s",
        kind, key, in[0], in[1], in[2], out[0], out[1], out[2], ri[0], ri[1], ri[2], ro[0], ro[1], ro[2],
        blended ? "blend" : "raw", g_cameraReason);
}

void TraceObject(const void* key, std::uint32_t floats, const float* in, const float* out, const char* state) {
    if (!g_trace.active || !g_trace.cameraValid) return;
    if (g_trace.objectsThisFrame >= kMaxObjectsPerFrame) return;
    const float d2 = DistanceSquared(g_trace.cameraPos, in + 9);
    if (d2 > kObjectRadiusSq) return;
    // Beyond the first 48 objects, keep only articulated models near the camera.
    if (g_trace.objectsThisFrame >= 48 && (floats <= 15 || d2 > 1500.0f * 1500.0f)) return;
    if (state[0] == 's' && state[1] == 't') return; // static
    ++g_trace.objectsThisFrame;
    Log("O key=%p poses=%u in=(%.2f %.2f %.2f) out=(%.2f %.2f %.2f) rin=(%.4f %.4f %.4f) rout=(%.4f %.4f %.4f) %s",
        key, floats / 15 - 1, in[9], in[10], in[11], out[9], out[10], out[11], in[6], in[7], in[8], out[6], out[7],
        out[8], state);
}

} // namespace gmhfr
