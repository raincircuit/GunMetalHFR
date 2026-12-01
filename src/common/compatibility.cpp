#include "common/compatibility.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace gmhfr {
namespace {

// -1 marks a wildcard byte.
struct Signature {
    const char* name;
    std::uint32_t feature;
    std::uint32_t va;
    std::vector<int> bytes;
};

// Little-endian dwords (vtable entries) as signature bytes.
std::vector<int> Dwords(std::initializer_list<std::uint32_t> values) {
    std::vector<int> out;
    for (std::uint32_t v : values)
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<int>((v >> (8 * i)) & 0xff));
    return out;
}

const std::vector<Signature>& Signatures() {
    static const std::vector<Signature> kSignatures = {
        // mov esi,1 ; cmp [eax+0x4c4],ebx ; je 0x45f5ba ; mov esi,[eax+0x360]
        {"tick_gate", kFeatureCore, 0x0045edc4,
         {0xbe, 0x01, 0x00, 0x00, 0x00, 0x39, 0x98, 0xc4, 0x04, 0x00, 0x00, 0x0f, 0x84,
          0xe5, 0x07, 0x00, 0x00, 0x8b, 0xb0, 0x60, 0x03, 0x00, 0x00}},
        // mov eax,[game] ; mov ecx,[eax+0x4c8] ; imul ecx,esi ; cmp esi,ebx ;
        // mov [eax+0x4cc],ecx ; jle 0x45ef5c
        {"tick_tail", kFeatureCore, addr::kTickTail,
         {0xa1, 0x70, 0xec, 0x72, 0x00, 0x8b, 0x88, 0xc8, 0x04, 0x00, 0x00, 0x0f, 0xaf,
          0xce, 0x3b, 0xf3, 0x89, 0x88, 0xcc, 0x04, 0x00, 0x00, 0x0f, 0x8e, 0x1e, 0x01,
          0x00, 0x00}},
        // mov edx,[eax+0x4c0] ; mov [eax+0x4cc],edx ; jmp 0x45ee3e
        {"fixed_path", kFeatureCore, addr::kFixedPath,
         {0x8b, 0x90, 0xc0, 0x04, 0x00, 0x00, 0x89, 0x90, 0xcc, 0x04, 0x00, 0x00, 0xe9,
          0x73, 0xf8, 0xff, 0xff}},
        // mov al,[0x6685a2] ; test al,al ; jne skip ; mov ecx,[game] ;
        // cmp [ecx+0x4c4],ebx ; jne skip ; call GetSimTime ; ... fstp [0x6c5fb0]
        {"anim_clock", kFeatureCore, 0x0045f0aa,
         {0xa0, 0xa2, 0x85, 0x66, 0x00, 0x84, 0xc0, 0x75, 0x2e, 0x8b, 0x0d, 0x70, 0xec,
          0x72, 0x00, 0x39, 0x99, 0xc4, 0x04, 0x00, 0x00, 0x75, 0x20, 0xe8, 0x0a, 0x7c,
          0x0d, 0x00, 0x89, 0x84, 0x24, 0x08, 0x01, 0x00, 0x00, 0x89, 0x9c, 0x24, 0x0c,
          0x01, 0x00, 0x00, 0xdf, 0xac, 0x24, 0x08, 0x01, 0x00, 0x00, 0xdd, 0x1d, 0xb0,
          0x5f, 0x6c, 0x00}},
        // Step getter FUN_00536cb0: variableUpdate ? +0x4c8 : +0x4c0
        {"step_getter", kFeatureCore, 0x00536cb0,
         {0xa1, 0x70, 0xec, 0x72, 0x00, 0x8b, 0x88, 0xc4, 0x04, 0x00, 0x00, 0x85, 0xc9,
          0x74, 0x07, 0x8b, 0x80, 0xc8, 0x04, 0x00, 0x00, 0xc3, 0x8b, 0x80, 0xc0, 0x04,
          0x00, 0x00, 0xc3}},
        // Sim clock getter FUN_00536cd0: return game->+0x4dc
        {"sim_clock", kFeatureCore, 0x00536cd0,
         {0xa1, 0x70, 0xec, 0x72, 0x00, 0x8b, 0x80, 0xdc, 0x04, 0x00, 0x00, 0xc3}},
        // Demo record/playback forces fixed mode: cmp [eax+0x36c],edi ... mov [eax+0x4c4],edi
        // Per-frame world method call and the envelope timers' step (CGame_Frame, after the tick loop).
        {"world_frame_call", kFeatureCore, 0x0045ef6a, {0x8b, 0xc8, 0x8b, 0x10, 0xff, 0x52, 0x4c}},
        {"envelope_step_call", kFeatureCore, 0x0045efc4, {0xe8, 0xe7, 0x7c, 0x0d, 0x00}},
        {"demo_gate", kFeatureCore, 0x00459535,
         {0x39, 0xb8, 0x6c, 0x03, 0x00, 0x00, 0x75, 0x08, 0x39, 0xb8, 0x70, 0x03, 0x00,
          0x00, 0x74, 0x0b, 0x89, 0xb8, 0xc4, 0x04, 0x00, 0x00}},
        // Render loop stores the active viewport: call [edx+0x14] ; mov [eax+0x1064],ebp
        {"viewport_store", kFeatureCamera, 0x0045f072,
         {0x8b, 0x11, 0xff, 0x52, 0x14, 0x89, 0xa8, 0x64, 0x10, 0x00, 0x00}},
        // SetView prologue: sub esp,0x94 ; mov eax,[esp+0x98] ; push ebx/ebp/esi ;
        // mov ecx,[eax] ; push edi ; mov [0x72f1e0],ecx
        {"set_view", kFeatureCamera, addr::kSetView,
         {0x81, 0xec, 0x94, 0x00, 0x00, 0x00, 0x8b, 0x84, 0x24, 0x98, 0x00, 0x00, 0x00,
          0x53, 0x55, 0x56, 0x8b, 0x08, 0x57, 0x89, 0x0d, 0xe0, 0xf1, 0x72, 0x00}},
        // SetViewMatrix: sub esp,0xc ; mov eax,[esp+0x10] ; push esi/edi ; mov ecx,0x10 ;
        // mov esi,eax ; mov edi,0x72f1f0 (view matrix)
        {"set_view_matrix", kFeatureCamera, 0x0054afa0,
         {0x83, 0xec, 0x0c, 0x8b, 0x44, 0x24, 0x10, 0x56, 0x57, 0xb9, 0x10, 0x00, 0x00, 0x00,
          0x8b, 0xf0, 0xbf, 0xf0, 0xf1, 0x72, 0x00}},
        // SetViewPosRot: sub esp,0x4c ; push ebx/ebp/esi ; mov esi,[esp+0x5c] ; mov eax,esi ; push edi
        {"set_view_posrot", kFeatureCamera, 0x0054b000,
         {0x83, 0xec, 0x4c, 0x53, 0x55, 0x56, 0x8b, 0x74, 0x24, 0x5c, 0x8b, 0xc6, 0x57}},
        // SetProjection prologue: mov ecx,[esp+8] ; mov eax,[esp+4] ; push esi ; mov esi,[esp+0x1c]
        {"set_projection", kFeatureCamera, 0x0054b730,
         {0x8b, 0x4c, 0x24, 0x08, 0x8b, 0x44, 0x24, 0x04, 0x56, 0x8b, 0x74, 0x24, 0x1c}},
        // Overhead-map SetView caller that must be left alone.
        {"set_view_overhead", kFeatureCamera, 0x0043d6bb, {0xe8, 0x80, 0xd3, 0x10, 0x00}},
        // Model::RenderInstance: sub esp,0x10 ; push ebx/esi ; mov esi,[esp+0x1c] ; push edi ;
        // test esi,esi ; mov edi,ecx
        {"render_instance", kFeatureWorld, 0x0054e6b0,
         {0x83, 0xec, 0x10, 0x53, 0x56, 0x8b, 0x74, 0x24, 0x1c, 0x57, 0x85, 0xf6, 0x8b, 0xf9}},
        // Renderer_Present prologue: push ebp ; mov ebp,ecx ; push esi ; push edi ; mov al,[ebp+0x4b821]
        {"present", kFeatureWorld, addr::kPresent, {0x55, 0x8b, 0xe9, 0x56, 0x57, 0x8a, 0x85, 0x21, 0xb8, 0x04, 0x00}},
        // Startup state 3 (waits for the CGPlayed_01 logo movie): mov ecx,[0x658294] ; mov edx,[ecx] ;
        // call [edx+0x18] ; test al,al
        {"logo_movie_wait", kFeatureMovies, 0x0045ca8b,
         {0x8b, 0x0d, 0x94, 0x82, 0x65, 0x00, 0x8b, 0x11, 0xff, 0x52, 0x18, 0x84, 0xc0}},
        // Mouse aim: per-tick mouse read and its DirectInput poll; reticle module draw vtable slot.
        {"aim_mouse_read", kFeatureAim, 0x00413d36, {0xe8, 0xf5, 0x3d, 0x03, 0x00}},
        {"aim_mouse_poll", kFeatureAim, 0x00447b8c, {0xe8, 0x6f, 0x65, 0x09, 0x00}},
        {"aim_reticle_ring_call", kFeatureAim, 0x00441202, {0xe8, 0x89, 0xef, 0xff, 0xff}},
        // Renderer_SetWorldMatrix prologue: mov eax,[0x67879c] ; push ebx ; test eax,eax ; mov ebx,ecx
        {"set_world_matrix", kFeatureWorld, 0x00470e40, {0xa1, 0x9c, 0x87, 0x67, 0x00, 0x53, 0x85, 0xc0, 0x8b, 0xd9}},
        // Effects draw entry: mov eax,[esp+4] ; push esi ; mov esi,ecx ; mov [esi+0x10],eax
        {"effects_draw", kFeatureWorld, 0x00538130, {0x8b, 0x44, 0x24, 0x04, 0x56, 0x8b, 0xf1, 0x89, 0x46, 0x10}},
        // Effects manager draw loop: mov eax,[ecx] ; push edx ; call [eax+0x38]
        {"effect_draw_call", kFeatureWorld, 0x0053852a, {0x8b, 0x01, 0x52, 0xff, 0x50, 0x38}},
        // PlayMovie (FUN_00417670, cdecl) call sites in the main loop.
        {"movie_call_0", kFeatureMovies, 0x0045c9ec, {0xe8, 0x7f, 0xac, 0xfb, 0xff}},
        {"movie_call_1", kFeatureMovies, 0x0045cbae, {0xe8, 0xbd, 0xaa, 0xfb, 0xff}},
        {"movie_call_2", kFeatureMovies, 0x0045cd2d, {0xe8, 0x3e, 0xa9, 0xfb, 0xff}},
        {"movie_call_3", kFeatureMovies, 0x0045ce3c, {0xe8, 0x2f, 0xa8, 0xfb, 0xff}},
        {"movie_call_4", kFeatureMovies, 0x0045d3fb, {0xe8, 0x70, 0xa2, 0xfb, 0xff}},
        {"movie_call_5", kFeatureMovies, 0x0045d6c2, {0xe8, 0xa9, 0x9f, 0xfb, 0xff}},
        {"movie_call_6", kFeatureMovies, 0x0045d7e8, {0xe8, 0x83, 0x9e, 0xfb, 0xff}},
        {"movie_call_7", kFeatureMovies, 0x0045e252, {0xe8, 0x19, 0x94, 0xfb, 0xff}},
        {"render_instance_ret8", kFeatureWorld, 0x0054e948, {0xc2, 0x08, 0x00}},
        // HUD WorldToScreen call sites (each `call 0x54b0c0`): reticle, marker corners.
        {"hud_reticle", kFeatureHud, 0x0043f744, {0xe8, 0x77, 0xb9, 0x10, 0x00}},
        {"hud_marker_a0", kFeatureHud, 0x0043fd67, {0xe8, 0x54, 0xb3, 0x10, 0x00}},
        {"hud_marker_a1", kFeatureHud, 0x0043fd76, {0xe8, 0x45, 0xb3, 0x10, 0x00}},
        {"hud_marker_b0", kFeatureHud, 0x00440024, {0xe8, 0x97, 0xb0, 0x10, 0x00}},
        {"hud_marker_b1", kFeatureHud, 0x00440033, {0xe8, 0x88, 0xb0, 0x10, 0x00}},
        {"hud_marker_c0", kFeatureHud, 0x0044735c, {0xe8, 0x5f, 0x3d, 0x10, 0x00}},
        {"hud_marker_c1", kFeatureHud, 0x0044736b, {0xe8, 0x50, 0x3d, 0x10, 0x00}},
        // Reticle ease filter: fmul dword ptr [0x5e6898] (0.5), x/y/z in both draw paths.
        {"hud_filter_a0", kFeatureHud, 0x004401d7, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        {"hud_filter_a1", kFeatureHud, 0x004401e1, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        {"hud_filter_a2", kFeatureHud, 0x004401eb, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        {"hud_filter_b0", kFeatureHud, 0x00440359, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        {"hud_filter_b1", kFeatureHud, 0x00440363, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        {"hud_filter_b2", kFeatureHud, 0x0044036d, {0xd8, 0x0d, 0x98, 0x68, 0x5e, 0x00}},
        // HUD frame-delta reads: call 0x536ce0 (returns game+0x4cc)
        {"hud_frame_delta_a", kFeatureHud, 0x0043f8e7, {0xe8, 0xf4, 0x73, 0x0f, 0x00}},
        {"hud_frame_delta_b", kFeatureHud, 0x004402e1, {0xe8, 0xfa, 0x69, 0x0f, 0x00}},
        {"frame_delta_getter", kFeatureHud, addr::kGetFrameDelta,
         {0xa1, 0x70, 0xec, 0x72, 0x00, 0x8b, 0x80, 0xcc, 0x04, 0x00, 0x00, 0xc3}},
        // WorldToScreen prologue: sub esp,0x58 ; push ebx ; mov ebx,[esp+0x64] ; push ebp ;
        // xor ebp,ebp ; push esi
        {"world_to_screen", kFeatureHud, addr::kWorldToScreen,
         {0x83, 0xec, 0x58, 0x53, 0x8b, 0x5c, 0x24, 0x64, 0x55, 0x33, 0xed, 0x56}},

        // Its root draw: SceneNode_Render(model->root[lod], instance, instance+0x28, ...)
        {"render_instance_root", kFeatureWorld, 0x0054e802,
         {0x8b, 0x4c, 0xaf, 0x20, 0x8d, 0x46, 0x28, 0x52, 0x50, 0x56, 0xe8, 0xdf, 0x3c, 0x00, 0x00}},

        // Startup: call CGame_ReadGameVars ; mov esi,[0x5e6250] ; test al,al
        {"read_game_vars_call", kFeatureGameVars, addr::kReadGameVarsCall,
         {0xe8, 0x5b, 0xaf, 0xed, 0xff, 0x8b, 0x35, 0x50, 0x62, 0x5e, 0x00, 0x84, 0xc0}},
        // mov ecx,[game] ; push "data\init.ini" ; mov edx,[ecx] ; call [edx+0x18] ; mov ecx,eax ; call Load ; test eax,eax
        {"ini_load_init", kFeatureGameVars, 0x004580b0,
         {0x8b, 0x0d, 0x70, 0xec, 0x72, 0x00, 0x68, 0x70, 0x5c, 0x62, 0x00, 0x8b, 0x11, 0xff, 0x52, 0x18, 0x8b,
          0xc8, 0xe8, 0x29, 0xbe, 0x10, 0x00, 0x85, 0xc0}},
        // Same for "data\gamevars.ini".
        {"ini_load_gamevars", kFeatureGameVars, 0x004591de,
         {0x8b, 0x0d, 0x70, 0xec, 0x72, 0x00, 0x68, 0x98, 0x58, 0x62, 0x00, 0x8b, 0x11, 0xff, 0x52, 0x18, 0x8b,
          0xc8, 0xe8, 0xfb, 0xac, 0x10, 0x00, 0x85, 0xc0}},
        // State 10: push ebx ; push 0x657208 ; mov ecx,esi ; call FrontEnd_Frame ; push 1
        {"front_end_frame_call", kFeatureTest, 0x0045d5fd,
         {0x53, 0x68, 0x08, 0x72, 0x65, 0x00, 0x8b, 0xce, 0xe8, 0x16, 0x80, 0x08, 0x00, 0x6a, 0x01}},
        // Input_GetKeyboardState: mov al,[0x72b221] ; test al,al ; je +3 ; xor al,al ; ret ; mov eax,[0x72b218]
        {"get_keyboard_state", kFeatureTest, addr::kGetKeyboardState,
         {0xa0, 0x21, 0xb2, 0x72, 0x00, 0x84, 0xc0, 0x74, 0x03, 0x32, 0xc0, 0xc3, 0xa1, 0x18, 0xb2, 0x72, 0x00}},
        // Input_IsKeyDown: mov al,[0x72b221] ; test al,al ; jne ... ; mov eax,[0x72b218] ; test eax,eax ; je
        {"is_key_down", kFeatureTest, addr::kIsKeyDown,
         {0xa0, 0x21, 0xb2, 0x72, 0x00, 0x84, 0xc0, 0x0f, 0x85, 0x96, 0x00, 0x00, 0x00, 0xa1, 0x18, 0xb2, 0x72, 0x00}},
        // Mouse input for the test script (same sites as mouse aim, validated for this feature too).
        {"test_mouse_poll_call", kFeatureTest, 0x00447b8c, {0xe8, 0x6f, 0x65, 0x09, 0x00}},
        {"test_dinput_poll_fn", kFeatureTest, addr::kDinputPoll,
         {0xa0, 0x41, 0xb2, 0x72, 0x00, 0x56, 0x84, 0xc0, 0x74, 0x04}},
        // Renderer projection (diagnostics): sub esp,0x44 ; push ebp ; mov ebp,ecx ; mov [esp+4],ebp
        {"renderer_projection", kFeatureTest, addr::kRendererProjection,
         {0x83, 0xec, 0x44, 0x55, 0x8b, 0xe9, 0x89, 0x6c, 0x24, 0x04}},
        // Trail effect (vtable 0x5ed0d8) draw method, slot 14: wrapped to move trails with their vehicle.
        {"trail_draw_slot", kFeatureWorld, 0x005ed110, Dwords({0x0053c0f0})},
        // Trail draw: call VertexBuffer_Draw (0x4787d0) after the trail's state block is applied.
        {"trail_draw_call", kFeatureWorld, 0x0053c57b, {0xe8, 0x50, 0xc2, 0xf3, 0xff}},
        // diagnosis ([test] disable bit 16): draw method of effect component class 0x5ed348
        {"flame_draw_slot", kFeatureTest, 0x005ed350, Dwords({0x005459b0})},
        // Sprite batch Begin: push ebx/ebp/esi/edi ; mov edi,ecx ; mov al,[edi+0x4b5c] ; test al,al
        {"sprite_begin", kFeatureWidescreen, addr::kSpriteBegin, {0x53, 0x55, 0x56, 0x57, 0x8b, 0xf9, 0x8a, 0x87, 0x5c, 0x4b, 0x00, 0x00}},
        // Sprite batch End: push esi ; mov esi,ecx ; push edi ; mov eax,[esi+0x4b60] ; lea eax,[eax+eax*4]
        {"sprite_end", kFeatureWidescreen, addr::kSpriteEnd, {0x56, 0x8b, 0xf1, 0x57, 0x8b, 0x86, 0x60, 0x4b, 0x00, 0x00, 0x8d, 0x04, 0x80}},
        // Menu text draw: sub esp,0x5c ; push ebx ; push esi ; mov esi,[esp+0x68] ; mov ebx,ecx
        {"menu_text_draw", kFeatureWidescreen, addr::kMenuTextDraw, {0x83, 0xec, 0x5c, 0x53, 0x56, 0x8b, 0x74, 0x24, 0x68, 0x8b, 0xd9}},
        // Renderer_Present reads the device from 0x67879c: mov eax,[0x6c0800] ; test ; je ; mov eax,[0x67879c]
        {"d3d_device_ref", kFeatureTest, 0x0046fd84,
         {0xa1, 0x00, 0x08, 0x6c, 0x00, 0x85, 0xc0, 0x74, 0x1a, 0xa1, 0x9c, 0x87, 0x67, 0x00}},
        // IniFile::Load prologue (SEH frame).
        {"ini_load_fn", kFeatureGameVars, addr::kIniLoad,
         {0x6a, 0xff, 0x68, 0x83, 0x4b, 0x5e, 0x00, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x50}},
        // Vehicle draw: mov edx,[plane shadow material] ; push edx ; mov [eax+8],ecx ; call DrawShadow ; add esp,0x24
        {"shadow_draw_call", kFeatureWorld, 0x0042631d,
         {0x8b, 0x15, 0x04, 0x79, 0x66, 0x00, 0x52, 0x89, 0x48, 0x08, 0xe8, 0xa4, 0x0c, 0x03, 0x00, 0x83, 0xc4, 0x24}},
        // SetProjection: mov [0x72f1bc],eax ; mov [0x72f1d8],ecx ; call LetterboxHeight ; mov edx,[esp+0x28]
        {"letterbox_call", kFeatureWidescreen, 0x0054b743,
         {0xa3, 0xbc, 0xf1, 0x72, 0x00, 0x89, 0x0d, 0xd8, 0xf1, 0x72, 0x00, 0xe8, 0x1d, 0x01, 0x00, 0x00, 0x8b, 0x54,
          0x24, 0x28}},
        // Radar (FUN_0043d3d0): call SetProjection ; mov ecx,[game]
        {"radar_projection_call_a", kFeatureWidescreen, 0x0043d682, {0xe8, 0xa9, 0xe0, 0x10, 0x00, 0x8b, 0x0d, 0x70}},
        {"radar_projection_call_b", kFeatureWidescreen, 0x0043d755, {0xe8, 0xd6, 0xdf, 0x10, 0x00, 0x8b, 0x0d, 0x70}},
        // ReadGameVars: push ecx ; push ebx ; push ebx ; mov ecx,renderer ; call ModeCount ; cmp [esi+0x1230],eax
        {"mode_count_call", kFeatureWidescreen, 0x00459870,
         {0x51, 0x53, 0x53, 0xb9, 0x48, 0x91, 0x67, 0x00, 0xe8, 0x73, 0x44, 0x01, 0x00, 0x39, 0x86, 0x30, 0x12, 0x00,
          0x00}},
        // ModeSize prologue: push esi ; push edi ; mov edi,[esp+0xc] ; test edi,edi ; jl ; cmp edi,[mode count]
        {"mode_size_fn", kFeatureWidescreen, addr::kModeSize,
         {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c, 0x85, 0xff, 0x7c, 0x08, 0x3b, 0x3d, 0x1c, 0x8c, 0x67, 0x00}},
        // Screen size getters used by the HUD scaling.
        {"hud_screen_width_fn", kFeatureWidescreen, addr::kScreenWidth,
         {0xb9, 0x48, 0x91, 0x67, 0x00, 0xe9, 0x36, 0x46, 0xf2, 0xff}},
        {"hud_screen_height_fn", kFeatureWidescreen, addr::kScreenHeight,
         {0xb9, 0x48, 0x91, 0x67, 0x00, 0xe9, 0x46, 0x46, 0xf2, 0xff}},
        // Main view projection: mov eax,[esp+4] ; sub esp,0xc ; push ebx/esi ; mov esi,[esp+0x2c] ; push edi ;
        // mov edi,[esp+0x2c] ; push esi/edi/eax ; call ViewShape (FUN_0054b420) ; mov al,[esp+0x4d]
        {"view_projection", kFeatureWidescreen, addr::kViewProjection,
         {0x8b, 0x44, 0x24, 0x04, 0x83, 0xec, 0x0c, 0x53, 0x56, 0x8b, 0x74, 0x24, 0x2c, 0x57, 0x8b, 0x7c, 0x24, 0x2c,
          0x56, 0x57, 0x50, 0xe8, 0xf6, 0xfe, 0xff, 0xff, 0x8a, 0x44, 0x24, 0x4d}},
        // Functions the hooks call directly (prologues), so a moved or rewritten
        // function is never entered with the wrong arguments.
        // SceneNode_Render: sub esp,0x24 ; push ebx ; mov ebx,[esp+0x2c] ; push ebp/esi/edi ; mov ebp,ecx
        {"scene_node_render", kFeatureWorld, addr::kSceneNodeRender,
         {0x83, 0xec, 0x24, 0x53, 0x8b, 0x5c, 0x24, 0x2c, 0x55, 0x56, 0x57, 0x8b, 0xe9}},
        // NodeTransforms: sub esp,0x14 ; push ebx/ebp/esi ; mov ebx,ecx ; push edi ; mov edi,[esp+0x2c]
        {"node_transforms", kFeatureWorld, addr::kNodeTransforms,
         {0x83, 0xec, 0x14, 0x53, 0x55, 0x56, 0x8b, 0xd9, 0x57, 0x8b, 0x7c, 0x24, 0x2c}},
        // Render passes 1/2 reuse the effects manager (global 0x72f198) and its draw factor:
        // mov ecx,[0x72f198] ; push 1 ; call 0x538440
        {"effects_pass_calls", kFeatureWorld, 0x005385e0,
         {0x8b, 0x0d, 0x98, 0xf1, 0x72, 0x00, 0x6a, 0x01, 0xe8, 0x53, 0xfe, 0xff, 0xff}},
        // Effect class vtables, slots 0..10 (slot 10 = bounds, called by the effects hook).
        {"particle_vtable", kFeatureWorld, addr::kParticleEffectVtable,
         Dwords({0x539610, 0x40d050, 0x539100, 0x539110, 0x539120, 0x53ae90, 0x53aeb0, 0x539130, 0x539150,
                 0x539180, 0x539630})},
        {"trail_vtable", kFeatureWorld, addr::kTrailEffectVtable,
         Dwords({0x53bbe0, 0x40d320, 0x539100, 0x539110, 0x539120, 0x53ae90, 0x53aeb0, 0x539130, 0x539150,
                 0x539180, 0x53c800})},
        // PlayMovie: SEH frame setup ; mov eax,[game]
        {"play_movie", kFeatureMovies, addr::kPlayMovie,
         {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68, 0x9c, 0xff, 0x5d, 0x00, 0x50, 0xa1, 0x70, 0xec,
          0x72, 0x00}},
        // Mouse aim helpers.
        {"aim_mouse_read_fn", kFeatureAim, addr::kMouseRead,
         {0x83, 0xec, 0x34, 0x53, 0xc7, 0x44, 0x24, 0x0c, 0x00, 0x00, 0x80, 0x3e}},
        {"aim_dinput_poll_fn", kFeatureAim, addr::kDinputPoll,
         {0xa0, 0x41, 0xb2, 0x72, 0x00, 0x56, 0x84, 0xc0, 0x74, 0x04}},
        {"aim_reticle_ring_fn", kFeatureAim, addr::kReticleRingDraw,
         {0x83, 0xec, 0x3c, 0x56, 0x8b, 0xf1, 0x8b, 0x4c, 0x24, 0x44}},
        {"aim_screen_width_fn", kFeatureAim, addr::kScreenWidth,
         {0xb9, 0x48, 0x91, 0x67, 0x00, 0xe9, 0x36, 0x46, 0xf2, 0xff}},
        {"aim_screen_height_fn", kFeatureAim, addr::kScreenHeight,
         {0xb9, 0x48, 0x91, 0x67, 0x00, 0xe9, 0x46, 0x46, 0xf2, 0xff}},
        {"aim_sprite_draw_fn", kFeatureAim, addr::kSpriteDraw,
         {0x83, 0xec, 0x50, 0x53, 0x8b, 0x5c, 0x24, 0x58, 0x55, 0x33, 0xed, 0x56}},
    };
    return kSignatures;
}

std::vector<PatchSite> BuildPatchSites() {
    using K = SiteKind;
    std::vector<PatchSite> s = {
        {"tick_gate", kFeatureCore, addr::kTickGate, addr::kTickGateLen, K::kWrite},
        {"anim_gate", kFeatureCore, addr::kAnimGate, addr::kAnimGateLen, K::kWrite},
        {"envelope_step_call", kFeatureCore, addr::kEnvelopeStepCall, 5, K::kRedirect},
        {"timegettime_iat", kFeatureCore, addr::kTimeGetTimeIat, 4, K::kImport},
        {"dsound_create_iat", kFeatureAudio, addr::kDirectSoundCreate8Iat, 4, K::kImport},
        {"set_projection", kFeatureCamera, addr::kSetProjection, addr::kSetProjectionPrologueLen, K::kTrampoline},
        {"set_view", kFeatureCamera, addr::kSetView, addr::kSetViewPrologueLen, K::kTrampoline},
        {"set_view_matrix", kFeatureCamera, addr::kSetViewMatrix, addr::kSetViewMatrixPrologueLen, K::kTrampoline},
        {"set_view_posrot", kFeatureCamera, addr::kSetViewPosRot, addr::kSetViewPosRotPrologueLen, K::kTrampoline},
        {"render_instance", kFeatureWorld, addr::kRenderInstance, addr::kRenderInstancePrologueLen, K::kTrampoline},
        {"render_instance_root_call", kFeatureWorld, addr::kRenderInstanceRootCall, 5, K::kRedirect},
        {"present", kFeatureWorld, addr::kPresent, addr::kPresentPrologueLen, K::kTrampoline},
        {"effects_draw", kFeatureWorld, addr::kEffectsDraw, addr::kEffectsDrawPrologueLen, K::kTrampoline},
        {"set_world_matrix", kFeatureWorld, addr::kSetWorldMatrix, addr::kSetWorldMatrixPrologueLen, K::kTrampoline},
        {"effect_draw_call", kFeatureWorld, addr::kEffectDrawCall, addr::kEffectDrawCallLen, K::kWrite},
        {"shadow_draw_call", kFeatureWorld, addr::kShadowDrawCall, 5, K::kRedirect},
        {"view_projection", kFeatureWidescreen, addr::kViewProjection, addr::kViewProjectionPrologueLen,
         K::kTrampoline},
        {"view_shape_call", kFeatureWidescreen, addr::kViewShapeCall, 5, K::kRedirect},
        {"mode_count_call", kFeatureWidescreen, addr::kModeCountCall, 5, K::kRedirect},
        {"logo_movie_wait", kFeatureMovies, addr::kLogoMovieWait, addr::kLogoMovieWaitLen, K::kWrite},
        {"aim_mouse_read", kFeatureAim, addr::kMouseReadCall, 5, K::kRedirect},
        {"aim_mouse_poll", kFeatureAim, addr::kMousePollCall, 5, K::kRedirect},
        {"aim_reticle_ring_call", kFeatureAim, addr::kReticleRingCall, 5, K::kRedirect},
        {"read_game_vars_call", kFeatureGameVars, addr::kReadGameVarsCall, 5, K::kRedirect},
        {"front_end_frame_call", kFeatureTest, addr::kFrontEndFrameCall, 5, K::kRedirect},
        {"get_keyboard_state", kFeatureTest, addr::kGetKeyboardState, addr::kGetKeyboardStatePrologueLen,
         K::kTrampoline},
        {"is_key_down", kFeatureTest, addr::kIsKeyDown, addr::kIsKeyDownPrologueLen, K::kTrampoline},
        {"renderer_projection", kFeatureTest, addr::kRendererProjection, addr::kRendererProjectionPrologueLen,
         K::kTrampoline},
        {"test_flame_draw_slot", kFeatureTest, 0x005ed350, 4, K::kWrite},
        {"trail_draw_slot", kFeatureWorld, 0x005ed110, 4, K::kWrite},
        {"trail_draw_call", kFeatureWorld, 0x0053c57b, 5, K::kRedirect},
        {"sprite_begin", kFeatureWidescreen, addr::kSpriteBegin, addr::kSpriteBeginPrologueLen, K::kTrampoline},
        {"sprite_end", kFeatureWidescreen, addr::kSpriteEnd, addr::kSpriteEndPrologueLen, K::kTrampoline},
        {"menu_text_draw", kFeatureWidescreen, addr::kMenuTextDraw, addr::kMenuTextDrawPrologueLen, K::kTrampoline},
    };
    for (std::uint32_t va : addr::kIniLoadCalls)
        s.push_back({"ini_load_call", kFeatureGameVars, va, 5, K::kRedirect});
    for (std::uint32_t va : addr::kPlayMovieCalls) s.push_back({"movie_call", kFeatureMovies, va, 5, K::kRedirect});
    for (std::uint32_t va : addr::kHudProjectCalls) s.push_back({"hud_project_call", kFeatureHud, va, 5, K::kRedirect});
    for (std::uint32_t va : addr::kHudFrameDeltaCalls)
        s.push_back({"hud_frame_delta_call", kFeatureHud, va, 5, K::kRedirect});
    for (std::uint32_t va : addr::kHudFilterFmul) s.push_back({"hud_filter_fmul", kFeatureHud, va, 6, K::kWrite});
#ifdef GMHFR_RELEASE
    // Release build: declare only the shipped sites (core timing, camera, world, HUD), so the
    // patcher refuses to write anywhere else. The effects sites are tagged World but are not
    // part of the release.
    std::uint32_t shipped = kFeatureCore | kFeatureCamera | kFeatureWorld | kFeatureHud;
#ifdef GMHFR_RELEASE_TEST
    shipped |= kFeatureTest;
#endif
    std::vector<PatchSite> kept;
    for (const PatchSite& site : s) {
        const char* name = site.name;
#ifdef GMHFR_RELEASE_TEST
        // The test automation drives the mouse through the aim layer's poll call site.
        if (std::strcmp(name, "aim_mouse_poll") == 0) {
            kept.push_back(site);
            continue;
        }
#endif
        if ((site.feature & shipped) == 0 || std::strcmp(name, "effects_draw") == 0 ||
            std::strcmp(name, "set_world_matrix") == 0 || std::strcmp(name, "effect_draw_call") == 0)
            continue;
        kept.push_back(site);
    }
    return kept;
#else
    return s;
#endif
}

const std::vector<PatchSite>& Sites() {
    static const std::vector<PatchSite> kSites = BuildPatchSites();
    return kSites;
}

std::uint32_t ReadU32(MemoryReader reader, void* ctx, std::uint32_t va, bool& ok) {
    std::uint8_t b[4] = {};
    if (!reader(ctx, va, b, 4)) ok = false;
    return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
}

bool ReadString(MemoryReader reader, void* ctx, std::uint32_t va, char* out, std::size_t cap) {
    for (std::size_t i = 0; i + 1 < cap; ++i) {
        std::uint8_t c = 0;
        if (!reader(ctx, va + static_cast<std::uint32_t>(i), &c, 1)) return false;
        out[i] = static_cast<char>(c);
        if (c == 0) return true;
    }
    out[cap - 1] = 0;
    return true;
}

bool EqualNoCase(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return *a == *b;
}

// Length of a ModRM operand (ModRM byte, SIB, displacement) starting at p.
std::size_t ModrmLen(const std::uint8_t* p, std::size_t avail) {
    if (avail < 1) return 0;
    const int mod = p[0] >> 6, rm = p[0] & 7;
    std::size_t len = 1;
    if (mod == 3) return len;
    if (rm == 4) {
        if (avail < 2) return 0;
        ++len;
        if (mod == 0 && (p[1] & 7) == 5) len += 4;
    }
    if (mod == 0 && rm == 5) len += 4;
    else if (mod == 1) len += 1;
    else if (mod == 2) len += 4;
    return len <= avail ? len : 0;
}

// 0 = unknown opcode; `relative` is set for IP-relative branches and calls.
std::size_t InstructionLen(const std::uint8_t* p, std::size_t avail, bool& relative) {
    relative = false;
    if (avail == 0) return 0;
    const std::uint8_t op = p[0];
    if (op == 0x64) { // fs: prefix
        const std::size_t n = InstructionLen(p + 1, avail - 1, relative);
        return n ? n + 1 : 0;
    }
    if ((op >= 0x50 && op <= 0x5f) || op == 0x90 || op == 0xc3) return 1;
    if (op == 0x6a) return 2;
    if (op == 0x68 || (op >= 0xb8 && op <= 0xbf) || (op >= 0xa0 && op <= 0xa3)) return 5;
    if (op == 0xe8 || op == 0xe9) { relative = true; return 5; }
    if (op == 0xeb || (op >= 0x70 && op <= 0x7f) || (op >= 0xe0 && op <= 0xe3)) { relative = true; return 2; }
    if (op == 0x0f) {
        if (avail >= 2 && p[1] >= 0x80 && p[1] <= 0x8f) { relative = true; return 6; }
        return 0;
    }
    std::size_t imm = 0;
    switch (op) {
    case 0x83: case 0x80: case 0xc6: imm = 1; break;
    case 0x81: case 0xc7: imm = 4; break;
    case 0x01: case 0x03: case 0x09: case 0x0b: case 0x21: case 0x23: case 0x29: case 0x2b: case 0x31:
    case 0x33: case 0x39: case 0x3b: case 0x84: case 0x85: case 0x88: case 0x89: case 0x8a: case 0x8b:
    case 0x8d: case 0xd8: case 0xd9: case 0xdc: case 0xdd: break;
    default: return 0;
    }
    const std::size_t m = ModrmLen(p + 1, avail - 1);
    if (m == 0 || 1 + m + imm > avail) return 0;
    return 1 + m + imm;
}

} // namespace

const PatchSite* PatchSites(std::size_t& count) {
    count = Sites().size();
    return Sites().data();
}

const PatchSite* FindPatchSite(std::uint32_t va, std::size_t len) {
    for (const auto& s : Sites())
        if (va >= s.va && va + len <= s.va + s.len) return &s;
    return nullptr;
}

bool ExpectedBytes(std::uint32_t va, std::size_t len, std::uint8_t* out) {
    for (const auto& sig : Signatures()) {
        if (va < sig.va || va + len > sig.va + sig.bytes.size()) continue;
        const std::size_t off = va - sig.va;
        bool exact = true;
        for (std::size_t i = 0; i < len; ++i) {
            if (sig.bytes[off + i] < 0) { exact = false; break; }
            out[i] = static_cast<std::uint8_t>(sig.bytes[off + i]);
        }
        if (exact) return true;
    }
    return false;
}

bool FindImportSlot(MemoryReader reader, void* ctx, const char* dll, const char* function, std::uint32_t& slotVa) {
    constexpr std::uint32_t kBase = 0x400000;
    bool ok = true;
    const std::uint32_t pe = kBase + ReadU32(reader, ctx, kBase + 0x3c, ok);
    const std::uint32_t importRva = ReadU32(reader, ctx, pe + 24 + 104, ok); // DataDirectory[1]
    if (!ok || importRva == 0) return false;
    for (std::uint32_t d = kBase + importRva; d < kBase + importRva + 20 * 64; d += 20) {
        const std::uint32_t nameThunks = ReadU32(reader, ctx, d, ok);
        const std::uint32_t nameRva = ReadU32(reader, ctx, d + 12, ok);
        const std::uint32_t iat = ReadU32(reader, ctx, d + 16, ok);
        if (!ok || nameRva == 0) return false;
        char name[64];
        if (!ReadString(reader, ctx, kBase + nameRva, name, sizeof(name)) || !EqualNoCase(name, dll)) continue;
        // In-process the IAT holds resolved addresses; the name table keeps the names.
        if (nameThunks == 0) return false;
        for (std::uint32_t i = 0; i < 4096; ++i) {
            const std::uint32_t thunk = ReadU32(reader, ctx, kBase + nameThunks + 4 * i, ok);
            if (!ok || thunk == 0) return false;
            if (thunk & 0x80000000u) { // by ordinal
                if (function[0] == '#' && std::strtoul(function + 1, nullptr, 10) == (thunk & 0xffffu)) {
                    slotVa = kBase + iat + 4 * i;
                    return true;
                }
                continue;
            }
            char fn[64];
            if (ReadString(reader, ctx, kBase + thunk + 2, fn, sizeof(fn)) && std::strcmp(fn, function) == 0) {
                slotVa = kBase + iat + 4 * i;
                return true;
            }
        }
        return false;
    }
    return false;
}

bool RelocatablePrologue(const std::uint8_t* code, std::size_t len, std::string& why) {
    std::size_t at = 0;
    while (at < len) {
        bool relative = false;
        const std::size_t n = InstructionLen(code + at, len - at, relative);
        char buf[96];
        if (n == 0) {
            std::snprintf(buf, sizeof(buf), "unknown opcode %02x (or instruction crossing the end) at +%u", code[at],
                          static_cast<unsigned>(at));
            why = buf;
            return false;
        }
        if (relative) {
            std::snprintf(buf, sizeof(buf), "relative branch at +%u", static_cast<unsigned>(at));
            why = buf;
            return false;
        }
        at += n;
    }
    return true;
}

std::uint32_t ValidateImage(MemoryReader reader, void* context, std::string& report) {
    std::uint32_t failed = 0;
    std::uint32_t seen = 0;
    char line[160];
    for (const auto& sig : Signatures()) {
        seen |= sig.feature;
        std::vector<std::uint8_t> actual(sig.bytes.size());
        bool ok = reader(context, sig.va, actual.data(), actual.size());
        std::size_t mismatch = 0;
        if (ok) {
            for (std::size_t i = 0; i < sig.bytes.size(); ++i) {
                if (sig.bytes[i] >= 0 && actual[i] != static_cast<std::uint8_t>(sig.bytes[i])) {
                    ok = false;
                    mismatch = i;
                    break;
                }
            }
        }
        if (ok) {
            std::snprintf(line, sizeof(line), "  ok   %-18s @%08x\n", sig.name, sig.va);
        } else {
            failed |= sig.feature;
            std::snprintf(line, sizeof(line), "  FAIL %-18s @%08x (byte +%u)\n", sig.name,
                          sig.va, static_cast<unsigned>(mismatch));
        }
        report += line;
    }
    // The tick clock replaces this IAT slot: it must really be WINMM!timeGetTime.
    std::uint32_t slot = 0;
    if (FindImportSlot(reader, context, "winmm.dll", "timeGetTime", slot) && slot == addr::kTimeGetTimeIat) {
        std::snprintf(line, sizeof(line), "  ok   %-18s @%08x\n", "import timeGetTime", slot);
    } else {
        failed |= kFeatureCore;
        std::snprintf(line, sizeof(line), "  FAIL %-18s (slot %08x, expected %08x)\n", "import timeGetTime", slot,
                      addr::kTimeGetTimeIat);
    }
    report += line;
    // The audio limiter hooks this slot: it must be DSOUND!#11 (DirectSoundCreate8).
    if (FindImportSlot(reader, context, "dsound.dll", "#11", slot) && slot == addr::kDirectSoundCreate8Iat) {
        seen |= kFeatureAudio;
        std::snprintf(line, sizeof(line), "  ok   %-18s @%08x\n", "import dsound #11", slot);
    } else {
        failed |= kFeatureAudio;
        std::snprintf(line, sizeof(line), "  FAIL %-18s (slot %08x, expected %08x)\n", "import dsound #11", slot,
                      addr::kDirectSoundCreate8Iat);
    }
    report += line;
    std::uint32_t valid = seen & ~failed;
    // Camera and world interpolation depend on the core timeline.
    if ((valid & kFeatureCore) == 0) valid = 0;
    return valid;
}

} // namespace gmhfr
