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

## CI
- `.github/workflows/build.yml`: pushes run only the Linux job and skip docs-only changes; Windows runs on PRs and manual runs (Actions > build > Run workflow). Newer pushes cancel older runs.

## Next
1. Race memory growth: FIXED. It was FFmpeg's XMA2 decoder, one per XMA context (about 250 live in the race), each about 6 MB because FFmpeg sized it for 8 streams. `scripts/build-ffmpeg-xma.sh` cross-builds avcodec-63.dll/avutil-61.dll (mingw, XMA2 decoder only, `patches/ffmpeg/xma-one-stream.patch`) from the same commit as BtbN's build (bd505dec27). The PC keeps them in `toolsfmpeg-xma\` and nfsc-build.ps1 copies them over BtbN's. Race now: process heap about 121 MB (was 1.6 GB and climbing), private memory flat at about 1.6 GB. If BtbN's build is re-downloaded, rebuild the DLLs from its new commit (headers and DLLs must match). `xmaThread` also frees decoders idle for 10 s.
2. Audio thread spin: FIXED. The XMA query imports (`xmaPoll` in audio_imports.cpp) make a thread that gets the same answer 16 times in a row wait up to 2 ms for xmaThread's next step. Race polls went from about 1.4 million to about 13,000 per 10 s. The next spinner is KeDelayExecutionThread at about 290,000 calls per 10 s.
3. Race fps: profile it. A coarse count from the "frame N presented" log (every 300 frames) suggests about 30 fps after the audio fix (was 13-19); add a real fps counter first.
4. Re-time `NFSC_AUTO_INPUT` in `run-env.txt` (the race starts earlier now).
5. Stage 5: make D3D12 the default.
