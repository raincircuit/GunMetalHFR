#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace gmhfr {

// Addresses in the GOG Gunmetal.exe (image base 0x400000, no relocations).
// Every one is checked against a byte signature before anything is patched.
namespace addr {
constexpr std::uint32_t kGameSingleton = 0x0072ec70; // CGame* (global pointer)
constexpr std::uint32_t kReadGameVarsCall = 0x0057cbf0; // call CGame_ReadGameVars (0x457b50), startup
// Main-loop state 10 (front end): result = FrontEnd_Frame(fe, menu, 0); 2 starts the game.
constexpr std::uint32_t kFrontEndFrameCall = 0x0045d605;
constexpr std::uint32_t kFrontEndFrame = 0x004e5620; // thiscall(fe, menu, flag), ret 8
constexpr std::uint32_t kMainLoopState = 0x00667b30; // int, 0xe = in game
// Input_GetKeyboardState(uint8_t keys[256]) (cdecl, DirectInput GetDeviceState):
// front end, briefing "press any key" and game.
constexpr std::uint32_t kGetKeyboardState = 0x004ddf00;
constexpr std::uint32_t kGetKeyboardStatePrologueLen = 5; // mov al,[0x72b221]
// Input_IsKeyDown(int key, bool poll) (cdecl): with poll, refreshes the game's
// keyboard state at 0x72b110, which gameplay code then reads directly.
constexpr std::uint32_t kIsKeyDown = 0x004dddf0;
constexpr std::uint32_t kIsKeyDownPrologueLen = 5; // mov al,[0x72b221]
constexpr std::uint32_t kGameKeyState = 0x0072b110; // uint8_t[256]
constexpr std::uint32_t kD3DDevice = 0x0067879c; // IDirect3DDevice9*
// 2D sprite batch (object 0x722b98): Begin(sheet) locks a vertex buffer, the
// draw calls append XYZRHW quads (stride 0x1c, or 0x24 with two UV sets),
// End() unlocks and draws. batch+0x4b60 sheet, +0x4b64 vertex count, +0x4b6c vertices.
constexpr std::uint32_t kSpriteBegin = 0x0048e570; // thiscall(batch, sheet)
constexpr std::uint32_t kSpriteBeginPrologueLen = 6;
constexpr std::uint32_t kSpriteEnd = 0x0048e670;   // thiscall(batch)
constexpr std::uint32_t kSpriteEndPrologueLen = 10;
// Front-end 3D text object draw: builds glyph quads, sets the font material and draws.
constexpr std::uint32_t kMenuTextDraw = 0x004fa950; // thiscall(text, frontEnd)
constexpr std::uint32_t kMenuTextDrawPrologueLen = 5; // sub esp,0x5c ; push ebx ; push esi
constexpr std::uint32_t kRendererProjection = 0x0046f070; // thiscall(renderer, near, far, hExtent, vExtent, force)
constexpr std::uint32_t kRendererProjectionPrologueLen = 6; // sub esp,0x44 ; push ebp ; mov ebp,ecx
constexpr std::uint32_t kIniLoad = 0x00563ef0; // thiscall IniFile::Load(const char* path), ret 4
// Inside CGame_ReadGameVars: Load(data\init.ini), Load(data\gamevars.ini). The
// variables are bound before and consumed after each load.
constexpr std::uint32_t kIniLoadCalls[2] = {0x004580c2, 0x004591f0};
constexpr std::uint32_t kAnimClock = 0x006c5fb0;     // double, D3DCore animation time (ms)
constexpr std::uint32_t kDebugCubeFlag = 0x006685a2; // byte, debug cube-map capture

// Per-frame function FUN_0045e410.
constexpr std::uint32_t kTickGate = 0x0045edc9;      // cmp [eax+0x4c4],ebx ; je fixed
constexpr std::uint32_t kTickGateLen = 12;
constexpr std::uint32_t kNativeVariable = 0x0045edd5; // native n = (real - sim) / step
constexpr std::uint32_t kTickTail = 0x0045ee22;       // writes dt = n*step, jle no-tick
constexpr std::uint32_t kFixedPath = 0x0045f5ba;      // native one-tick-per-frame path
constexpr std::uint32_t kAnimGate = 0x0045f0b9;       // cmp [ecx+0x4c4],ebx ; jne skip
constexpr std::uint32_t kAnimGateLen = 8;
constexpr std::uint32_t kAnimSkip = 0x0045f0e1;

// SetView FUN_0054aa40(float* pos, float c, float b, float a), cdecl.
constexpr std::uint32_t kSetView = 0x0054aa40;
constexpr std::uint32_t kTimeGetTimeIat = 0x005e628c; // WINMM!timeGetTime import slot
constexpr std::uint32_t kDirectSoundCreate8Iat = 0x005e6010; // DSOUND!#11 (DirectSoundCreate8) import slot
constexpr std::uint32_t kStepGetter = 0x00536cb0;
constexpr std::uint32_t kWorldFrameCall = 0x0045ef6a; // mov ecx,eax ; mov edx,[eax] ; call [edx+0x4c]
constexpr std::uint32_t kWorldFrameCallLen = 7;
constexpr std::uint32_t kEnvelopeStepCall = 0x0045efc4; // call step getter -> FUN_0044dd70
constexpr std::uint32_t kGetFrameDelta = 0x00536ce0; // returns game+0x4cc
constexpr std::uint32_t kLogoMovieWait = 0x0045ca8b; // startup state 3: player->IsFinished() (11 bytes)
constexpr std::uint32_t kLogoMovieWaitLen = 11;
constexpr std::uint32_t kLogoMovieCall = 0x0045c9ec;  // startup state 2: PlayMovie(cgplayed_01.wmv)
constexpr std::uint32_t kPlayMovie = 0x00417670; // cdecl (const char* name, a2, a3, a4, a5) -> end time
constexpr std::uint32_t kPlayMovieCalls[] = {0x0045c9ec, 0x0045cbae, 0x0045cd2d, 0x0045ce3c,
                                             0x0045d3fb, 0x0045d6c2, 0x0045d7e8, 0x0045e252};
constexpr std::uint32_t kSetProjection = 0x0054b730; // cdecl, 11 args (viewport + projection)
// Main 3D view projection FUN_0054b510(mode, aspect, x, y, w, h, scale, zNear, zFar, flags), cdecl:
// horizontal = scale * aspect, vertical = scale (Hor+); letterboxes/pillarboxes when `aspect`
// differs from the viewport shape FUN_0054b420 computes for a 4:3 (or 16:9) monitor.
constexpr std::uint32_t kViewProjection = 0x0054b510;
constexpr std::uint32_t kViewProjectionPrologueLen = 7; // mov eax,[esp+4] ; sub esp,0xc
constexpr std::uint32_t kViewShapeCall = 0x0054b525;    // call FUN_0054b420(mode, w, h)
// The radar disc's projection: SetProjection called twice from FUN_0043d3d0
// (0x43d682, 0x43d755; return addresses below).
constexpr std::uint32_t kRadarProjectionReturns[2] = {0x0043d687, 0x0043d75a};
// In SetProjection: call LetterboxHeight(mode, aspect, h) (FUN_0054b870).
constexpr std::uint32_t kLetterboxCall = 0x0054b74e;
constexpr std::uint32_t kLetterbox = 0x0054b870;
// Startup resolution: ReadGameVars counts the display modes (call at 0x459878,
// renderer->ModeCount(0, 0, flag)), clamps the saved index FELink+0x1230 and
// applies it. renderer->ModeSize(0, 0, index, &w, &h) (FUN_0046dda0).
constexpr std::uint32_t kModeCountCall = 0x00459878;
constexpr std::uint32_t kModeCount = 0x0046dcf0;
constexpr std::uint32_t kModeSize = 0x0046dda0;
constexpr std::uint32_t kRenderer = 0x00679148; // in SetProjection: call LetterboxHeight(mode, aspect, h)
constexpr std::uint32_t kSetProjectionPrologueLen = 9; // mov ecx,[esp+8] ; mov eax,[esp+4] ; push esi
// Mouse aim
constexpr std::uint32_t kMouseReadCall = 0x00413d36;  // call FUN_00447b30 (mouse -> cursor), per tick
constexpr std::uint32_t kMousePollCall = 0x00447b8c;  // inside it: call FUN_004de100 (DirectInput poll)
constexpr std::uint32_t kMouseRead = 0x00447b30;
constexpr std::uint32_t kDinputPoll = 0x004de100;     // bool __cdecl(); fills DIMOUSESTATE at 0x72b224
constexpr std::uint32_t kMouseState = 0x0072b224;     // lX, lY, lZ, buttons[4]
constexpr std::uint32_t kCursorX = 0x0066511c;        // float, pixels from screen centre
constexpr std::uint32_t kCursorY = 0x00665120;
constexpr std::uint32_t kScreenWidth = 0x0054a9c0;    // uint __cdecl()
constexpr std::uint32_t kScreenHeight = 0x0054a9d0;
constexpr std::uint32_t kReticleRingCall = 0x00441202; // call FUN_00440190 (reticle ring sprite) in module draw
constexpr std::uint32_t kReticleRingDraw = 0x00440190;  // thiscall(module, pos, color, angle, flag)
constexpr std::uint32_t kSpriteBatch = 0x00722b98;
constexpr std::uint32_t kSpriteDraw = 0x0048e9e0;     // thiscall(batch, sprite, angle, x, y, sx, sy, color)
constexpr std::uint32_t kSetWorldMatrix = 0x00470e40; // Renderer_SetWorldMatrix, thiscall(renderer, float m[16])
constexpr std::uint32_t kSetWorldMatrixPrologueLen = 5; // mov eax,[0x67879c]
constexpr std::uint32_t kEffectsManager = 0x0072f198; // CEffectsManager* (draw factor at +0x10)
constexpr std::uint32_t kEffectsDraw = 0x00538130; // thiscall(manager, float t): set draw factor, draw pass 0
constexpr std::uint32_t kEffectsDrawPrologueLen = 5; // mov eax,[esp+4] ; push esi
constexpr std::uint32_t kEffectDrawCall = 0x0053852a; // mov eax,[ecx] ; push edx ; call [eax+0x38]
constexpr std::uint32_t kEffectDrawCallLen = 6;
constexpr std::uint32_t kWorldToScreen = 0x0054b0c0; // cdecl (const float* world, float* screen)
// HUD call sites of WorldToScreen: reticle aim point, target / lock-on /
// secondary module marker corners.
constexpr std::uint32_t kHudProjectCalls[7] = {0x0043f744, 0x0043fd67, 0x0043fd76, 0x00440024,
                                               0x00440033, 0x0044735c, 0x0044736b};
// HUD frame-delta reads (call 0x536ce0) and the reticle ease filter's fmul [0x5e6898].
constexpr std::uint32_t kHudFrameDeltaCalls[2] = {0x0043f8e7, 0x004402e1};
constexpr std::uint32_t kHudFilterFmul[6] = {0x004401d7, 0x004401e1, 0x004401eb,
                                             0x00440359, 0x00440363, 0x0044036d};
constexpr std::uint32_t kSetViewPrologueLen = 6;     // sub esp,0x94
constexpr std::uint32_t kSetViewOverheadReturn = 0x0043d6c0; // map/overhead view caller
// SetViewMatrix FUN_0054afa0(const float m[16]) and SetViewPosRot FUN_0054b000(pos, rot9),
// both cdecl; used by the camera classes (vtable +0x104 path).
constexpr std::uint32_t kSetViewMatrix = 0x0054afa0;
constexpr std::uint32_t kSetViewMatrixPrologueLen = 7; // sub esp,0xc ; mov eax,[esp+0x10]
constexpr std::uint32_t kSetViewPosRot = 0x0054b000;
constexpr std::uint32_t kSetViewPosRotPrologueLen = 5; // sub esp,0x4c ; push ebx ; push ebp

// Scene-graph functions called directly by the world layer.
constexpr std::uint32_t kSceneNodeRender = 0x005524f0; // thiscall(node, instance, xform, a3, a4, a5)
constexpr std::uint32_t kNodeTransforms = 0x00551fd0;  // thiscall(node, instance, xform, recurse)
// Effect classes (vtables in .rdata) and their bounds method (vtable +0x28).
constexpr std::uint32_t kParticleEffectVtable = 0x005ecf88;
constexpr std::uint32_t kTrailEffectVtable = 0x005ed0d8;
constexpr std::uint32_t kEffectBoundsSlot = 0x28 / 4;
// Model::RenderInstance FUN_0054e6b0(this = model, instance, lod), thiscall, ret 8.
// instance+0x28 = authoritative world transform (same 15-float layout).
constexpr std::uint32_t kRenderInstance = 0x0054e6b0;
// Vehicle draw: call DrawShadow(material, x, y, z, ...) at the vehicle's position.
constexpr std::uint32_t kShadowDrawCall = 0x00426327;
constexpr std::uint32_t kVehiclePlaneInstance = 0x4064; // vehicle -> jet model instance
constexpr std::uint32_t kVehicleMechInstance = 0x4068;  // vehicle -> mech model instance
constexpr std::uint32_t kPresent = 0x0046fcd0; // Renderer_Present (thiscall, 1 arg)
constexpr std::uint32_t kPresentPrologueLen = 5; // push ebp ; mov ebp,ecx ; push esi ; push edi
constexpr std::uint32_t kRenderInstanceRootCall = 0x0054e80c; // call SceneNode_Render (root tree)
constexpr std::uint32_t kRenderInstancePrologueLen = 5; // sub esp,0x10 ; push ebx ; push esi
} // namespace addr

