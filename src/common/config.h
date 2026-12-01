#pragma once

#include <string>
#include <utility>
#include <vector>

namespace gmhfr {

struct Config {
    bool patchEnabled = true;
    // -1 = desktop refresh rate, 0 = no internal limiter, else frames per second.
    int presentationFps = -1;
    // 0 = native (the game's maxFrameTime), else milliseconds per tick.
    int simulationMs = 0;
    int maxTicksPerFrame = 3;
    // Frame cap outside gameplay (menus, briefing, loading screens), which the
    // game otherwise renders uncapped. -1 = same as presentation_fps, 0 = off.
    int menuFps = -1;

    bool interpolation = true;
    bool camera = true;
    bool hud = true;
    bool skipIntro = true;
    bool world = true;
    bool animClock = false;
    bool curve = false;
    bool particles = true; // per-particle blend with the presentation alpha (engine's own prev/curr arrays)
    bool effects = false;
    bool trails = true; // engine trails move with their vehicle's interpolated position // experimental whole-effect offset (projectiles); off: artefacts on attached effects
    bool mouseAim = false;          // [aim] mode = mouse
    double aimSensitivity = 0.06;   // degrees per mouse count
    bool aimInvertY = false; // quadratic B-spline over the last three ticks instead of a lerp of two
    double maxDistance = 200.0;
    double maxAngleDegrees = 90.0;

    unsigned int timelineResetVirtualKey = 0x79; // VK_F10, 0 = none
    unsigned int traceVirtualKey = 0x7a;         // VK_F11, 0 = none
    bool healthLog = true;

    // [display]
    bool widescreen = true; // projection aspect = viewport width / height, no letterbox
    bool allModes = true;   // offer every display mode (the game caps the list at 1600x1200)
    double hudScale = -1.0; // -1 = screen height / 768, 0 = off, else this factor
    bool hudSharpText = true; // vector outlines for HUD/menu text and icons
    // [audio]: limiter on the game's mixed sound (the stock mix peaks ~15 dB
    // over full scale, which the sound card output clips: "crunchy" audio).
    bool audioLimiter = true;
    double audioCeilingDb = -1.0;  // limiter ceiling (dBFS)
    double audioReleaseMs = 150.0; // gain recovery time after a peak
    int resolutionWidth = 0; // [display] resolution = WxH: start in this mode (0 = the game's choice)
    int resolutionHeight = 0;
    // Checks that every granted tick advances the game's clock by one step.
    enum class Watchdog { kOff, kLog, kFallback } watchdog = Watchdog::kFallback;

    // [gamevars] "Block.key = value" overrides applied after the game reads
    // its own init.ini/gamevars.ini (names validated against common/gamevars).
    std::vector<std::pair<std::string, std::string>> gameVars;

    // [test] automated runs (tools/run-game.sh). 0 = off.
    int testStartAfterFrames = 0; // front-end frames before the game is started as if "play" was chosen
    int testRunSeconds = 0;       // gameplay seconds before the plugin writes the done marker and quits
    // Scripted front-end key presses: (ms to wait after the previous step, DirectInput key code).
    static constexpr int kTestWaitGameplay = 0x200; // [test] keys step "gameplay"
    struct TestKey {
        int waitMs;
        int code;   // DirectInput key code, 0x100 + n = mouse button n, 0 = mouse movement only
        int holdMs;
        int dx = 0; // mouse counts added per poll while held (mx+N / my-N)
        int dy = 0;
    };
    std::vector<TestKey> testKeys;
    int testScreenshotMs = 0;     // capture the back buffer every N ms (front end and game), 0 = off
    int testScreenshotMax = 40;
    bool testDrawLog = false;     // trace logs every Direct3D draw call (caller, texture, position)
    bool testScanGlobals = false; // trace also diffs the game globals (render-time writes outside the player)
    int testScreenshotFromMs = 0; // start screenshots this many gameplay ms into the mission (0 = from startup)
    int testTraceAtSeconds = 0;
    bool testNative = false;
    bool testDiagProjection = false;
    int testDiagHudAtMs = 0; // log every sprite batch of one gameplay frame at this gameplay time // log renderer projection calls (caller, extents)
    int testDisable = 0;          // bisection: 1 = no driven extrapolation, 2 = no node-cache recompute      // stock game for A/B: no timing/interpolation patches
    bool testFreezeAlpha = false; // negative control: present every frame at the latest tick (25 Hz steps)   // start a trace capture this many gameplay seconds in, 0 = off
};

// Strict parser: unknown sections/keys or malformed values fail with `error`.
// A missing file is an error too (the INI ships next to the ASI).
bool LoadConfig(const std::string& path, Config& config, std::string& error);
bool ParseConfig(const std::string& text, Config& config, std::string& error);
std::string DescribeConfig(const Config& config);

} // namespace gmhfr
