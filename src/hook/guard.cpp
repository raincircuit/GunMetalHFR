#include "hook/guard.h"

#include "common/log.h"

#include <cstring>

namespace gmhfr {
namespace {

struct Range {
    std::uintptr_t begin = 0, end = 0;
};
Range g_text, g_rdata, g_self;

struct Region {
    std::uintptr_t begin = 0, end = 0;
    bool writable = false;
};
constexpr int kCache = 16;
Region g_cache[kCache];
int g_next = 0;

bool InRange(const Range& r, std::uintptr_t p, std::size_t len) { return p >= r.begin && p + len <= r.end && p + len >= p; }

const Region* Lookup(std::uintptr_t p) {
    for (const Region& r : g_cache)
        if (p >= r.begin && p < r.end) return &r;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi)) == 0) return nullptr;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return nullptr;
    const DWORD prot = mbi.Protect & 0xff;
    const bool readable = prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
                          prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE ||
                          prot == PAGE_EXECUTE_WRITECOPY;
    if (!readable) return nullptr;
    Region& slot = g_cache[g_next];
    g_next = (g_next + 1) % kCache;
    slot.begin = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
    slot.end = slot.begin + mbi.RegionSize;
    slot.writable = prot == PAGE_READWRITE || prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READWRITE ||
                    prot == PAGE_EXECUTE_WRITECOPY;
    return &slot;
}

bool Check(const void* p, std::size_t len, bool write) {
    if (p == nullptr || len == 0) return p != nullptr;
    std::uintptr_t at = reinterpret_cast<std::uintptr_t>(p);
    const std::uintptr_t end = at + len;
    if (end < at) return false;
    while (at < end) {
        const Region* r = Lookup(at);
        if (r == nullptr || (write && !r->writable)) return false;
        at = r->end;
    }
    return true;
}

LONG CALLBACK CrashLogger(EXCEPTION_POINTERS* info) {
    static int s_logged = 0;
    const auto* rec = info->ExceptionRecord;
    const auto ip = reinterpret_cast<std::uintptr_t>(rec->ExceptionAddress);
    const DWORD code = rec->ExceptionCode;
    const bool fatal = code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                       code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW ||
                       code == EXCEPTION_PRIV_INSTRUCTION;
    static int s_other = 0;
    if (fatal && InRange(g_self, ip, 1) && s_logged < 8) {
        ++s_logged;
        const auto addr = rec->NumberParameters >= 2 ? rec->ExceptionInformation[1] : 0;
        Log("crash: exception %08lx in GunMetalHFR.asi+%06lx (data %08lx, eip %08lx esp %08lx)",
            static_cast<unsigned long>(code), static_cast<unsigned long>(ip - g_self.begin),
            static_cast<unsigned long>(addr), static_cast<unsigned long>(info->ContextRecord->Eip),
            static_cast<unsigned long>(info->ContextRecord->Esp));
    } else if (fatal && s_other < 4) {
        // Faults elsewhere (game, drivers) are logged too: the game may handle
        // some itself, so these are first-chance reports, not necessarily crashes.
        ++s_other;
        HMODULE mod = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(ip), &mod) && mod != nullptr)
            GetModuleFileNameA(mod, name, MAX_PATH);
        const char* base = name;
        for (const char* q = name; *q; ++q)
            if (*q == '\\' || *q == '/') base = q + 1;
        const auto addr = rec->NumberParameters >= 2 ? rec->ExceptionInformation[1] : 0;
        Log("fault: exception %08lx at %08lx (%s+%06lx, data %08lx, main state %d)", static_cast<unsigned long>(code),
            static_cast<unsigned long>(ip), base,
            static_cast<unsigned long>(mod ? ip - reinterpret_cast<std::uintptr_t>(mod) : 0),
            static_cast<unsigned long>(addr), *reinterpret_cast<const int*>(0x00667b30));
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

Range ModuleRange(HMODULE m) {
    auto* base = reinterpret_cast<const std::uint8_t*>(m);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    return {reinterpret_cast<std::uintptr_t>(base), reinterpret_cast<std::uintptr_t>(base) + nt->OptionalHeader.SizeOfImage};
}

} // namespace

void InitGuard(HMODULE self) {
    auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleA(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        char name[9] = {};
        std::memcpy(name, sec[i].Name, 8);
        const Range r{reinterpret_cast<std::uintptr_t>(base) + sec[i].VirtualAddress,
                      reinterpret_cast<std::uintptr_t>(base) + sec[i].VirtualAddress + sec[i].Misc.VirtualSize};
        if (std::strcmp(name, ".text") == 0) g_text = r;
        else if (std::strcmp(name, ".rdata") == 0) g_rdata = r;
    }
    g_self = ModuleRange(self);
    AddVectoredExceptionHandler(1, &CrashLogger);
    Log("guard: .text %08lx-%08lx .rdata %08lx-%08lx, crash log on", static_cast<unsigned long>(g_text.begin),
        static_cast<unsigned long>(g_text.end), static_cast<unsigned long>(g_rdata.begin),
        static_cast<unsigned long>(g_rdata.end));
}

bool Readable(const void* p, std::size_t len) { return Check(p, len, false); }
bool Writable(void* p, std::size_t len) { return Check(p, len, true); }

bool IsGameCode(const void* p) { return InRange(g_text, reinterpret_cast<std::uintptr_t>(p), 1); }

bool IsGameVtable(const void* vtbl, std::uint32_t slots) {
    const auto v = reinterpret_cast<std::uintptr_t>(vtbl);
    if ((v & 3) != 0 || !InRange(g_rdata, v, slots * 4u)) return false;
    const auto* entries = static_cast<void* const*>(vtbl);
    for (std::uint32_t i = 0; i < slots; ++i)
        if (!IsGameCode(entries[i])) return false;
    return true;
}

void FlushGuardCache() {
    for (Region& r : g_cache) r = Region{};
}

} // namespace gmhfr
