# Handoff (2026-12-20)

## Setup
- Repo: pakkagames/Need-For-Speed-Carbon-Recomp (push to `main`). Never commit game data or generated ppc code.
- PC folder: `C:\Users\thetr\Downloads\Need for Speed - Carbon (USA) (En,Es)\`
- Build loop: `git archive --format=zip -o nfsc-src.zip HEAD`, then copy it to the PC folder. `nfsc-watch.ps1` on the PC builds and runs it, reading `run-env.txt` from the zip.
- Results on the PC: `nfsc-build-status.txt`, `nfsc-build.log`, `nfsc-run-stderr.log`, `nfsc-data\frames\latest.bmp`, `nfsc-data\xenia-gpu.log`.
- Commit as `-c user.name="NFSC Recomp" -c user.email="nfsc-recomp@localhost"`.

## State
- The D3D12 renderer (Xenia-canary GPU backend in `third_party/xenia-gpu`, with shims) is the active path (`NFSC_GPU=d3d12`).
- Menus run at 55-64 fps. The race renders correctly but runs at about 13-19 fps.
- The window shows the swap texture through `NfscCaptureSwapTexture` and `render::ShowHostFrame`. Set `NFSC_GUEST_FRONTBUFFER=1` to show the guest front buffer instead.
- Fixed today:
  - The GPU now reaches physical memory through an unprotected fourth view (`HostPhysicalView`).
  - IssueSwap ends the frame when there is no presenter.
  - NtSetTimerEx reads the period from r9 (this was the thread leak).
  - NetDll_WSAWaitForMultipleEvents no longer spins.

## Next
1. Memory still grows about 150 MB/10 s in the race. The log line "heap growth in 30 s" shows 3744071 B and 131143 B blocks, about 3 per second in the race. Find where they're allocated.
2. The audio thread spins on XMAIsInputBuffer0Valid and XMAGetOutputBuffer*Offset; it could yield.
3. Race fps is still low: profile it.
4. Re-time `NFSC_AUTO_INPUT` in `run-env.txt` (the race starts earlier now).
5. Stage 5: make D3D12 the default.
