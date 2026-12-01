// GunMetalHFR: high-frame-rate presentation for Gun Metal (2002, GOG build).
//
// Startup (from DllMain, before the game's WinMain runs):
//   1. read GunMetalHFR.ini beside the ASI, open GunMetalHFR.log
//   2. validate every patch site against its byte signature (fail closed)
//   3. patch the per-frame tick gate and animation clock, then the optional
//      camera and world interpolation hooks; any failure rolls back everything
#include "common/compatibility.h"
#include "common/config.h"
#include "common/log.h"
#include "common/sha256.h"
#include "hook/camera_interp.h"
#include "hook/hud_interp.h"
#include "hook/guard.h"
#include "hook/autotest.h"
#ifndef GMHFR_RELEASE
#include "hook/movies.h"
#include "hook/mouse_aim.h"
#include "hook/effects.h"
#include "hook/gamevars_hook.h"
#include "hook/audio_limiter.h"
#include "hook/widescreen.h"
#include "hook/hud_scale.h"
#endif
#include "hook/patch.h"
#include "hook/timeline.h"
#include "hook/world_interp.h"
#include "hook/trails.h"

#include <windows.h>

#include <cstring>
#include <string>

extern "C" void GmHfr_TickStub();
extern "C" void GmHfr_AnimStub();

namespace {

using namespace gmhfr;

std::string ModuleDirectory(HMODULE module) {
    char path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameA(module, path, MAX_PATH);
    std::string s(path, n);
    const auto slash = s.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".\\") : s.substr(0, slash + 1);
}

bool InProcessReader(void*, std::uint32_t va, std::uint8_t* out, std::size_t len) {
    MEMORY_BASIC_INFORMATION mbi{};
    const void* p = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va));
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) return false;
    if (va + len > reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) return false;
    std::memcpy(out, p, len);
    return true;
}

bool CheckMainImage() {
    auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleA(nullptr));
    if (base != reinterpret_cast<const std::uint8_t*>(0x400000)) {
        Log("error: main image is at %p, expected 0x00400000", base);
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        nt->OptionalHeader.SizeOfImage != 0x378000) {
        Log("error: main image is not the expected Gunmetal.exe PE32 layout");
        return false;
    }
    return true;
}

bool InstallCore() {
    // 0x45edc9: jmp TickStub (12 bytes: cmp + je).
    if (!WriteJump(addr::kTickGate, reinterpret_cast<void*>(&GmHfr_TickStub), addr::kTickGateLen)) return false;
    // 0x45f0b9: call AnimStub ; jmp short 0x45f0e1 ; nop (8 bytes: cmp + jne).
    std::uint8_t code[addr::kAnimGateLen];
    code[0] = 0xe8;
    const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(&GmHfr_AnimStub) -
                                                       (addr::kAnimGate + 5));
    std::memcpy(&code[1], &rel, 4);
    code[5] = 0xeb;
    code[6] = static_cast<std::uint8_t>(addr::kAnimSkip - (addr::kAnimGate + 7));
    code[7] = 0x90;
    if (!WriteCode(addr::kAnimGate, code, sizeof(code))) return false;
    if (!InstallTickClock()) return false;
    // Envelope timers stepped per frame (natively once per tick).
    return RedirectCall(addr::kEnvelopeStepCall, reinterpret_cast<const void*>(&GmHfr_EnvelopeStep));
}

