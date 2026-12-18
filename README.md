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

## Current status

- The recompile runs and writes 429 C++ files (188 MB) to `ppc/`. The files sampled so far compile with clang.
- **Instructions: 6 of about 7,000 left untranslated.** `patches/xenonrecomp-nfsc.patch` adds the vector
  (VMX/AltiVec) and integer instructions the game uses that XenonRecomp lacked: `vslh`, `vsrah`, `vsubshs`,
  `vspltish`, `vmaxsh`, `vsel128`, `vandc`, the halfword compares and packs, `vctuxs`, `eqv`, `mulhd`, `stfsu`
  and others. The files that use them compile. What's left is `cror`, `crorc` and `bdnzt`, two of each.
  The new instructions are only compile-tested so far; they haven't been checked against real hardware results.
- **Jump tables: fixed.** 143 tables pointed outside their function because the analyser got the function sizes
  wrong. `nfsc.toml` now has 140 corrected sizes, made by `scripts/fix_switch_functions.py`, and the recompile
  reports no jump-table errors. One function, `0x82B301F8` (hand-written vector code in an `.embsec` section),
  is left at its original size, because growing it makes XenonRecomp hang. Its tables are within range anyway.
  If you change the config, re-run the recompile and then the script until it adds nothing new.

## What's still missing

The steps above only translate the CPU code. To get a game that actually runs on Windows you also need a
runtime, which is most of the work. Taking Unleashed Recompiled as an example, that means:

- reimplementing the Xbox 360 kernel and XAM imports the game calls (files, threads, memory, input, saves)
- a Xenos GPU layer that turns the game's D3D9-style calls and shaders into D3D12 or Vulkan
- XMA audio decoding
- fixes for each game: functions the analyser misses, jump tables, timing

Expect months of work, not one build.
