#include "common/config.h"

#ifndef GMHFR_RELEASE
#include "common/gamevars.h"
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace gmhfr {
namespace {

std::string Trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ParseBool(const std::string& v, bool& out) {
    if (v == "true" || v == "1" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "false" || v == "0" || v == "no" || v == "off") { out = false; return true; }
    return false;
}

bool ParseInt(const std::string& v, long lo, long hi, int& out) {
    if (v.empty()) return false;
    char* end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || n < lo || n > hi) return false;
    out = static_cast<int>(n);
    return true;
}

bool ParseDouble(const std::string& v, double lo, double hi, double& out) {
    if (v.empty()) return false;
    char* end = nullptr;
    const double n = std::strtod(v.c_str(), &end);
    if (end == nullptr || *end != '\0' || !(n >= lo && n <= hi)) return false;
    out = n;
    return true;
}

bool ParseKey(const std::string& v, unsigned int& out) {
    if (v == "none") { out = 0; return true; }
    if (v.size() >= 2 && v[0] == 'f') {
        int n = 0;
        if (ParseInt(v.substr(1), 1, 24, n)) { out = 0x70u + static_cast<unsigned>(n - 1); return true; }
    }
    return false;
}

} // namespace

#ifdef GMHFR_RELEASE
namespace {
// Keys of the features compiled into the release build. Anything else is unknown, which
// keeps the plugin inactive (same rule as for typos).
bool ReleaseKeyAllowed(const std::string& section, const std::string& key) {
    if (section == "patch")
        return key == "enabled" || key == "presentation_fps" || key == "simulation_ms" || key == "menu_fps" ||
               key == "max_ticks_per_frame";
    if (section == "interpolation")
        return key == "enabled" || key == "camera" || key == "world" || key == "hud" || key == "trails" ||
               key == "max_distance" || key == "max_angle";
    return true; // [diagnostics] (and [test] in the test build) are shipped whole
}

// Options of features that are not in the release build keep their tested "off" values.
void ApplyReleaseDefaults(Config& c) {
    c.skipIntro = false;
    c.animClock = false;
    c.curve = false;
    c.effects = false;
    c.particles = false;
    c.mouseAim = false;
    c.widescreen = false;
    c.allModes = false;
    c.hudScale = 0.0;
    c.hudSharpText = false;
    c.resolutionWidth = 0;
    c.resolutionHeight = 0;
    c.audioLimiter = false;
    c.gameVars.clear();
}
} // namespace
#endif

