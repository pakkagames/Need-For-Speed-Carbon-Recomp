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

## Current status

- **Recompile: complete.** All instructions translate (`patches/xenonrecomp-nfsc.patch` adds 32 that XenonRecomp
  lacked), all 753 jump tables resolve, and all 423 generated C++ files compile with clang.
- **Instruction tests: 32 pass.** `tests/` takes a real use of each new instruction from `default.xex`, runs it
  through the recompiler, and checks the output on random and edge-case inputs against reference code written
  from the PowerPC manual. `bdnzt` is reviewed by hand because it branches to a label; `dcbst` is a no-op.
- **Runtime: gets through GPU set-up, then needs the game's data archives.** It runs the game with real threads,
  sync, timers, files and (silent) audio. The GPU layer has no renderer yet, but the game's Direct3D sets up both
  of its ring buffers and the command processor runs its packets: it writes fences back to memory, moves the
  read pointer, raises interrupts and sends a 60 Hz vblank. The game then reads `NFS\ZDIR.BIN`, opens
  `NFS\ZZDATA0.BIN` and asks for `D:\fx\standard.fx.o`, which it looks up in those archives. In testing without
  the archives, that's where it stops. With the full game folder it should get further.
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
  - Not done yet: APC callbacks, suspending a running thread, structured exceptions other than thread naming,
    I/O completion ports, GPU drawing.

## What's still missing

Most of the runtime. `docs/imports.md` has the full list. Roughly in the order the game needs them:

- **Testing with the full game data** on a PC, to find the next problems in loading.
- **Graphics:** turning the game's draw packets, shaders and textures into D3D12 or Vulkan. The command
  processor already walks the packets, so this is where rendering gets added. It's the biggest single piece.
- **Audio:** XMA decoding and the XAudio render driver.
- **Input, profiles and saves:** XInput, and stand-ins for the signed-in profile and save storage.
- **Per-game fixes** found along the way (functions the analyser misses, timing and so on).

Xbox Live and networking (97 imports) can stay as stubs that report "offline".

Expect months of work, not one build.
