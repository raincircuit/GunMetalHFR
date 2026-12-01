#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>

namespace gmhfr {

// Runtime checks for game objects reached through pointers. Called from the
// game's main thread only.
//
// Readable/Writable use VirtualQuery (cached per region) instead of
// IsBadReadPtr, which can swallow guard-page faults and break stack growth.
void InitGuard(HMODULE self);
bool Readable(const void* p, std::size_t len);
bool Writable(void* p, std::size_t len);
// Pointer into Gunmetal.exe's code section.
bool IsGameCode(const void* p);
// `vtbl` lies in .rdata and its first `slots` entries point into .text.
bool IsGameVtable(const void* vtbl, std::uint32_t slots);
// Drops cached regions (called on timeline resets, e.g. level loads).
void FlushGuardCache();

} // namespace gmhfr
