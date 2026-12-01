#include "hook/patch.h"

#include "common/compatibility.h"
#include "common/log.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

namespace gmhfr {
namespace {

struct Record {
    std::uint32_t va;
    std::vector<std::uint8_t> original;
};
std::vector<Record> g_records;

bool RawWrite(std::uint32_t va, const void* bytes, std::size_t len) {
    auto* p = reinterpret_cast<void*>(static_cast<std::uintptr_t>(va));
    DWORD old = 0;
    if (!VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(p, bytes, len);
    DWORD ignored = 0;
    const bool restored = VirtualProtect(p, len, old, &ignored) != FALSE;
    FlushInstructionCache(GetCurrentProcess(), p, len);
    return restored && std::memcmp(p, bytes, len) == 0;
}

const std::uint8_t* At(std::uint32_t va) { return reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(va)); }

// Every change must be inside a declared site, the bytes there must still be
// the ones the signatures validated (another mod may have patched them since),
// and it must not overlap an earlier change.
bool CheckSite(std::uint32_t va, std::size_t len, bool trampoline) {
    const PatchSite* site = FindPatchSite(va, len);
    if (site == nullptr) {
        Log("patch: refused %08x+%u: not a declared patch site", va, static_cast<unsigned>(len));
        return false;
    }
    if (trampoline && site->kind != SiteKind::kTrampoline) {
        Log("patch: refused trampoline at %08x (%s is not a trampoline site)", va, site->name);
        return false;
    }
    for (const auto& r : g_records) {
        if (va < r.va + r.original.size() && r.va < va + len) {
            Log("patch: refused %08x+%u (%s): overlaps an earlier patch at %08x", va, static_cast<unsigned>(len),
                site->name, r.va);
            return false;
        }
    }
    if (site->kind == SiteKind::kImport) return true; // checked against the import table at validation
    std::uint8_t expected[64];
    if (len > sizeof(expected) || !ExpectedBytes(va, len, expected)) {
        Log("patch: refused %08x+%u (%s): no signature covers it", va, static_cast<unsigned>(len), site->name);
        return false;
    }
    if (std::memcmp(At(va), expected, len) != 0) {
        Log("patch: refused %08x (%s): code changed since validation (another mod?)", va, site->name);
        return false;
    }
    return true;
}

std::int32_t Rel32(std::uint32_t from, const void* to) {
    return static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(to) - (from + 5));
}

bool WriteBranch(std::uint8_t opcode, std::uint32_t va, const void* target, std::size_t len) {
    if (len < 5) return false;
    std::vector<std::uint8_t> code(len, 0x90);
    code[0] = opcode;
    const std::int32_t rel = Rel32(va, target);
    std::memcpy(&code[1], &rel, 4);
    return WriteCode(va, code.data(), code.size());
}

} // namespace

bool WriteCode(std::uint32_t va, const void* bytes, std::size_t len) {
    if (!CheckSite(va, len, false)) return false;
    Record r{va, std::vector<std::uint8_t>(len)};
    std::memcpy(r.original.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va)), len);
    if (!RawWrite(va, bytes, len)) {
        RawWrite(va, r.original.data(), len);
        return false;
    }
    g_records.push_back(std::move(r));
    return true;
}

bool WriteJump(std::uint32_t va, const void* target, std::size_t len) {
    return WriteBranch(0xe9, va, target, len);
}

bool WriteCall(std::uint32_t va, const void* target, std::size_t len) {
    return WriteBranch(0xe8, va, target, len);
}

bool RedirectCall(std::uint32_t va, const void* target) {
    if (*reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(va)) != 0xe8) return false;
    const std::int32_t rel = Rel32(va, target);
    return WriteCode(va + 1, &rel, 4);
}

void* MakeTrampoline(std::uint32_t va, std::size_t prologueLen) {
    if (!CheckSite(va, prologueLen, true)) return nullptr;
    std::string why;
    if (!RelocatablePrologue(At(va), prologueLen, why)) {
        Log("patch: refused trampoline at %08x: %s", va, why.c_str());
        return nullptr;
    }
    auto* mem = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, prologueLen + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (mem == nullptr) return nullptr;
    // Checked above: whole instructions, no relative operands, so a plain copy is safe.
    std::memcpy(mem, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(va)), prologueLen);
    mem[prologueLen] = 0xe9;
    const std::uint32_t from = reinterpret_cast<std::uintptr_t>(mem + prologueLen);
    const std::int32_t rel = static_cast<std::int32_t>((va + prologueLen) - (from + 5));
    std::memcpy(mem + prologueLen + 1, &rel, 4);
    DWORD old = 0;
    VirtualProtect(mem, prologueLen + 5, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), mem, prologueLen + 5);
    return mem;
}

void RestoreAll() {
    for (auto it = g_records.rbegin(); it != g_records.rend(); ++it) {
        RawWrite(it->va, it->original.data(), it->original.size());
    }
    g_records.clear();
}

std::size_t PatchCount() { return g_records.size(); }

} // namespace gmhfr
