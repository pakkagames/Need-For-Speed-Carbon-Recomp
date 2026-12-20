# GPU renderer plan (D3D12)

The software renderer draws a race frame in about 2.2 s (≈5.4 M shaded pixels, ≈2,400 draws per frame).
Reaching ~30 fps needs ~70× more, so drawing moves to the graphics card.

## Approach: port Xenia's D3D12 GPU backend

Our runtime already emulates the Xenos command processor (PM4) with guest memory at a flat base, which is
exactly the boundary Xenia's GPU code sits on. Xenia (BSD licence) has a mature D3D12 backend:

- `gpu/d3d12/d3d12_command_processor` – PM4 execution, draws, resolves (about 20 k lines with the rest of `gpu/d3d12`)
- `gpu/d3d12/d3d12_render_target_cache` – EDRAM emulation (ROV or RTV paths), MSAA, predicated tiling
- `gpu/d3d12/d3d12_texture_cache`, `d3d12_shared_memory` – guest-memory textures with write watches
- `gpu/dxbc_shader_translator*` – Xenos microcode → DXBC at run time (no compiler needed)
- `ui/d3d12` – device/provider, upload pools, presenter

The dependency closure from `d3d12_command_processor.cc` is ~105 k lines, but most of that is
`base/` utilities and `ui/` code we can trim. The emulator-side dependencies are small interfaces:

| Xenia dependency | Our shim |
| --- | --- |
| `xenia/memory.h` (`Memory::TranslatePhysical`, physical heap, write watches) | flat guest base + page-protection write watches |
| `kernel/kernel_state.h` (graphics interrupt, `XThread`) | our dispatcher: call the registered graphics interrupt callback |
| `emulator.h`, `cpu/processor.h` | minimal stubs (only used for interrupts and the game title id) |
| `base/cvar.h` | compile-time defaults |
| `ui/window`, `presenter` | a plain Win32 window + DXGI swap chain |

Shader bytecode for Xenia's internal shaders (`shaders/*.xesl` → `shaders/bytecode/d3d12_5_1/*.h`) is built
with FXC from the Windows SDK at build time.

## Stages

1. Vendor the sources (`third_party/xenia-gpu/`, with licence), write the shims, and get a `xenia_gpu` library
   compiling (checked locally with mingw-w64 for syntax, built on the PC with clang-cl).
2. Build the internal shaders with FXC in the CMake build.
3. Route our PM4 ring (`runtime/kernel/gpu.cpp`) to `D3D12CommandProcessor` behind `NFSC_GPU=d3d12`,
   keeping the software renderer as the default until the new one works.
4. Presenting: swap chain on our window; frame dumps from the front buffer for the remote screenshots.
5. Compare menus and the race against the software renderer and Xenia; then make D3D12 the default.
