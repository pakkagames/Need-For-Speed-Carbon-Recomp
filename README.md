# NFS Carbon recomp (work in progress)

This is a static recompilation project for **Need for Speed: Carbon (Xbox 360, USA)**. It uses
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp), which turns the game's PowerPC code into C++ that can be
compiled for Windows (x86-64).

**This repository has no game data and no recompiled game code.** You have to provide your own copy of the
game. `.gitignore` keeps `private/`, `game/`, `ppc/` and any `.iso`, `.xex` or `.xexp` file out of Git.

## Layout

| Path | What it is |
|---|---|
| `tools/XenonRecomp` | The recompiler (a git submodule) |
| `config/nfsc.toml` | The recompiler config for this game |
| `scripts/extract.ps1` | Extracts the ISO and copies `default.xex` into `private/` |
| `scripts/find_addresses.cpp` | Finds the register helper addresses for `nfsc.toml` (already filled in for the USA release) |
| `config/nfsc_switch_tables.toml` | Jump tables found by XenonAnalyse (753) |
| `patches/xenonrecomp-nfsc.patch` | Adds 29 PowerPC instructions this game uses that XenonRecomp doesn't support yet |
| `scripts/apply_patches.sh` | Applies the patches to the submodule (safe to run more than once) |
| `scripts/fix_switch_functions.py` | Fixes function sizes so every jump table stays inside its function |
| `runtime/` | The Windows runtime: guest memory, XEX loading, data imports, entry point |
| `runtime/kernel/` | Real implementations of system imports: memory, threads, sync, files, timing, silent audio |
| `runtime/gen_import_stubs.py` | Generates logging stubs for every import not yet in `runtime/kernel/` |
| `CMakeLists.txt` | Builds the recompiled code and the runtime into `nfsc.exe` |
| `.github/workflows/build.yml` | Builds the tools and runtime on Windows and Linux on every push, against stand-in game code |
| `ci/make_standin_ppc.py` | Writes that stand-in `ppc/` (no game code) |
| `tests/` | Instruction tests for the patch (32 pass) |
| `docs/imports.md` | The 355 system imports the game calls, grouped by area |
| `private/` | Your `default.xex` (not committed) |
| `ppc/` | The generated C++ (not committed) |

## Steps

