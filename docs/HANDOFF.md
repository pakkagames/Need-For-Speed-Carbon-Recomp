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

## Race hitches: FIXED (2026-12-22)
Latest run: race 54-59 fps, slowest frame per 10 s 47-63 ms (was 0.4-3.9 s), no lock waits over 200 ms, no crash.
The chain: the game's audio mixer (guest thread 11) holds its audio lock 0x82FF2B14 while feeding XMA buffers (826B5468: loops on XMAIsInputBuffer*Valid, then XMADisableContext/XMASetInputBuffer/XMAEnableContext). The main loop needs that lock. Each XMA call needs our gXmaLock, and that was held for 250-450 ms once per 10 s by the XMA status report: nine log() lines written under the lock, and a stderr write to the PC's pipe can take tens of ms. Fixes (audio_imports.cpp):
- The report formats under the lock and logs after releasing it. Rule: never log() while holding a lock that game threads take.
- Idle decoders are freed after the lock is released; game-side XMA calls (XmaImportLock) make the decoder thread step aside; polling a still-valid input buffer decodes that context at once (as the hardware would).
- Also: guest critical sections are a fair FIFO lock (sync_imports.cpp); a fault on a page unwatched meanwhile retries (memory_shim.cc; fixed a rare crash at race end); heap summary/walk only with NFSC_HEAP_REPORT=1.
- Tried and reverted: asynchronous logging (lines went missing and interleaved with FFmpeg's own stderr output).
Diagnostics kept: "longest import calls" per 10 s; lock waits of 200+ ms log the holder with its ctr; xma report shows the longest gXmaLock holds.

## Lessons (2026-12-22)
- Going back to an older commit doesn't rebuild on the PC: `git archive` stamps files with the commit time, so ninja sees sources older than the objects. To test an old state, make a new commit (for example `git revert --no-commit ...` on a scratch branch).
- Don't add per-import bookkeeping shared between threads (an atomic "current import" per thread plus a per-frame hitch sampler): it slowed the race from 35-50 fps to 2-20 fps (reverted, A/B tested). Per-import timing with only per-counter atomics (import_stats.h Scope) was fine.
- GPU-side stalls measured (d3d12 "stalls" line): GPU waits, texture creation, texture loads and resolve waits are all under 0.2 ms each, so the hitches aren't there. Watched-memory faults cost about 1 ms per hitch frame.

## CI
- `.github/workflows/build.yml`: pushes run only the Linux job and skip docs-only changes; Windows runs on PRs and manual runs (Actions > build > Run workflow). Newer pushes cancel older runs.

## Next
1. Race memory growth: FIXED. It was FFmpeg's XMA2 decoder, one per XMA context (about 250 live in the race), each about 6 MB because FFmpeg sized it for 8 streams. `scripts/build-ffmpeg-xma.sh` cross-builds avcodec-63.dll/avutil-61.dll (mingw, XMA2 decoder only, `patches/ffmpeg/xma-one-stream.patch`) from the same commit as BtbN's build (bd505dec27). The PC keeps them in `toolsfmpeg-xma\` and nfsc-build.ps1 copies them over BtbN's. Race now: process heap about 121 MB (was 1.6 GB and climbing), private memory flat at about 1.6 GB. If BtbN's build is re-downloaded, rebuild the DLLs from its new commit (headers and DLLs must match). `xmaThread` also frees decoders idle for 10 s.
2. Audio thread spin: FIXED. The XMA query imports (`xmaPoll` in audio_imports.cpp) make a thread that gets the same answer 16 times in a row wait up to 2 ms for xmaThread's next step. Race polls went from about 1.4 million to about 13,000 per 10 s. The next spinner is KeDelayExecutionThread at about 290,000 calls per 10 s.
3. Race fps, in progress. Latest good run (589e8c3 tree): late race 35-50 fps with hitches up to 1.7 s. Logged every 10 s: `gpu: N fps` (with the slowest frame) and `cpu:` (per-thread CPU, guest threads by id). Race: about 30 fps, steady over 2 min, with one 300-800 ms hitch in most 10 s windows. Menus: 45-55 fps. No thread is maxed (guest1, the main thread, 55-75%; guest2 25-45%; total about 1.5-2 cores), so frames wait on something rather than doing work.
   - Colors: the D3D12 window ignored the swap texture's red/blue swizzle (the raw copy drops the SRV mapping). Fixed: bit 8 of the format passed to ShowHostFrame.
   - Xenia's shader/pipeline storage is now on (nfsc-data/shader-cache). It didn't remove the hitches, so they're probably not pipeline compiles; check that pipelines are really stored (the "pipelines" stat reads 0 after a cached start).
   - `NFSC_READBACK_RESOLVE=fast` (default `full`): about the same fps, and one run crashed (guest store in sub_822C9850 to unmapped physical 0xAC976394, near race end). Left on full. The crash isn't proven to be caused by fast mode (seen once).
   - Import stats now include time spent inside each import, per guest thread ("import time in the last 10 s, thread 1/2/other"). In the race, thread 1 (main) spends 4-5.5 s of each 10 s in KeDelayExecutionThread, called from its main loop at 824E977C. Thread 2 spends 2-4 s in KeDelayExecutionThread (824E99E4 <- 8250AC00) plus up to 5 s in RtlEnterCriticalSection. Both threads idle about half the time at a steady 30-31 fps, which looks like the game's own 30 fps race cap (Carbon runs races at 30 on 360). So 30 fps is probably correct, not slow. Unconfirmed: check what 824E977C's loop waits for (a timer/vblank count would confirm frame pacing).
   - What's left is the hitches: one 300-800 ms frame in most 10 s windows, and 2.1 s frames when the texture count jumps (new track section). Not file I/O (NtReadFile about 30 ms per 10 s) and not pipeline compiles. Watched-memory faults cost a steady about 650 ms per 10 s (about 50,000 faults); worth reducing, but they're not the spikes. Next: time Xenia's texture creation/loading and the command processor thread during a spike.
4. Re-time `NFSC_AUTO_INPUT` in `run-env.txt` (the race starts earlier now).
5. Stage 5: make D3D12 the default.
