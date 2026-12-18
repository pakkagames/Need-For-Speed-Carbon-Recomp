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
| `scripts/find_addresses.py` | Finds the register helper addresses for `nfsc.toml` |
| `private/` | Your `default.xex` (not committed) |
| `ppc/` | The generated C++ (not committed) |

## Steps

1. **Clone the repo:** `git clone --recursive <this repo>`
2. **Extract the game.** Get [extract-xiso](https://github.com/XboxDev/extract-xiso/releases), then run:
   `.\scripts\extract.ps1 -Iso "path\to\Need for Speed - Carbon (USA) (En,Es).iso"`
3. **Build the tools.** Use clang 18 or newer and run:
   `cmake -S tools/XenonRecomp -B tools/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`
   then `ninja -C tools/build`
4. **Fill in the addresses.** Convert `default.xex` to a PE basefile, then run
   `python scripts/find_addresses.py private/default.pe`. Paste the output into `config/nfsc.toml`.
5. **Find the jump tables:** `XenonAnalyse private/default.xex config/nfsc_switch_tables.toml`
6. **Recompile:** `XenonRecomp config/nfsc.toml tools/XenonRecomp/XenonUtils/ppc_context.h`. The C++ goes to `ppc/`.

## What's still missing

The steps above only translate the CPU code. To get a game that actually runs on Windows you also need a
runtime, which is most of the work. Taking Unleashed Recompiled as an example, that means:

- reimplementing the Xbox 360 kernel and XAM imports the game calls (files, threads, memory, input, saves)
- a Xenos GPU layer that turns the game's D3D9-style calls and shaders into D3D12 or Vulkan
- XMA audio decoding
- fixes for each game: functions the analyser misses, jump tables, timing

Expect months of work, not one build.