bool ParseConfig(const std::string& text, Config& c, std::string& error) {
    std::istringstream in(text);
    std::string line, section;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        const auto comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.erase(comment);
        line = Trim(line);
        if (line.empty()) continue;
        auto fail = [&](const std::string& why) {
            error = "line " + std::to_string(lineNo) + ": " + why;
            return false;
        };
        if (line.front() == '[') {
            if (line.back() != ']') return fail("malformed section header");
            section = Lower(Trim(line.substr(1, line.size() - 2)));
#ifdef GMHFR_RELEASE
            // Release build: only the shipped features (core timing, camera, world, HUD).
            if (section != "patch" && section != "interpolation" && section != "diagnostics"
#ifdef GMHFR_RELEASE_TEST
                && section != "test"
#endif
            )
                return fail("unknown section [" + section + "]");
#else
            if (section != "patch" && section != "interpolation" && section != "diagnostics" &&
                section != "aim" && section != "gamevars" && section != "test" && section != "display" &&
                section != "audio")
                return fail("unknown section [" + section + "]");
#endif
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) return fail("expected key = value");
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string rawValue = Trim(line.substr(eq + 1));
        const std::string value = Lower(rawValue);
        if (section.empty()) return fail("key outside of a section");
        bool ok = false;
#ifdef GMHFR_RELEASE
        if (!ReleaseKeyAllowed(section, key)) return fail("unknown key " + key);
#else
        if (section == "gamevars") {
            const GameVarDef* var = FindGameVar(key.c_str());
            if (var == nullptr) return fail("unknown game variable " + key);
            if (var->type == GameVarType::kString) {
                ok = !rawValue.empty() && rawValue.size() < var->capacity;
            } else if (var->type == GameVarType::kFloat) {
                double d = 0.0;
                ok = ParseDouble(value, -1.0e9, 1.0e9, d);
            } else {
                int n = 0;
                ok = ParseInt(value, -1000000000L, 1000000000L, n);
            }
            if (!ok) return fail("invalid value '" + rawValue + "' for " + key);
            c.gameVars.emplace_back(var->name, rawValue);
            continue;
        }
#endif
        if (section == "patch") {
            if (key == "enabled") ok = ParseBool(value, c.patchEnabled);
            else if (key == "presentation_fps") {
                if (value == "desktop") { c.presentationFps = -1; ok = true; }
                else if (value == "0") { c.presentationFps = 0; ok = true; }
                else ok = ParseInt(value, 30, 1000, c.presentationFps);
            } else if (key == "simulation_ms") {
                if (value == "native") { c.simulationMs = 0; ok = true; }
                else ok = ParseInt(value, 5, 100, c.simulationMs);
            } else if (key == "menu_fps") {
                if (value == "same") { c.menuFps = -1; ok = true; }
                else if (value == "0") { c.menuFps = 0; ok = true; }
                else ok = ParseInt(value, 10, 1000, c.menuFps);
            } else if (key == "skip_intro") ok = ParseBool(value, c.skipIntro);
            else if (key == "max_ticks_per_frame") ok = ParseInt(value, 1, 10, c.maxTicksPerFrame);
            else return fail("unknown key " + key);
        } else if (section == "interpolation") {
            if (key == "enabled") ok = ParseBool(value, c.interpolation);
            else if (key == "camera") ok = ParseBool(value, c.camera);
            else if (key == "hud") ok = ParseBool(value, c.hud);
            else if (key == "world") ok = ParseBool(value, c.world);
            else if (key == "anim_clock") ok = ParseBool(value, c.animClock);
            else if (key == "curve") ok = ParseBool(value, c.curve);
            else if (key == "effects") ok = ParseBool(value, c.effects);
            else if (key == "particles") ok = ParseBool(value, c.particles);
            else if (key == "trails") ok = ParseBool(value, c.trails);
            else if (key == "max_distance") ok = ParseDouble(value, 0.0, 1.0e6, c.maxDistance);
            else if (key == "max_angle") ok = ParseDouble(value, 0.0, 180.0, c.maxAngleDegrees);
            else return fail("unknown key " + key);
#ifndef GMHFR_RELEASE
        } else if (section == "display") {
            if (key == "widescreen") ok = ParseBool(value, c.widescreen);
            else if (key == "all_modes") ok = ParseBool(value, c.allModes);
            else if (key == "resolution") {
                if (value == "game") { c.resolutionWidth = c.resolutionHeight = 0; ok = true; }
                else {
                    const auto x = value.find('x');
                    ok = x != std::string::npos && ParseInt(value.substr(0, x), 320, 16384, c.resolutionWidth) &&
                         ParseInt(value.substr(x + 1), 200, 16384, c.resolutionHeight);
                }
            } else if (key == "sharp_hud") {
                ok = ParseBool(value, c.hudSharpText);
            } else if (key == "hud_scale") {
                if (value == "auto") { c.hudScale = -1.0; ok = true; }
                else if (value == "off" || value == "0") { c.hudScale = 0.0; ok = true; }
                else ok = ParseDouble(value, 0.25, 8.0, c.hudScale);
            }
            else return fail("unknown key " + key);
        } else if (section == "audio") {
            if (key == "limiter") ok = ParseBool(value, c.audioLimiter);
            else if (key == "ceiling_db") ok = ParseDouble(value, -24.0, 0.0, c.audioCeilingDb);
            else if (key == "release_ms") ok = ParseDouble(value, 5.0, 2000.0, c.audioReleaseMs);
            else return fail("unknown key " + key);
#endif
        } else if (section == "test") {
            if (key == "start_after_frames") ok = ParseInt(value, 0, 100000, c.testStartAfterFrames);
            else if (key == "run_seconds") ok = ParseInt(value, 0, 3600, c.testRunSeconds);
            else if (key == "screenshot_ms") ok = ParseInt(value, 0, 600000, c.testScreenshotMs);
            else if (key == "screenshot_max") ok = ParseInt(value, 1, 1000, c.testScreenshotMax);
            else if (key == "scan_globals") ok = ParseBool(value, c.testScanGlobals);
            else if (key == "draw_log") ok = ParseBool(value, c.testDrawLog);
            else if (key == "screenshot_from_s") {
                int sec = 0;
                ok = ParseInt(value, 0, 3600, sec);
                c.testScreenshotFromMs = sec * 1000;
            }
            else if (key == "trace_at_s") ok = ParseInt(value, 0, 3600, c.testTraceAtSeconds);
            else if (key == "freeze_alpha") ok = ParseBool(value, c.testFreezeAlpha);
            else if (key == "native") ok = ParseBool(value, c.testNative);
            else if (key == "diag_projection") ok = ParseBool(value, c.testDiagProjection);
            else if (key == "diag_hud_ms") ok = ParseInt(value, 0, 3600000, c.testDiagHudAtMs);
            else if (key == "disable") ok = ParseInt(value, 0, 255, c.testDisable);
            else if (key == "keys") {
                // "wait:key[:hold], ..." (ms) with key = gameplay (no input: waits until the
                // game is in gameplay, later waits count from there) | return|escape|up|down|left|right|space|tab|w|a|s|d|
                // lctrl|lshift|0xNN, lmb|rmb (mouse buttons) or mx+N|mx-N|my+N|my-N (mouse counts per poll)
                static const std::pair<const char*, int> kNames[] = {
                    {"return", 0x1c}, {"escape", 0x01}, {"up", 0xc8}, {"down", 0xd0}, {"left", 0xcb},
                    {"right", 0xcd}, {"space", 0x39}, {"tab", 0x0f}, {"w", 0x11}, {"a", 0x1e}, {"s", 0x1f},
                    {"d", 0x20}, {"lctrl", 0x1d}, {"lshift", 0x2a}, {"lmb", 0x100}, {"rmb", 0x101},
                    {"gameplay", Config::kTestWaitGameplay}};
                c.testKeys.clear();
                ok = true;
                std::stringstream items(value);
                std::string item;
                while (ok && std::getline(items, item, ',')) {
                    item = Trim(item);
                    const auto colon = item.find(':');
                    int wait = 0, code = -1;
                    if (colon == std::string::npos || !ParseInt(Trim(item.substr(0, colon)), 0, 100000, wait)) {
                        ok = false;
                        break;
                    }
                    std::string name = Trim(item.substr(colon + 1));
                    int hold = 150;
                    const auto colon2 = name.find(':');
                    if (colon2 != std::string::npos) {
                        if (!ParseInt(Trim(name.substr(colon2 + 1)), 1, 600000, hold)) {
                            ok = false;
                            break;
                        }
                        name = Trim(name.substr(0, colon2));
                    }
                    for (const auto& [n, k] : kNames)
                        if (name == n) code = k;
                    int dx = 0, dy = 0;
                    if (code < 0 && name.size() > 3 && name[0] == 'm' && (name[1] == 'x' || name[1] == 'y') &&
                        (name[2] == '+' || name[2] == '-')) {
                        int n = 0;
                        if (ParseInt(name.substr(3), 1, 10000, n)) {
                            (name[1] == 'x' ? dx : dy) = name[2] == '-' ? -n : n;
                            code = 0;
                        }
                    }
                    if (code < 0 && name.size() > 2 && name[0] == '0' && name[1] == 'x') {
                        char* end = nullptr;
                        const long v = std::strtol(name.c_str() + 2, &end, 16);
                        if (end && *end == 0 && v > 0 && v < 256) code = static_cast<int>(v);
                    }
                    if (code < 0) ok = false;
                    else c.testKeys.push_back({wait, code, hold, dx, dy});
                }
            }
            else return fail("unknown key " + key);
#ifndef GMHFR_RELEASE
        } else if (section == "aim") {
            if (key == "mode") {
                if (value == "original") { c.mouseAim = false; ok = true; }
                else if (value == "mouse") { c.mouseAim = true; ok = true; }
            } else if (key == "sensitivity") ok = ParseDouble(value, 0.001, 2.0, c.aimSensitivity);
            else if (key == "invert_y") ok = ParseBool(value, c.aimInvertY);
            else return fail("unknown key " + key);
#endif
        } else { // diagnostics
            if (key == "timeline_reset_key") ok = ParseKey(value, c.timelineResetVirtualKey);
            else if (key == "trace_key") ok = ParseKey(value, c.traceVirtualKey);
            else if (key == "health_log") ok = ParseBool(value, c.healthLog);
            else if (key == "watchdog") {
                ok = true;
                if (value == "fallback") c.watchdog = Config::Watchdog::kFallback;
                else if (value == "log") c.watchdog = Config::Watchdog::kLog;
                else if (value == "off") c.watchdog = Config::Watchdog::kOff;
                else ok = false;
            }
            else return fail("unknown key " + key);
        }
        if (!ok) return fail("invalid value '" + value + "' for " + key);
    }
    return true;
}