// CGame field offsets.
namespace game {
constexpr std::uint32_t kVtblGetWorld = 0x14;   // virtual World* GetWorld()
constexpr std::uint32_t kDemoRecord = 0x36c;
constexpr std::uint32_t kDemoPlay = 0x370;
constexpr std::uint32_t kMaxFrameTime = 0x4c0;  // fixed-mode step (ms)
constexpr std::uint32_t kVariableUpdate = 0x4c4;
constexpr std::uint32_t kVariableStep = 0x4c8;  // variable-mode step (ms)
constexpr std::uint32_t kFrameDelta = 0x4cc;    // n * step
constexpr std::uint32_t kSimTime = 0x4dc;       // simulation clock (ms)
} // namespace game
namespace world {
constexpr std::uint32_t kActiveViewport = 0x1064; // 0xffff outside the render pass
}

enum Feature : std::uint32_t {
    kFeatureCore = 1u << 0,   // tick decoupling + animation clock (required)
    kFeatureCamera = 1u << 1,
    kFeatureWorld = 1u << 2,
    kFeatureHud = 1u << 3,
    kFeatureMovies = 1u << 4,
    kFeatureAim = 1u << 5,
    kFeatureGameVars = 1u << 6, // log + [gamevars] overrides after CGame_ReadGameVars
    kFeatureTest = 1u << 7,     // [test] automation hooks
    kFeatureWidescreen = 1u << 8, // viewport aspect + no letterbox
    kFeatureAudio = 1u << 9,      // limiter on the mixed sound (DirectSoundCreate8 import)
};

