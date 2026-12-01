#pragma once

#include <cstddef>
#include <cstdint>

namespace gmhfr {

// Game variables read by CGame_ReadGameVars (0x457b50) from data\init.ini and
// the packed data\gamevars.ini, with the field each one is bound to. After the
// game has read them the plugin logs them and applies [gamevars] overrides.
enum class GameVarBase : std::uint8_t {
    kGame,    // CGame (global 0x72ec70)
    kFeLink,  // front-end settings object, CGame+0x35c
};
enum class GameVarType : std::uint8_t { kInt, kFloat, kString };

struct GameVarDef {
    const char* name; // "Block.key"
    GameVarBase base;
    std::uint32_t offset;
    GameVarType type;
    std::uint32_t capacity; // strings: buffer size including the terminator
};

const GameVarDef* GameVars(std::size_t& count);
// Case-insensitive lookup by "Block.key".
const GameVarDef* FindGameVar(const char* name);

} // namespace gmhfr
