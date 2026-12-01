# GunMetalHFR

> [!WARNING]
> This patch has been almost entirely generated using AI. It has been tested on
> Linux through Proton; native Windows has not been tested.
> If you run into problems, please open an Issue and attach `GunMetalHFR.log`.

GunMetalHFR is an experimental high-frame-rate presentation fix for the GOG
release of *Gun Metal* (2002). It keeps the original 40 ms (25 Hz) simulation
while allowing higher presentation rates, then interpolates the camera, the
scene-graph objects (mechs, jets, turrets, weapons, buildings, vehicle shadows),
the jet's engine trails, and the HUD reticle and target markers between
simulation ticks.

The patch is a 32-bit ASI plugin loaded in-process by a standard external ASI
loader. It does not replace or modify `Gunmetal.exe`, the `.pck` archives,
saves, or other retail files. The repository and release packages contain no
game files: you must supply your own legally acquired copy of *Gun Metal*.

> [!IMPORTANT]
> This is an unofficial runtime patch. Back up saves, test conservatively, and
> expect incompatibilities with overlays, ReShade, or other injectors until
> those combinations have been validated.

## Compatible game builds

Compatibility is determined from the code the enabled features actually patch,
not from a whole-file SHA-256 allowlist. Before writing anything, the ASI checks
every patch site against the expected bytes of the GOG executable. The core
timing patch is required; each interpolation layer (camera, world, HUD) is
enabled only when all of its own sites match. If the core sites do not match,
the plugin stays inert and the game runs unmodified. Any failure while
installing rolls back every change the plugin made, and it can only write to
its declared patch sites.

The fully tested baseline is:

| File | SHA-256 |
| --- | --- |
| `Gunmetal.exe` (GOG) | `30063137B3393482C7F1F2A9A2A48F4ADCC342BAC8F82B4595416B0CE8711AD6` |

The log records whether the running executable is this baseline. An executable
with a different hash can be accepted when every patch site still matches; this
is a safety check, not a claim that such a build was tested in gameplay.

## Current status

Version `1.0.1` keeps the jet's boost flame and wing jetstreams attached to the
interpolated jet. In 1.0.0 the trails were drawn at the jet's latest simulation
position, ahead of the interpolated model: the boost flame flickered between
the front and the back of the jet, and the jetstreams started ahead of the
wings. Short trails (engine flames) now move with the jet's full interpolated
transform; long trails (wing jetstreams) only move their newest point, so the
rest of the ribbon stays where it was laid down. Controlled by
`[interpolation] trails`, enabled by default.

Version `1.0.0` was the first release:

