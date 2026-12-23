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

Saves (career aliases) are folders in `nfsc-data/content/00000001/`. The game finds them at start.

Settings (environment variables, or lines in `run-env.txt` for test runs):
- `NFSC_GPU=software`: the old software renderer instead of Direct3D 12.
- `NFSC_AUDIO=0`: no sound.
- `NFSC_ALIAS=Name`: the name the console keyboard answers with (the career alias screen has its own keyboard).

## Current status

- **Recompile: complete.** All instructions translate (`patches/xenonrecomp-nfsc.patch` adds 32 that XenonRecomp
  lacked), all 753 jump tables resolve, and all 423 generated C++ files compile with clang.
- **Instruction tests: 32 pass.** `tests/` takes a real use of each new instruction from `default.xex`, runs it
  through the recompiler, and checks the output on random and edge-case inputs against reference code written
  from the PowerPC manual. `bdnzt` is reviewed by hand because it branches to a label; `dcbst` is a no-op.
- **Runtime: boots to the front end on a real Windows PC.** With the full game folder, `nfsc.exe` (clang-cl
  23.1.7, Visual Studio 2026) loads `default.xex`, opens its `NFS\ZZDATA*.BIN` archives, plays the intro movies
  (EA bumpers, the PSA, then the attract loop), takes Start from the controller, reads the (default) profile,
  picks the hard drive for saves and runs the front-end menus. A 150-second test runs without a crash at about
  27 frames a second, with Direct3D's fences, predicated tiling and GPU callbacks all in step. Nothing is drawn
  on screen through the software renderer (below).
- **Graphics: a software reference renderer draws the game on the CPU** (`runtime/render/`). It interprets the
  game's own shader microcode (decoded with Xenia's shader front end, vendored in `third_party/xenia`) and
  rasterizes into a model of the GPU's EDRAM, with resolves into guest memory. It already draws the intro
  movies and the title screen correctly, in a window and as BMPs in `nfsc-data/frames`. It runs at a few
  frames a second; `NFSC_RENDER=0` turns it off. A GPU backend (D3D12 or Vulkan) is the long-term plan.
- **Controls** (keyboard, read globally on Windows): arrows = d-pad, Enter = Start, Esc/Backspace = Back,
  Space = A, Ctrl = B, X/Y = X/Y, Q/E = shoulders, W/S = accelerate/brake, A/D = steer.
  `NFSC_AUTO_INPUT="start@25,a@40"` scripts timed presses for test runs.
- **Builds on GitHub:** every push builds the tools and the runtime on Windows (clang-cl) and Linux, against
  stand-in game code, since the real game never goes to GitHub. Both currently pass.
- **Runtime notes:**
  - `ctx.fpscr.csr` must start from the host's float mode. At zero, the first vector instruction unmasks every
    float exception.
  - Recompiled `mftb` reads the host timestamp counter, so `KeQueryPerformanceFrequency` reports the host's rate
    (measured at startup), not the console's 50 MHz.
  - Memory is a bump allocator: frees succeed but nothing is reused yet.
  - Dispatcher objects (events, semaphores, threads, timers) keep their state in the game's own memory, in the
    DISPATCHER_HEADER, so objects the game initialises itself work too. One global lock serialises all waits.
  - Physical memory is one 512 MB block mapped at `0xA0000000`, `0xC0000000` and `0xE0000000`, as on the
    console; the game and its GPU commands use all three. `MmGetPhysicalAddress` returns the low 29 bits.
  - The GPU register range (`0x7FC80000`) is plain memory that the command processor also writes. This game's
    Direct3D writes registers big-endian. `NFSC_GPU_DEBUG=1` logs register and ring-buffer activity.
  - `DbgPrint` output appears in the log as `game: ...`.
  - Debug switches (environment variables, or lines in `run-env.txt` for the PC build script):
    `NFSC_GPU_DEBUG` and `NFSC_MEM_DEBUG` (packets and allocations), `NFSC_WATCH=addr,...` (guest words in each
    10 s report), `NFSC_DUMP=addr:words,...` (memory dumps), `NFSC_WATCH_CHANGE=addr` (who changes a word),
    `NFSC_WRITE_TRAP=addr` (Windows: names the recompiled function that writes a word). The reports also give
    every thread's guest call chain, long waits with their callers, and the first caller chain of each probed
    function (`runtime/kernel/probes.cpp`).
  - `scripts/nfsc-watch.ps1` rebuilds and reruns automatically whenever `nfsc-src.zip` changes.
  - Not done yet: APC callbacks, suspending a running thread, structured exceptions other than thread naming,
    I/O completion ports, GPU drawing.

## What's still missing

Most of the runtime. `docs/imports.md` has the full list. Roughly in the order the game needs them:

- **Testing with the full game data** on a PC, to find the next problems in loading.
- **Graphics:** turning the game's draw packets, shaders and textures into D3D12 or Vulkan. The command
  processor already walks the packets, so this is where rendering gets added. It's the biggest single piece.
- **Audio:** XMA decoding and the XAudio render driver.
- **Profiles and saves:** a local profile is signed in and its settings read as defaults; save files
  (XamContentCreate and friends) still need real storage under `nfsc-data`.
- **Per-game fixes** found along the way (functions the analyser misses, timing and so on).

Xbox Live and networking (97 imports) can stay as stubs that report "offline".

Expect months of work, not one build.
