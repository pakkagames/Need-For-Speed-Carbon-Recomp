# Xenia Direct3D 12 GPU backend (vendored)

From [xenia-canary](https://github.com/xenia-canary/xenia-canary) (BSD licence, `LICENSE`), the files
`src/xenia/gpu/d3d12/d3d12_command_processor.cc` and `src/xenia/ui/d3d12/d3d12_presenter.cc` need, with
their third-party headers in `third_party/` (each with its own licence).

nfsc's changes:

- `shim/` replaces Xenia's emulator-side headers (memory, kernel, CPU, emulator, config, cvars);
  `nfsc/` implements them (guest memory write watches, host threads, CPU features, profiler stubs).
- Removed: ImGui dialogs, the microprofile drawer, the trace writer, `cvar.cc`, `profiling.cc`, `platform_amd64.cc`.
- `gpu/command_processor.cc`: `LogKickoffInitator` does nothing (no guest stack traces).
- `gpu/graphics_system.cc`: no crash dialog; `GetResolution` is 1280x720.
- `ui/window.cc`: no ImGui includes.
- `base/cvar.h` (now in `shim/`): no config file or command line.

`CMakeLists.txt` builds Xenia's shaders with FXC from the Windows SDK, as `xb buildshaders` does.
`scripts/check-xenia-gpu.sh` syntax-checks the sources with mingw-w64 (MSVC-only code gives false errors).
- d3d12_command_processor.cc: IssueSwap ends the frame without a presenter (per-frame pools were never reclaimed).
- d3d12_command_processor.cc: NfscCaptureSwapTexture copies the swap texture to a readback buffer for the runtime's window when there is no presenter.