- a fixed-timestep simulation clock (0..3 ticks per presented frame, as the
  game's own variable-update mode does), with a watchdog that falls back to the
  game's frame schedule if a tick does not advance the game clock by one step;
- camera interpolation for every viewport, including split-screen;
- scene-graph object and vehicle-shadow interpolation;
- HUD reticle and target / lock-on marker interpolation;
- presentation pacing at the desktop refresh rate (or a fixed cap), plus a cap
  for menus, briefings and loading screens, which the game otherwise draws
  uncapped.

Interpolation draws between the latest two authoritative simulation states;
the drawn picture trails the simulation by up to one tick (40 ms), as in the
original game. Demo recording and playback keep the game's native fixed mode.

Features still in development (intro skip, widescreen HUD, HUD scaling, effects
and particle smoothing, mouse aim, audio limiter, game variable overrides) are
compiled out of the release build.

Known limits:

- The GOG executable listed above is the only mapped and tested build.
- Projectiles, particles and other effects that are not scene-graph nodes still
  move at the simulation rate.
- Controls are still sampled once per simulation tick (25 Hz), as in the
  original game.
- The camera pan at the start of a level can snap instead of moving smoothly.
- Transforming between mech and jet can show pops (the model or weapons jump
  for a frame).
- The intro movies play as in the original game (press Enter to skip).
- Overlays, ReShade, and other injectors are not validated.

## Building from source

Requirements:

- Linux (or any host with a MinGW-w64 cross toolchain)
- MinGW-w64 **i686** compilers (`i686-w64-mingw32-gcc`, `-g++`)
- CMake 3.21 or newer
- Ninja (recommended)
- Python 3.9 or newer (release packaging)

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake
cmake --build build-release
```

This creates the install folder `build-release/release/` and, in
`build-release/dist/`, the plugin-only `GunMetalHFR-1.0.1-plugin-only.zip`,
the `GunMetalHFR-1.0.1-with-loader.zip` bundle with the pinned Ultimate ASI
Loader v9.7.4 (as `winmm.dll`, with its upstream license and provenance), and
`SHA256SUMS.txt`. Both zips contain `GunMetalHFR-release.json` with the SHA-256
of every file. The build is reproducible: the same sources and toolchain give
byte-identical files. It does not download dependencies.

`-DGMHFR_RELEASE=OFF` builds the development version with the unreleased
features; it reads the root `GunMetalHFR.ini`.

The host-side compatibility test checks every declared patch site against your
own copy of the GOG executable (native compiler):

```sh
cmake -S . -B build-host -G Ninja -DGMHFR_BUILD_HOST_TESTS=ON \
      -DGMHFR_TEST_EXE=/path/to/Gunmetal.exe
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

The build itself never needs the retail game files.

## Running

Two release forms are supported:

- The convenience bundle contains `GunMetalHFR.asi`, `GunMetalHFR.ini` and the
  pinned Win32 Ultimate ASI Loader as `winmm.dll`. If the game directory has no
  existing `winmm.dll`, extract the bundle beside `Gunmetal.exe`.
- The plugin-only archive contains no proxy loader. Use it when an installed
  32-bit ASI loader already loads `.asi` files from the game directory.

Never overwrite an existing `winmm.dll` blindly: it may belong to another mod or
loader. Then launch the game normally; there is no launcher executable.

On Linux (Proton / Wine), Wine must prefer the bundled `winmm.dll`:

- Heroic: Game settings → Advanced → Environment variables, add
  `WINEDLLOVERRIDES` = `winmm=n,b`
- Steam (non-Steam game): launch options `WINEDLLOVERRIDES="winmm=n,b" %command%`
- Plain Wine: `WINEDLLOVERRIDES="winmm=n,b" wine Gunmetal.exe`

If `GunMetalHFR.log` does not appear beside the ASI after a launch, the loader
was not used: check the override first.

The supplied INI detects the primary monitor's current refresh rate for its
presentation cap. To choose a fixed cap, edit `GunMetalHFR.ini` and replace
`presentation_fps = desktop` with a value such as `presentation_fps = 144`.
Set `presentation_fps = 0` if V-Sync or an external limiter owns pacing; avoid
running two active limiters. Every interpolation layer (`camera`, `world`,
`hud`, `trails`) has an independent diagnostic toggle. Invalid settings are
reported to the log and leave the patch inactive.

`GunMetalHFR.log` is written beside `GunMetalHFR.asi`. Include it when
reporting an issue. It lists every validated patch site and, once per second,
the presented FPS and simulation ticks per second (expect about 25). For a
repeatable interpolation problem, press `F11` (`diagnostics.trace_key`) to
record about three seconds of per-frame camera and object data into the log.

`F10` (`diagnostics.timeline_reset_key`) provides a manual, presentation-only
timeline reset; it accepts `F1` through `F24` and can be disabled with `none`.
Pressing it does not alter the simulation or save state.

To remove a packaged copy, close the game and delete `GunMetalHFR.asi`,
`GunMetalHFR.ini`, `GunMetalHFR.log`, `GunMetalHFR-README.txt`,
`GunMetalHFR-LICENSE.txt`, and `GunMetalHFR-release.json`. Loader-bundle files
such as `winmm.dll` are shared third-party infrastructure; remove them
separately only after checking that no other ASI plugin depends on them.

## Repository layout

- `src/common`: strict INI configuration, patch-site signatures and the
  compatibility checks.
- `src/hook`: ASI bootstrap, timing patch, presentation pacing, and the camera,
  world, trail and HUD interpolation hooks (plus unreleased development
  features, compiled out of release builds).
- `src/compat_test`: host-side test of every declared patch site against a
  personally owned `Gunmetal.exe`.
- `cmake`: the MinGW i686 toolchain file.
- `packaging`: release INI and the plain-text README included in binary
  releases.
- `tools`: release packaging (`package.py`).
- `vendor/ultimate-asi-loader`: pinned optional loader binary, provenance, and
  upstream MIT license used only by the convenience bundle.
- `GunMetalHFR.ini`: development-build configuration.

No retail binaries, game archives, decompilations, captures, or downloaded
reference projects belong in this repository.

## Contributing

Keep changes fail-closed and specific to the verified layout. Do not submit
copyrighted game assets or binaries. When adding a patch site, declare it with
a signature in the compatibility table rather than writing to an unguarded
fixed address, and verify clean rollback as well as high-rate behavior.

## Credits

GunMetalHFR follows the design of
[PreyHFR (Prey-2006-FPSFix)](https://github.com/slopkhayzo/Prey-2006-FPSFix) by
[slopkhayzo](https://github.com/slopkhayzo): an ASI plugin that keeps the native
simulation rate and interpolates presentation between ticks, with fail-closed
compatibility checks, a strict INI, a pinned Ultimate ASI Loader bundle, release
manifests, and this README's structure. Thanks for the template.

Ultimate ASI Loader is by [ThirteenAG](https://github.com/ThirteenAG/Ultimate-ASI-Loader).

## License

GunMetalHFR is available under the MIT License. The license is included with
both the source tree and release package.

*Gun Metal* is a trademark of its respective owners. This project is unofficial
and is not affiliated with or endorsed by the game's developer or publishers,
or by GOG.
