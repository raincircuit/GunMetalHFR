GunMetalHFR 1.0.1
=================

GunMetalHFR is an unofficial 32-bit ASI high-frame-rate fix for the GOG
release of Gun Metal (2002). It lets the game present at modern refresh rates
while the simulation keeps its original step (40 ms / 25 Hz in the GOG
release, read from the game at startup), so gameplay speed does not change.

No original game files are replaced or modified.


WHAT IT DOES
------------

The GOG release runs the engine in its "variableUpdate" mode: menus and the HUD
render at any frame rate, but the world only changes every 40 ms, so the game
looks like it runs at 25 FPS. GunMetalHFR 1.0.1:

- runs the simulation from its own fixed-timestep clock (0..3 ticks per
  presented frame, as the game does);
- interpolates the camera (every viewport, including split-screen) between the
  last two simulation ticks;
- interpolates every scene-graph object (mechs, jets, turrets, weapons,
  buildings) and vehicle shadows the same way;
- interpolates the HUD reticle and the target / lock-on markers, so they stay
  on their targets at the presented rate;
- keeps the jet's boost flame and wing jetstreams attached to the jet (in
  1.0.0 the flame flickered and the jetstreams started ahead of the wings);
- paces presentation to the desktop refresh rate (or a fixed cap), and caps
  the menus, briefings and loading screens, which the game otherwise draws
  uncapped.

Interpolation draws between the latest two simulation states. Measured with a
scripted mouse step, the drawn reticle trails the game's aim point by about
one tick (40 ms), the same as in the original game.

Demo recording and playback keep the game's native fixed mode.


INSTALL (WINDOWS)
-----------------

1. Check the folder containing Gunmetal.exe for an existing winmm.dll. Do not
   overwrite one: it may belong to another mod or ASI loader.
2. With-loader package: copy every file beside Gunmetal.exe. It includes
   winmm.dll (Ultimate ASI Loader, Win32 build) and its license.
   Plugin-only package: copy GunMetalHFR.asi and GunMetalHFR.ini into a folder
   your existing ASI loader scans.
3. Start the game normally.


INSTALL (LINUX: HEROIC / PROTON / WINE)
---------------------------------------

Do steps 1 and 2 above, then make Wine prefer the bundled winmm.dll:

- Heroic: Game settings -> Advanced -> Environment variables, add
      WINEDLLOVERRIDES = winmm=n,b
- Steam (non-Steam game): launch options
      WINEDLLOVERRIDES="winmm=n,b" %command%
- Plain Wine:
      WINEDLLOVERRIDES="winmm=n,b" wine Gunmetal.exe

If GunMetalHFR.log does not appear beside the ASI after a launch, the loader
was not used: check the override first.


SETTINGS
--------

Edit GunMetalHFR.ini. Invalid or unknown entries leave the plugin inactive and
are explained in GunMetalHFR.log.

    presentation_fps = desktop   ; monitor refresh rate (default)
    presentation_fps = 144       ; fixed cap
    presentation_fps = 0         ; no internal limiter (V-Sync / external cap)

Avoid running two frame limiters at the same time.

Each interpolation layer (camera, world, hud, trails) can be switched off for
diagnosis. F10 resets only the presentation timeline; it never changes the
simulation or save state. F11 records about three seconds of per-frame data
into the log for bug reports.


SAFETY
------

- Before patching, every patch site is checked against the expected bytes of
  the GOG executable. If anything does not match, the plugin stays inactive and
  the game runs unmodified.
- The plugin can only write to its declared patch sites; any failure while
  installing rolls back every change.
- A watchdog checks that each simulation tick really advances the game clock
  by one step and falls back to the game's own frame schedule if it does not.


CHANGES
-------

1.0.1  Boost flame and wing jetstreams follow the interpolated jet
       ([interpolation] trails, default on).
1.0.0  First release.


TROUBLESHOOTING
---------------

- GunMetalHFR.log lists every validated patch site and, once per second, the
  presented FPS and the simulation ticks per second (expect about 25).
- A FAIL line for a signature means the executable is not the supported GOG
  build; the plugin then stays inactive and the game runs unmodified.
- If motion stutters with an external limiter, set presentation_fps = 0.


KNOWN LIMITS
------------

- Projectiles, particles and other effects that are not scene-graph nodes
  still move at the simulation rate.
- Controls are still sampled once per simulation tick (25 Hz), as in the
  original game.
- The camera pan at the start of a level can snap instead of moving smoothly.
- Transforming between mech and jet can show pops (the model or weapons jump
  for a frame).
- The intro movies play as in the original game (press Enter to skip).
- Only the GOG Gunmetal.exe has been mapped and tested:
      SHA-256 30063137b3393482c7f1f2a9a2a48f4adcc342bac8f82b4595416b0ce8711ad6
- Tested on Linux through Proton. Native Windows has not been tested.


UNINSTALL
---------

Delete GunMetalHFR.asi, GunMetalHFR.ini, GunMetalHFR.log, GunMetalHFR.prev.log,
GunMetalHFR-README.txt, GunMetalHFR-LICENSE.txt, GunMetalHFR-release.json, and
winmm.dll plus its license files if nothing else uses them.


CREDITS
-------

GunMetalHFR follows the design of PreyHFR (Prey-2006-FPSFix) by slopkhayzo:
    https://github.com/slopkhayzo/Prey-2006-FPSFix
an ASI plugin that keeps the native simulation rate and interpolates
presentation between ticks, with fail-closed compatibility checks, a strict
INI, a pinned Ultimate ASI Loader bundle and release manifests. Thanks for the
template.

Ultimate ASI Loader is by ThirteenAG:
    https://github.com/ThirteenAG/Ultimate-ASI-Loader


LICENSE
-------

GunMetalHFR is distributed under the MIT License (GunMetalHFR-LICENSE.txt).
The with-loader package also contains Ultimate ASI Loader, third-party software
by ThirteenAG (MIT, Ultimate-ASI-Loader-LICENSE.txt). Gun Metal is a trademark
of its respective owners; this project is not affiliated with or endorsed by
them.