// Reads `len` bytes at virtual address `va`; returns false when unmapped.
using MemoryReader = bool (*)(void* context, std::uint32_t va, std::uint8_t* out,
                              std::size_t len);

// Validates every signature and the imports the plugin redirects. Returns the
// mask of features whose sites all matched; `report` receives one line per check.
std::uint32_t ValidateImage(MemoryReader reader, void* context, std::string& report);

// Every place the plugin changes code or data in Gunmetal.exe. patch.cpp
// refuses any write (or trampoline) that is not inside one of these, so the
// table is complete by construction; the host test checks that each one lies
// inside a byte signature and that trampoline prologues are relocatable.
enum class SiteKind : std::uint8_t {
    kWrite,      // bytes replaced (jump/call/operand)
    kTrampoline, // prologue copied to a trampoline, then replaced by a jump
    kRedirect,   // rel32 operand of an existing E8 call
    kImport,     // IAT slot (checked against the import directory, not bytes)
};
struct PatchSite {
    const char* name;
    std::uint32_t feature;
    std::uint32_t va;
    std::uint32_t len;
    SiteKind kind;
};
const PatchSite* PatchSites(std::size_t& count);
// The declared site containing [va, va+len), or nullptr.
const PatchSite* FindPatchSite(std::uint32_t va, std::size_t len);
// Copies the signature bytes expected at [va, va+len) into `out`. False when
// no single signature covers the whole range without wildcards.
bool ExpectedBytes(std::uint32_t va, std::size_t len, std::uint8_t* out);
// Resolves the IAT slot of `dll!function` through the import name table.
// `function` may be "#N" for an import by ordinal.
bool FindImportSlot(MemoryReader reader, void* context, const char* dll, const char* function,
                    std::uint32_t& slotVa);

// Lengths of the x86 instructions in `code` (a small decoder for the prologue
// forms used here). Returns false on an unknown opcode or a relative branch,
// i.e. when a plain copy into a trampoline would not be correct.
bool RelocatablePrologue(const std::uint8_t* code, std::size_t len, std::string& why);

// SHA-256 of the GOG Gunmetal.exe the plugin was tested with (information only).
constexpr const char* kTestedExeSha256 = "30063137b3393482c7f1f2a9a2a48f4adcc342bac8f82b4595416b0ce8711ad6";

} // namespace gmhfr
