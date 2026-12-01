#include "hook/movies.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/patch.h"

#include <cctype>
#include <cstdint>

// The main loop starts every movie through PlayMovie (FUN_00417670), stores
// its return value in 0x667a44 and, each frame, keeps waiting only while
//     PlayMovie's player time (FUN_004178e0) < [0x667a44]   (unsigned)
// and neither the movie has ended nor a skip key was pressed. Returning 0 for
// the intro files makes that test fail on the next frame, so the game runs its
// own skip path (stop, clean up, advance to the next state) as if a key had
// been pressed. The startup logo movie (CGPlayed_01, Dolby/NVIDIA) is waited
// on by checking only the player's "finished" flag, which is reported as set.
// All other movies (attract loop, story, outro) are untouched.

extern "C" {
std::uint8_t g_gmhfrSkipStartupMovie = 0;
void GmHfr_StartupMovieDone();
}

namespace gmhfr {
namespace {

using PlayMovieFn = std::uint32_t(__cdecl*)(const char* name, std::uint32_t a2, std::uint32_t a3,
                                            std::uint32_t a4, std::uint32_t a5);
const PlayMovieFn kPlayMovieFn = reinterpret_cast<PlayMovieFn>(addr::kPlayMovie);

bool HasPrefix(const char* name, const char* prefix) {
    // Path such as "data\frontend\intro1_ps.wmv": match the file name prefix.
    const char* base = name;
    for (const char* p = name; *p; ++p)
        if (*p == '\\' || *p == '/') base = p + 1;
    for (int i = 0; prefix[i]; ++i)
        if (std::tolower(static_cast<unsigned char>(base[i])) != prefix[i]) return false;
    return true;
}

extern "C" std::uint32_t __cdecl GmHfr_PlayMovie(const char* name, std::uint32_t a2, std::uint32_t a3,
                                                 std::uint32_t a4, std::uint32_t a5) {
    const std::uint32_t ret = reinterpret_cast<std::uint32_t>(__builtin_return_address(0));
    const std::uint32_t end = kPlayMovieFn(name, a2, a3, a4, a5);
    // The logo movie (Dolby/NVIDIA) played by startup state 2; state 3 waits for it.
    g_gmhfrSkipStartupMovie = ret == addr::kLogoMovieCall + 5 && name != nullptr && HasPrefix(name, "cgplayed");
    if (g_gmhfrSkipStartupMovie) Log("movies: skipping %s", name);
    if (name != nullptr && HasPrefix(name, "intro")) {
        Log("movies: skipping %s", name);
        return 0;
    }
    return end;
}

} // namespace

bool InstallIntroSkip() {
    // Startup state 3 waits only for the logo movie's "finished" flag.
    if (!WriteCall(addr::kLogoMovieWait, reinterpret_cast<void*>(&GmHfr_StartupMovieDone), addr::kLogoMovieWaitLen))
        return false;
    for (std::uint32_t va : addr::kPlayMovieCalls)
        if (!RedirectCall(va, reinterpret_cast<const void*>(&GmHfr_PlayMovie))) return false;
    return true;
}

} // namespace gmhfr