1. **Clone the repo:** `git clone --recursive <this repo>`
2. **Extract the game.** Get [extract-xiso](https://github.com/XboxDev/extract-xiso/releases), then run:
   `.\scripts\extract.ps1 -Iso "path\to\Need for Speed - Carbon (USA) (En,Es).iso"`
3. **Patch and build the tools.** Run `sh scripts/apply_patches.sh` (on Windows, use Git Bash), then use clang 18 or newer and run:
   `cmake -S tools/XenonRecomp -B tools/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`
   then `ninja -C tools/build`
4. **Addresses and jump tables** are already in `config/` for the USA release. To redo them for another release,
   build `scripts/find_addresses.cpp` against XenonUtils and run it on `default.xex`, then run
   `XenonAnalyse private/default.xex config/nfsc_switch_tables.toml`.
5. **Recompile:** `XenonRecomp config/nfsc.toml tools/XenonRecomp/XenonUtils/ppc_context.h`. The C++ goes to `ppc/`.
6. **Build the game.** From a Visual Studio developer prompt, with clang-cl:
   `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl`
   then `ninja -C build nfsc`. It's a lot of generated code, so expect the first build to take a while.
   If you see `STL1000: Unexpected compiler version`, your clang-cl is older than Visual Studio's C++ library
   expects. Use the clang-cl that comes with Visual Studio (Visual Studio Installer, "C++ Clang tools for
   Windows"), which is at `%VCINSTALLDIR%Tools\Llvm\x64\bin\clang-cl.exe`.
7. **Run it:** `build\nfsc.exe "<extracted game folder>\default.xex"`. Point it at the `default.xex` inside the
   extracted game folder, because that's where it reads `NFS\` and `Movies\` from (or set `NFSC_GAME_DIR`).
   Anything the game writes goes to `nfsc-data\` next to the game folder (or `NFSC_DATA_DIR`). It logs every
   system function it reaches that isn't implemented yet.
8. **Tests (optional):** `cmake -S tests -B build/tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`
   then `ninja -C build/tests run_insn_tests`.

## Playing

Once a build has finished, double-click `nfsc-play.bat` (copy it from `scripts/` into the folder that
holds `nfsc-build.ps1`). It starts the last build with no test script and no time limit; close the
window to quit. The log goes to `nfsc-play.log`. Don't drop a new `nfsc-src.zip` in while playing,
because the build would try to replace the running `nfsc.exe`.

Controls: an Xbox controller (XInput) works as it is. Keyboard:

| Key | Button |
| --- | --- |
| W / S | accelerate / brake (triggers) |
| A / D | steer (left stick) |
| Arrow keys | d-pad (menus) |
| Space | A (accept) |
| Ctrl | B (back) |
| X, Y | X, Y |
| Q / E | LB / RB |
| Enter | Start (pause) |
| Esc or Backspace | Back |
| I / J / K / L | right stick (camera) |
| F12 (or LB + Y on a controller) | save a photo |

Photos: F12, or holding LB and pressing Y, saves the frame on screen to the game folder's `Photos` as a PNG. The game's
own photo-mode "Take Photo" (Y) only uploads to NeedforSpeed.com, which needs Xbox Live, so offline it
shows a message that points to F12 / LB + Y.

Saves (career aliases) are folders in `nfsc-data/content/00000001/`. The game finds them at start.

Settings (environment variables, or lines in `run-env.txt` for test runs):
- `NFSC_GPU=software`: the old software renderer instead of Direct3D 12.
- `NFSC_AUDIO=0`: no sound. `NFSC_AUDIO_CONCEAL=0`: don't paper over the mixer's late (silent) frames.
- `NFSC_ALIAS=Name`: the name the console keyboard answers with (the career alias screen has its own keyboard).
- `NFSC_READBACK_RESOLVE=full|fast|none`: whether Xenia copies rendered images back to game memory (default
  `none`; `full` costs about 10 fps in free roam). Try `full` if something that shows a captured image looks wrong.
- `NFSC_WPTR_SPIN_US=3000`: how long the GPU kick watcher polls without sleeping (0 = always sleep; lower CPU use,
  lower frame rate).
- `NFSC_TEXT_PATCH=0`: keep the console's wording ("don't turn off your Xbox 360 console") in save messages.
- `NFSC_XNADDR=hex`: the network state the game sees (default none, so it doesn't try Xbox Live).

Graphics settings: **Options > Video**, then **X (Advanced)** (or F10 anywhere) opens *VIDEO ADVANCED*:
resolution (720p / 1440p / 2160p; 1440p holds 60 fps on an RTX 4060 Ti, 2160p about 38), texture filtering (anisotropic up to 16x), anti-aliasing (FXAA, FXAA high), frame-rate cap (30/60),
fullscreen or windowed (also Alt + Enter), and smooth or sharp scaling. They're saved in
`nfsc-data/settings.ini`; resolution and texture filtering apply the next time the game starts.

Cutscenes (WMV videos) play at 30 fps like the console; the game goes back to 60 fps afterwards
(`NFSC_MOVIE_FPS=0` keeps 60 throughout). `nfsc-play-30fps.bat` runs the whole game at 30 fps.

## Current status

- **Playable.** Boot, menus, career (alias creation, saving, loading, the prologue, the safehouse, free roam),
  quick race (every offline event type: circuit, sprint, speedtrap, drift, canyon), the Challenge Series.
  Pursuit Tag and Pursuit Knockout need Xbox Live and aren't available.
- **Graphics:** Xenia's Direct3D 12 GPU code (`third_party/xenia-gpu`), shader cache in `nfsc-data/shader-cache`.
  Races hold about 60 fps; free roam 55-60 on the test PC.
- **Audio:** XMA decoded with FFmpeg (a one-stream build, `scripts/build-ffmpeg-xma.sh`), XAudio frames mixed
  down from 5.1 and played through WASAPI. A few short dropouts in free roam are concealed.
- **Stability:** 35-minute race loops and 30-minute free-roam runs without a crash; memory settles at about
  1.6 GB and then grows about 1 MB a minute (the graphics driver).
- **Builds:** clang-cl on Windows with `scripts/nfsc-build.ps1`; `scripts/nfsc-watch.ps1` rebuilds and reruns
  whenever `nfsc-src.zip` changes. The recompiled code is built with AVX and flush-to-zero (`NFSC_AVX`,
  `NFSC_FLUSH_DENORMALS` in CMake). The GitHub workflow only runs by hand.
- **Details, findings and the debugging switches:** `docs/HANDOFF.md`.
- **Runtime notes:**
  - `ctx.fpscr.csr` must start from the host's float mode. At zero, the first vector instruction unmasks every
    float exception.
  - Recompiled `mftb` reads the host timestamp counter, so `KeQueryPerformanceFrequency` reports the host's rate
    (measured at startup), not the console's 50 MHz.
  - Dispatcher objects (events, semaphores, threads, timers) keep their state in the game's own memory, in the
    DISPATCHER_HEADER, so objects the game initialises itself work too.
  - Physical memory is one 512 MB block mapped at `0xA0000000`, `0xC0000000` and `0xE0000000`, as on the
    console; the game and its GPU commands use all three. `MmGetPhysicalAddress` returns the low 29 bits.
  - The GPU register range (`0x7FC80000`) is plain memory. This game's Direct3D writes registers big-endian.
  - `DbgPrint` output appears in the log as `game: ...`.

## What's still missing

- **More play-testing:** career progress past the first events, photo mode, all the menus. Problems found by
  playing go in `docs/HANDOFF.md`.
- **Audio:** the free-roam dropouts are fixed (the mixer waited on the XMA decoder when a sound started). Voices
  still need a listen in a real play session.
- **Frame rate in the heaviest scenes:** the main thread waits on Xenia's command processor, and about 8% of
  its time goes to write faults on GPU-watched memory.
- **Memory:** the graphics driver's slow growth (about 1 MB a minute).
- **Online modes:** Xbox Live features are stubs that report "offline".

Controller rumble: the game's vibration is passed on to the PC controller (turn it off with the game's own vibration
setting, or NFSC_RUMBLE=0). Options > Video > Advanced > Frame rate also offers 120 FPS for high-refresh displays.

DLC: copy your own downloaded content packages from an Xbox 360 (`Content\0000000000000000\454107EC\00000002\`)
into the game folder's `DLC` folder; the game unpacks them on its first look for marketplace content
(runtime/kernel/dlc.cpp, STFS reader). Nothing is unlocked without the packages.
