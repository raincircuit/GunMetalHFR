// Logs the game variables after CGame_ReadGameVars and applies [gamevars]
// overrides (see common/gamevars.h for the table of known variables).
#include "hook/gamevars_hook.h"

#include "common/compatibility.h"
#include "common/gamevars.h"
#include "common/log.h"
#include "hook/guard.h"
#include "hook/patch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" void GmHfr_ReadGameVarsStub();

namespace gmhfr {
namespace {

Config g_config;

std::uint8_t* Base(GameVarBase base) {
    auto* game = *reinterpret_cast<std::uint8_t**>(static_cast<std::uintptr_t>(addr::kGameSingleton));
    if (game == nullptr || !Readable(game, 0x8dc)) return nullptr;
    if (base == GameVarBase::kGame) return game;
    auto* fe = *reinterpret_cast<std::uint8_t**>(game + 0x35c);
    return fe != nullptr && Readable(fe, 0x1300) ? fe : nullptr;
}

std::string Describe(const GameVarDef& v, const std::uint8_t* p) {
    char buf[300];
    switch (v.type) {
    case GameVarType::kInt: std::snprintf(buf, sizeof(buf), "%d", *reinterpret_cast<const std::int32_t*>(p)); break;
    case GameVarType::kFloat: std::snprintf(buf, sizeof(buf), "%g", *reinterpret_cast<const float*>(p)); break;
    case GameVarType::kString: {
        std::string s(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), v.capacity - 1));
        std::snprintf(buf, sizeof(buf), "\"%s\"", s.c_str());
        break;
    }
    }
    return buf;
}

// Extras.* come from data\init.ini, everything else from data\gamevars.ini;
// a variable is only written once the file it is bound to has been parsed.
bool FromInitIni(const std::string& name) { return name.compare(0, 7, "Extras.") == 0; }

void ApplyOverrides(const char* when, int file /* 0 init.ini, 1 gamevars.ini, -1 both */) {
    for (const auto& [name, value] : g_config.gameVars) {
        if (file >= 0 && FromInitIni(name) != (file == 0)) continue;
        const GameVarDef* v = FindGameVar(name.c_str());
        std::uint8_t* base = v ? Base(v->base) : nullptr;
        if (base == nullptr) {
            Log("gamevars: cannot apply %s (%s)", name.c_str(), when);
            continue;
        }
        std::uint8_t* p = base + v->offset;
        const std::string before = Describe(*v, p);
        switch (v->type) {
        case GameVarType::kInt: *reinterpret_cast<std::int32_t*>(p) = std::atoi(value.c_str()); break;
        case GameVarType::kFloat: *reinterpret_cast<float*>(p) = static_cast<float>(std::atof(value.c_str())); break;
        case GameVarType::kString:
            std::memset(p, 0, v->capacity);
            std::memcpy(p, value.data(), value.size() < v->capacity ? value.size() : v->capacity - 1);
            break;
        }
        const std::string after = Describe(*v, p);
        if (after != before) Log("gamevars: override %s: %s -> %s (%s)", name.c_str(), before.c_str(), after.c_str(), when);
    }
}

using IniLoadFn = std::uint32_t(__attribute__((thiscall))*)(void* ini, const char* path);
const IniLoadFn kIniLoadFn = reinterpret_cast<IniLoadFn>(addr::kIniLoad);

} // namespace
} // namespace gmhfr

using namespace gmhfr;

// Each game INI is parsed into variables bound just before; overriding right
// after the parse makes the game itself act on the new values.
extern "C" std::uint32_t __attribute__((thiscall)) GmHfr_IniLoad(void* ini, const char* path) {
    const std::uint32_t ok = kIniLoadFn(ini, path);
    const bool init = path != nullptr && std::strstr(path, "init.ini") != nullptr;
    ApplyOverrides(path != nullptr ? path : "?", init ? 0 : 1);
    return ok;
}

extern "C" void __cdecl GmHfr_AfterGameVars() {
    std::size_t count = 0;
    const GameVarDef* vars = GameVars(count);
    std::string line = "gamevars:";
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* base = Base(vars[i].base);
        line += " ";
        line += vars[i].name;
        line += "=";
        line += base ? Describe(vars[i], base + vars[i].offset) : "?";
    }
    for (std::size_t at = 0; at < line.size(); at += 900) Log("%s", line.substr(at, 900).c_str());
    ApplyOverrides("after ReadGameVars", -1);
}

namespace gmhfr {

bool InstallGameVars(const Config& config) {
    g_config = config;
    if (!config.gameVars.empty())
        for (std::uint32_t va : addr::kIniLoadCalls)
            if (!RedirectCall(va, reinterpret_cast<const void*>(&GmHfr_IniLoad))) return false;
    return RedirectCall(addr::kReadGameVarsCall, reinterpret_cast<const void*>(&GmHfr_ReadGameVarsStub));
}

} // namespace gmhfr