void Initialize(HMODULE self) {
    const std::string dir = ModuleDirectory(self);
    // Keep the previous session's log (it may hold diagnostic traces).
    MoveFileExA((dir + "GunMetalHFR.log").c_str(), (dir + "GunMetalHFR.prev.log").c_str(),
                MOVEFILE_REPLACE_EXISTING);
    OpenLog(dir + "GunMetalHFR.log");
    Log("GunMetalHFR %s", GMHFR_VERSION);

    Config config;
    std::string error;
    if (!LoadConfig(dir + "GunMetalHFR.ini", config, error)) {
        Log("error: GunMetalHFR.ini: %s; plugin inactive", error.c_str());
        return;
    }
    Log("config: %s", DescribeConfig(config).c_str());
    if (!config.patchEnabled) {
        Log("patch disabled in config; plugin inactive");
        return;
    }
    if (!CheckMainImage()) return;
    InitGuard(self);
    {
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        const std::string hash = Sha256File(exe);
        Log("identity: Gunmetal.exe sha256=%s (%s)", hash.empty() ? "unreadable" : hash.c_str(),
            hash == kTestedExeSha256 ? "tested GOG build" : "untested build; structural checks decide");
    }

    std::string report;
    std::uint32_t features = ValidateImage(InProcessReader, nullptr, report);
    LogRaw(report);
    if ((features & kFeatureCore) == 0) {
        Log("error: core timing signatures did not match; plugin inactive");
        return;
    }
    if (!config.interpolation || !config.camera) features &= ~kFeatureCamera;
    if (!config.interpolation || !config.world) features &= ~kFeatureWorld;
    if (!config.interpolation || !config.hud) features &= ~kFeatureHud;
    if (!config.skipIntro) features &= ~kFeatureMovies;
    // Mouse aim needs the camera layer (view override, authoritative view at tick time) and the HUD hooks.
    if (!config.mouseAim || !(features & kFeatureCamera) || !(features & kFeatureHud)) features &= ~kFeatureAim;

    // [test] native: the stock game for A/B comparisons; only test input,
    // screenshots, game variables and the intro skip are installed.
    if (config.testNative) {
        features &= kFeatureTest | kFeatureGameVars | kFeatureMovies | kFeatureWidescreen;
        Log("test: native mode, no timing or interpolation patches");
    }
#ifdef GMHFR_RELEASE
    // Release build: only core timing and the camera, world and HUD layers are compiled in.
    features &= kFeatureCore | kFeatureCamera | kFeatureWorld | kFeatureHud
#ifdef GMHFR_RELEASE_TEST
                | kFeatureTest
#endif
        ;
#endif
    InitTimeline(config, features);
    if (!config.testNative) {
        if (!InstallCore()) {
            Log("error: could not patch the tick gate; rolling back");
            RestoreAll();
            return;
        }
        Log("hook: tick gate @%08x, animation clock @%08x", addr::kTickGate, addr::kAnimGate);
    }
    if (features & kFeatureCamera) {
        if (InstallCameraInterpolation(config)) {
            Log("hook: camera interpolation (SetView @%08x)", addr::kSetView);
        } else {
            Log("error: camera hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureWorld) {
        if (InstallWorldInterpolation(config)) {
            Log("hook: world interpolation (RenderInstance @%08x)", addr::kRenderInstance);
        } else {
            Log("error: world hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureWorld) {
        if (InstallTrails(config)) {
            if (config.trails) Log("hook: trails (draw slot @005ed110, draw call @0053c57b)");
        } else {
            Log("error: trail hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureHud) {
        if (InstallHudInterpolation(config)) {
            Log("hook: HUD interpolation (WorldToScreen @%08x, 7 call sites)", addr::kWorldToScreen);
        } else {
            Log("error: HUD hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
#ifndef GMHFR_RELEASE
    if (features & kFeatureWorld) {
        if (InstallEffects(config)) {
            Log("hook: effects (draw loop @%08x, SetWorldMatrix @%08x)", addr::kEffectDrawCall, addr::kSetWorldMatrix);
        } else {
            Log("error: effects hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureAim) {
        if (InstallMouseAim(config)) {
            Log("hook: mouse aim (mouse read @%08x, poll @%08x, reticle ring @%08x)", addr::kMouseReadCall,
                addr::kMousePollCall, addr::kReticleRingCall);
        } else {
            Log("error: mouse aim hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureMovies) {
        if (InstallIntroSkip()) {
            Log("hook: intro skip (logo wait @%08x, PlayMovie @%08x)", addr::kLogoMovieWait, addr::kPlayMovie);
        } else {
            Log("error: intro skip hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureGameVars) {
        if (InstallGameVars(config)) {
            Log("hook: game variables (ReadGameVars call @%08x, %u overrides)", addr::kReadGameVarsCall,
                static_cast<unsigned>(config.gameVars.size()));
        } else {
            Log("error: game variable hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureWidescreen) {
        Config display = config;
        if (config.testNative) { // stock look: only the startup resolution override
            display.widescreen = false;
            display.hudScale = 0.0;
        }
        if (InstallWidescreen(display)) {
            if (display.widescreen) Log("hook: widescreen (view projection @%08x)", addr::kViewProjection);
            if (!InstallHudScale(display)) {
                Log("error: HUD scale hook failed; rolling back");
                RestoreAll();
                return;
            }
            if (display.hudScale != 0.0) Log("hook: HUD scale (%s)", display.hudScale < 0.0 ? "auto" : "fixed");
        } else {
            Log("error: widescreen hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
    if (features & kFeatureAudio) {
        if (InstallAudioLimiter(config)) {
            if (config.audioLimiter)
                Log("hook: audio limiter (DirectSoundCreate8 import @%08x, ceiling %.1f dBFS, release %.0f ms)",
                    addr::kDirectSoundCreate8Iat, config.audioCeilingDb, config.audioReleaseMs);
        } else {
            Log("error: audio limiter hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
#endif // !GMHFR_RELEASE
    if (!(features & kFeatureWorld)) {
        if (!InstallStandalonePresent()) {
            Log("error: present hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
#if !defined(GMHFR_RELEASE) || defined(GMHFR_RELEASE_TEST)
    if (features & kFeatureTest) {
        if (!InstallAutotest(config, dir)) {
            Log("error: test hook failed; rolling back");
            RestoreAll();
            return;
        }
    }
#endif
    Log("active: %u code patches", static_cast<unsigned>(PatchCount()));
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        Initialize(instance);
    } else if (reason == DLL_PROCESS_DETACH) {
        CloseLog();
    }
    return TRUE;
}