#ifndef GMHFR_RELEASE
namespace {
// [display] all_modes is the game's own Extras.AllModes (init.ini); an explicit
// [gamevars] entry wins.
void ApplyDisplayDefaults(Config& c) {
    if (!c.allModes) return;
    for (const auto& [name, value] : c.gameVars)
        if (name == "Extras.AllModes") return;
    c.gameVars.emplace_back("Extras.AllModes", "1");
}
} // namespace
#endif

bool LoadConfig(const std::string& path, Config& config, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open " + path;
        return false;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    if (!ParseConfig(buffer.str(), config, error)) return false;
#ifdef GMHFR_RELEASE
    ApplyReleaseDefaults(config);
#else
    ApplyDisplayDefaults(config);
#endif
    return true;
}

std::string DescribeConfig(const Config& c) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "enabled=%d fps=%s%d sim_ms=%s%d max_ticks=%d interp=%d camera=%d world=%d hud=%d "
        "anim_clock=%d curve=%d max_distance=%.1f max_angle=%.1f reset_vk=0x%02x health=%d skip_intro=%d aim=%s sens=%.3f "
        "watchdog=%s",
        c.patchEnabled, c.presentationFps < 0 ? "desktop:" : "", c.presentationFps,
        c.simulationMs == 0 ? "native:" : "", c.simulationMs, c.maxTicksPerFrame,
        c.interpolation, c.camera, c.world, c.hud, c.animClock, c.curve, c.maxDistance, c.maxAngleDegrees,
        c.timelineResetVirtualKey, c.healthLog, c.skipIntro, c.mouseAim ? "mouse" : "original", c.aimSensitivity,
        c.watchdog == Config::Watchdog::kFallback ? "fallback" : c.watchdog == Config::Watchdog::kLog ? "log" : "off");
    return buf;
}

} // namespace gmhfr
