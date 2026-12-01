// Mid-function entry stubs for FUN_0045e410 (the game's per-frame function).
// i686 MinGW: C symbols carry a leading underscore.
        .intel_syntax noprefix
        .text

// Entered by `jmp` from 0x45edc9, which replaced
//     cmp dword ptr [eax+0x4c4], ebx   ; variableUpdate?
//     je  0x45f5ba                      ; fixed path
// State on entry: eax = CGame*, esi = 1, ebx = 0 (the function's zero register).
        .globl  _GmHfr_TickStub
_GmHfr_TickStub:
        push    eax
        push    ecx
        push    edx
        push    eax                     // game
        call    _GmHfr_OnFrame
        add     esp, 4
        cmp     eax, -1
        je      1f
        mov     esi, eax                // n ticks this frame
        pop     edx
        pop     ecx
        pop     eax
        mov     edi, eax                // as the native variable path leaves it
        push    0x0045ee22              // dt = n*step ; jle no-tick ; tick loop
        ret
1:      pop     edx                     // native behaviour (inactive or demo)
        pop     ecx
        pop     eax
        cmp     dword ptr [eax+0x4c4], ebx
        je      2f
        push    0x0045edd5              // native variable-update computation
        ret
2:      push    0x0045f5ba              // native fixed path
        ret

// Called (`call`) from 0x45f0b9, which replaced
//     cmp dword ptr [ecx+0x4c4], ebx ; jne 0x45f0e1
// followed there by `jmp short 0x45f0e1`. ecx = CGame*. Preserves everything.
        .globl  _GmHfr_AnimStub
_GmHfr_AnimStub:
        pushad
        pushfd
        cld
        push    ecx
        call    _GmHfr_OnAnimClock
        add     esp, 4
        popfd
        popad
        ret

// Called (`call`) from 0x45ef6a, which replaced
//     mov ecx,eax ; mov edx,[eax] ; call [edx+0x4c]      (+ 2 nops)
// The per-frame world method (FUN_005060d0) steps a list of objects; natively
// it ran once per tick, so it is skipped on presented frames without a tick.
// eax = object. Clobbers eax/ecx/edx like the original call.
        .globl  _GmHfr_WorldFrameStub
_GmHfr_WorldFrameStub:
        push    eax
        call    _GmHfr_RunPerFrameSim
        test    eax, eax
        pop     ecx
        jz      1f
        mov     edx, [ecx]
        jmp     dword ptr [edx+0x4c]
1:      ret

// Replaces the reticle's WorldToScreen call (0x43f744) inside the HUD update
// (0x43f4a0), where ebx still holds the player. Records it for diagnostics and
// continues into the normal HUD projection hook with the same return address.
        .globl  _GmHfr_HudReticleStub
_GmHfr_HudReticleStub:
        mov     dword ptr [_g_gmhfrHudPlayer], ebx
        jmp     _GmHfr_HudProject

#ifndef GMHFR_RELEASE // intro skip, effects and game-variable stubs (not in the release)
// Called (`call`) from 0x45ca8b in startup state 3, replacing
//     mov ecx,[0x658294] ; mov edx,[ecx] ; call [edx+0x18]   (movie finished?)
// Reports the startup logo movie (CGPlayed_01) as finished when skipping.
        .globl  _GmHfr_StartupMovieDone
_GmHfr_StartupMovieDone:
        cmp     byte ptr [_g_gmhfrSkipStartupMovie], 0
        je      1f
        mov     al, 1
        ret
1:      mov     ecx, dword ptr [0x658294]
        mov     edx, [ecx]
        jmp     dword ptr [edx+0x18]

// Called (`call`) from 0x53852a in the effects manager draw loop
// (FUN_00538440), replacing `mov eax,[ecx] ; push edx ; call [eax+0x38]`
// (+1 nop). ecx = effect, edx = first argument, [esp+4] = second argument
// (pushed by the caller, which expects the draw to pop it). Brackets the
// effect's draw (thiscall, ret 8) with GmHfr_OnEffectDraw / GmHfr_AfterEffectDraw.
        .globl  _GmHfr_EffectDrawStub
_GmHfr_EffectDrawStub:
        pushad
        pushfd
        push    ecx
        call    _GmHfr_OnEffectDraw
        add     esp, 4
        popfd
        popad
        push    dword ptr [esp+4]       // second argument
        push    edx                     // first argument
        mov     eax, [ecx]
        call    dword ptr [eax+0x38]
        pushad
        pushfd
        call    _GmHfr_AfterEffectDraw
        popfd
        popad
        ret     4

// Replaces the call to CGame_ReadGameVars (0x457b50) at 0x57cbf0. Runs the
// original with every register as the caller left it, then lets the plugin
// log/override the parsed game variables. Returns the original result in al.
        .globl  _GmHfr_ReadGameVarsStub
_GmHfr_ReadGameVarsStub:
        mov     eax, 0x00457b50
        call    eax
        push    eax
        call    _GmHfr_AfterGameVars
        pop     eax
        ret

#endif // !GMHFR_RELEASE

// Replaces `call FUN_00456fd0` (draw a vehicle shadow at x, y, z) at 0x426327
// in the vehicle draw. ebp = vehicle. The shadow position is moved by the
// offset the world layer gives the vehicle's instance this frame, then the
// original is entered with the caller's stack untouched.
        .globl  _GmHfr_ShadowStub
_GmHfr_ShadowStub:
        push    eax
        push    ecx
        push    edx
        lea     eax, [esp+20]           // &x (3 saves + return address + material)
        push    eax
        push    ebp                     // vehicle
        call    _GmHfr_ShadowAdjust
        add     esp, 8
        pop     edx
        pop     ecx
        pop     eax
        push    0x00456fd0
        ret

// [test] disable bit 16: replaces the draw method (slot 2, thiscall, 2 arguments) of the
// effect component class 0x5ed348 to find out what it draws.
        .globl  _GmHfr_SkipDraw8
_GmHfr_SkipDraw8:
        ret     8
