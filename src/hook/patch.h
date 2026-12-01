#pragma once

#include <cstddef>
#include <cstdint>

namespace gmhfr {

// Records every code change so a failed initialization can roll back all of
// them in reverse order.
bool WriteCode(std::uint32_t va, const void* bytes, std::size_t len);
// Writes `E9 rel32` (jmp) or `E8 rel32` (call) at `va`, padding with NOPs to `len`.
bool WriteJump(std::uint32_t va, const void* target, std::size_t len);
bool WriteCall(std::uint32_t va, const void* target, std::size_t len);
// Rewrites the rel32 operand of an existing `E8` call at `va`.
bool RedirectCall(std::uint32_t va, const void* target);
// Copies `prologueLen` whole instructions from `va` into executable memory and
// appends a jump back to `va + prologueLen`. Returns nullptr on failure.
void* MakeTrampoline(std::uint32_t va, std::size_t prologueLen);
void RestoreAll();
std::size_t PatchCount();

} // namespace gmhfr
