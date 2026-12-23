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
- `.github/workflows/build.yml` runs only when started by hand (Actions > build > Run workflow): the Actions minutes ran out (2026-12-23). The PC loop is the real build and test. Free options if CI is wanted again: register the PC as a self-hosted runner, or make the repo public (unlimited minutes).

## Next
1. Race memory growth: FIXED. It was FFmpeg's XMA2 decoder, one per XMA context (about 250 live in the race), each about 6 MB because FFmpeg sized it for 8 streams. `scripts/build-ffmpeg-xma.sh` cross-builds avcodec-63.dll/avutil-61.dll (mingw, XMA2 decoder only, `patches/ffmpeg/xma-one-stream.patch`) from the same commit as BtbN's build (bd505dec27). The PC keeps them in `toolsfmpeg-xma\` and nfsc-build.ps1 copies them over BtbN's. Race now: process heap about 121 MB (was 1.6 GB and climbing), private memory flat at about 1.6 GB. If BtbN's build is re-downloaded, rebuild the DLLs from its new commit (headers and DLLs must match). `xmaThread` also frees decoders idle for 10 s.
2. Audio thread spin: FIXED. The XMA query imports (`xmaPoll` in audio_imports.cpp) make a thread that gets the same answer 16 times in a row wait up to 2 ms for xmaThread's next step. Race polls went from about 1.4 million to about 13,000 per 10 s. The next spinner is KeDelayExecutionThread at about 290,000 calls per 10 s.
3. Race fps: DONE. See "Race hitches: FIXED". Confirmed on a second run (D3D12 default): race 42-59 fps, slowest frame 46-60 ms per 10 s window apart from one 494 ms (loading), no lock waits over 200 ms, no crash. Possible next gains: watched-memory faults (about 50,000 per 10 s, about 650 ms), KeDelayExecutionThread polling (about 290,000 calls per 10 s), and stability over longer play. The shader/pipeline storage works: the "d3d12: pipelines N, shaders N" counters count pipelines/shaders created new this session, and a run with a warm cache creates none (Carbon uses about 56 shaders).
4. `NFSC_AUTO_INPUT` timing checked: the race clock starts at about 330 s into the run (gas@320 is right).
6. Long run (12 min, 2026-12-22): no crash, 56-59 fps for 4+ minutes. The scripted car stops at the first sharp corner, so race end isn't reached by driving.
7. Quit and second race: WORKS (run-env.txt). The pause menu is a horizontal strip (RESTART, EXIT, PHOTO MODE); start@420,right@424,a@428 opens "exit? all progress will be lost" (Cancel selected), down@432,a@436 picks OK. Then race select map, quick race options, car select, transmission, crew member, loading, and a second race (countdown at 535 s). No crash, 46-60 fps. `NFSC_SHOT_TIMES=419,422,...` saves nfsc-data/frames/shot_SSS.bmp at those run seconds (D3D12 path); use it to check menu scripts.
8. Repeated races (18-minute run, 2026-12-23): race, quit and menus three times (races at about 540, 720 and 900 s; menus at 640 and 820; last exit to the map at 1000). No crash, no lock waits over 200 ms, 40-59 fps in races (menus and loading lower). Private memory: 1.77 GB after race 1, 1.82-1.87 GB mid-run, 1.93 GB at the end, so about 50-60 MB more per cycle. Could be game caching or a slow leak; check with a longer run (watch whether it levels off) and NFSC_HEAP_REPORT=1 if it keeps growing. The cycle script is in run-env.txt (quit at T: start, right +4, a +8, down +12, a +16; menus a at +35/+50/+65/+80/+95; next race starts about T+115).
9. Memory over 10 race cycles (36 min, NFSC_HEAP_REPORT=1): no crash; private memory 1.71 GB after race 1, 2.00 GB at 36 min (growth slowing); process heap 114 MB to 157 MB. The heap growth is about 93 blocks of 184 B a second (about 1 MB/min), allocated by the NVIDIA driver (nvwgf2umx.dll, on its own worker thread; traced with the HeapAlloc import-table hook, now removed). It follows time, not frames: the same rate at 40 or 59 fps, in menus and races. About a third of it comes from our per-frame swap readback (NfscCaptureSwapTexture; 64/s without it). Presenting a hidden swap chain once per frame didn't change it. Most of the private-memory growth outside the heap is Xenia's texture cache keeping textures (943 to 1085 in one race) until its budget; that's bounded. Left as a known issue: a two-hour session costs roughly another 100 MB of heap. If it matters, try a different driver or find which per-frame D3D12 call the driver tracks.
10. Career mode: WORKS to the prologue (2026-12-23). Main menu is a horizontal strip starting on CAREER (quick race is right x3). Route in run-env.txt: a@250 (Career), a@262 (Start Career), down@272 + a@276 (Yes to "create a new alias"), a@290 + a@302 (two autosave notices), the game's own ENTER NAME keyboard (each A types a letter: a@314/318/322 = "AAA"), start@328 (Done), then "enable Autosave and save your alias now?" (No is selected; the script answers No, so saving is untested), career loads into the canyon prologue (escape from Cross, BMW M3 GTR). The throttle-only script loses the chase ("You lost"), returns to RESUME CAREER and replays it. No crash, about 1 minute of career driving per attempt. Saving WORKS: answering Yes (down@336, a@340) creates nfsc-data/content/00000001/ALIAS_AAA/ALIAS_AAA (286 KB) plus ALIAS_AAA.header. Loading WORKS: the next start opens the package at boot, skips the alias prompts (main menu about 30 s earlier, by 140 s), and Career then Resume Career (a@170, a@200) goes straight into the saved career. NOTE: the menu scripts for a fresh start (the quick-race cycles and the career route above) assume NO save. With the save present the prompts are gone and the timings shift. To get a fresh start, move nfsc-data/content/00000001 aside. Next: drive the prologue well enough to reach the city (needs real driving or a better script).
5. D3D12 is the default renderer on Windows: DONE. `NFSC_GPU=software` selects the old software renderer; run-env.txt no longer sets NFSC_GPU.
