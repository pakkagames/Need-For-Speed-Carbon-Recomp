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
11. Event types (2026-12-23, with the AAA save present, so the main menu is up by 140 s and quick race is right x3 then a@181): no crash in any. On the race map, right steps through the 33 events, LB jumps ahead (to 17), Y switches the area filter (Canyon: 13 events). Played and quit cleanly: circuit (1 Main Street, 4 Sotacei Street), sprint (2 Lincoln Boulevard), speedtrap (3 Park Drive), canyon sprint (Copper Ridge), canyon drift (Gold Valley Run: the throttle-only car falls off, "Too slow! You lose", results screen with Restart/Continue and reward cards). Event 5 (Pursuit Tag) is online-only and answers "Cannot connect to Xbox Live". Scripts: a results screen ignores the pause-menu quit (use the results screen's own Continue), so the cycles after an early loss go astray. Challenge Series (main menu right x2, a@176): the first challenge is a canyon duel (Journeyman's Bane, Lexus IS300). It loads and races ("Falling behind!", then "You lose"; A on the results screen returns to the challenge list and A again restarts it). No crash. Not yet seen: checkpoint, drift in the city. Two scripted runs aimed at events 6-10 (extra rights at 190-206 s, then one right per cycle) never got past Pursuit Tag: the map card at 216 s still showed it, every cycle hit "Cannot connect to Xbox Live", and the rights did not move the selection off it (the map probably restores the last picked event, and the A presses kept re-entering the online flow). No crash in either 19-min run. Next try: press Y to switch to the canyon filter and back, or start from event 4 and press right after the map is fully up, or let the user pick events by hand. UPDATE 2026-12-24: with no network address (XNADDR none) right steps past the online events. The full list (33): 1 Main Street circuit, 2 Lincoln Blvd sprint, 3 Park Drive speedtrap, 4 Salazar Street circuit, 5-7 Pursuit Tag, 8 Pursuit Knockout, 9 Copper Ridge (canyon sprint), 10 Gold Valley Run (canyon drift), 11 Pursuit Knockout, 12 Royal Avenue circuit, 13 Newport Ironworks (city drift), 14 Pursuit Tag, 15-16 sprint, 17 Pursuit Knockout, 18 drift, 19 sprint, 20 Pursuit Knockout, 21-22 drift, 23 circuit, 24-25 canyon (duel), 26 sprint, 27-28 drift, 29 sprint, 30 Pursuit Tag, 31 canyon, 32-33 drift (from screenshots; the last few may be off by one). City drift (13) loads and runs (the scripted car ends with "Too slow!"). Checkpoint races are not in quick race (career only). Every offline quick-race type has now run without a crash; Pursuit Tag and Pursuit Knockout are online-only. After a quick race ends early (drift "Too slow!"), the quit sequence lands on Quick Race Options, not the map.
5. D3D12 is the default renderer on Windows: DONE. `NFSC_GPU=software` selects the old software renderer; run-env.txt no longer sets NFSC_GPU.
12. User play-test (2026-12-23, to the safehouse): ran OK; audio crackled, stuttered and distorted; "Cannot connect to Xbox Live!" popped up at the main menu; saving said "don't turn off your Xbox 360 console". Fixes:
    - Xbox Live popup: FIXED. XNetGetTitleXnAddr answered XNET_GET_XNADDR_STATIC, so the game tried Live at the main menu. It now answers NONE (0x01); the main menu comes straight up. NFSC_XNADDR=hex overrides it for tests. NOTE: menu scripts written before this had one Start press that closed the popup; without the popup, boot is start@60,75,120 and the main menu is up by about 140 s (with the AAA save), quick race right@150/155/160, a@166.
    - Console wording: FIXED. runtime/text_scan.cpp rewrites the save/load/autosave lines in guest memory ("Please don't close the game"); the string tables are packed in ZZDATA and loaded at run time (8-bit frontend table around B3F0xxxx, UTF-16 XUI strings around A1C6xxxx). A background pass every 10 s, then every 30 s (about 0.6-0.8 s of one core per pass). NFSC_TEXT_PATCH=0 turns it off. NFSC_FIND_TEXT="a|b" + NFSC_FIND_TEXT_AT=sec logs where strings are in memory.
    - Distortion: FIXED. The 5.1-to-stereo downmix summed to 1.6x full scale and was hard-clamped. Now 0.7 x (front + 0.707 centre + 0.707 surround), no LFE, soft knee above 0.8. The game's own centre channel still flat-tops at 1.0 at times (game-side).
    - Stutter/crackle: the game submitted all-zero frames (2664 of 9375 in a 50 s race dump; runs of 1-6 frames every 2-3 frames) because XAudio's mixer thread (guest thread 10/11, start 0x82A4A9D0, EA mixer loop 0x826C6AB0 waiting at 0x82A4DB58) couldn't keep up at about 80% of a core. Cause: scalar FPU code turned flush-to-zero off (XenonRecomp's disableFlushMode), and the DSP's denormals are about 100x slower on x86. patches/xenonrecomp-tail-flush-denormals.patch + CMake option NFSC_FLUSH_DENORMALS (ON) keep FTZ/DAZ on everywhere: 378 silent frames in the same race window, mostly at race start. The mixer is still at 80-85% of a core, so there is little headroom.
    - AVX: FIXED the rest. nfsc_ppc was built for the SSE2 baseline, so simde emulated SSSE3/SSE4.1 operations (the byte shuffle in every lvx128/stvx byte swap, blends) with scalar loops. CMake option NFSC_AVX (ON) adds /arch:AVX. Same race: mixer thread 80-85% -> about 7% of a core, race 40-45 -> 59 fps, main thread 85-90%, silent frames 155 of 9368 (a few short clusters). If a user's CPU has no AVX, build with -DNFSC_AVX=OFF.
    - Race dropouts that were left after AVX (50-90 silent frames per 10 s in races, bursts every 20 s): FIXED (2026-12-24). The silent-frame probe (NFSC_SILENT_PROBE=ids: where those threads are at each all-zero frame) showed the mixer busy, not waiting. The cause was the debug probes in runtime/kernel/probes.cpp: describeMixer logged every mixer object every 5 s from the mixer thread itself, and hit() took a global lock on every call of the game's sleep/yield/sound functions. Both are now off unless NFSC_PROBES=1 / NFSC_MIXER_DUMP=1. Three races: 0 silent frames, 59.6-59.9 fps. (Two changes tried on the way that made no difference but are kept: the XMA poll throttle waits 250 us, not 2 ms, NFSC_XMA_POLL_WAIT_US; the mixer thread decodes XMA itself only when a voice has under a third of its output ring decoded, NFSC_XMA_SYNC_DECODE=always for the old way.)
    - Free roam (2026-12-24): the user's save (AAA, back up in save-backup-2026-12-24\ next to the game folder) resumes into the safehouse (menu: WORLD MAP, FREE ROAM); run-env route: start@60,75,120, a@150 (Career), a@175 (Resume Career), right@195 + a@200 (Free Roam), a@225/232 (Nikki's message), then gas/steer bursts. Free roam 56-60 fps (the user saw 35-45 before the AVX build). NOTE: entering free roam autosaves; restore the user's save from the backup after scripted career runs.
    - Free-roam audio: FFmpeg's "Could not update timestamps for skipped samples" warning went to stderr about 1,700 times a minute (14,000 lines in the user's play log), blocking the XMA decoder inside its decode call (packets "took" 20-45 ms, the mixer waited on the XMA lock). av_log_set_level(AV_LOG_ERROR) (NFSC_FFMPEG_LOG=verbose for the old level): steps under 1 ms. The mixer's own synchronous decode also no longer opens decoders. What is left: XAudio's mixer (guest thread at start 0x82A4A9D0) still runs late in bursts of about 4 frames, 10-35 times per 10 s in free roam, mostly in a scalar IIR filter loop (sub_826B40C8, called from 826B41FC). audio_out.cpp conceals these: up to 6 all-zero frames after sound are replaced by the previous frame reversed (NFSC_AUDIO_CONCEAL=0 turns it off); 569 of 570 concealed in a free-roam run. A real fix would make that loop faster (it is a recursive per-sample filter, latency-bound in the recompiled code) or give the mixer more lead time.
    - Free-roam frame rate (2026-12-24): FIXED most of it. A 30-min free-roam run (no crash, 1.6 GB) had median 54.6 fps, dips to 40. Sampling the main thread (NFSC_SAMPLE_THREAD=1): about 45% in a wait (sub_8294BB00, WaitForSingleObject) and about 40% in the graphics library's GPU-fence spin loop (sub_826E0250, polls a value the command processor writes). The cause: gpu_d3d12.cpp's write-pointer watcher slept "50 us" between polls, which is 1-3 ms on Windows, so every ring kick reached Xenia late. It now polls without sleeping (pause + SwitchToThread) for NFSC_WPTR_SPIN_US (default 3000) after each change: free roam median 59.3 fps, low 52.7. The watcher (gpu-wptr) costs about 30% of one core while the game draws. The runtime's own command processor thread (software path, gpu.cpp) still sleeps 100 us when idle.
    - Resolve readback: default now "none" (was "full"). In heavy free roam (the scripted car doing a burnout against the slope by the safehouse) the main thread spent about 75% of its time in the GPU-fence spin loop with full, because Xenia's command processor waited for the GPU at every resolve. none: median 55.4 fps vs about 45; menus, car select, race, HUD, mirror, minimap and pause blur look the same; races 59 fps. NFSC_READBACK_RESOLVE=full|fast to compare; NFSC_GUEST_FRONTBUFFER needs full (chosen automatically). If something that reads render targets on the CPU breaks, try full. Photo mode (from the car customization screen) renders correctly with none; Y takes a photo, and A ("send to NeedforSpeed.com") answers "You must Sign In", as offline.
    - Stability on the new defaults (readback none, write-pointer spin), 2026-12-24 afternoon: 10 race cycles, 35 min, no crash, median 59.6 fps, private memory 0.92 GB after loading, 1.79 GB at the end (2.0 GB with full readback). Race write faults about 19,000 per 10 s.
    - After a PC restart the watcher is not running: start nfsc-watch.bat from the game folder (File Explorer works through computer use at "click" tier: Quick access, Need for Speed - Carbon folder, double-click nfsc-watch.bat). On start it first rebuilds whatever zip is already there.
    - Scripting caveat with the user's career save (AAA, past the prologue): the main menu's items and the pause menu differ from a fresh profile (pause: JUMP TO SAFE HOUSE, QUIT TO FREE ROAM, PHOTO MODE; "Quit to Free Roam?" asks Cancel/OK), and the same right x3 + a from the main menu has landed on the quick race map in some runs and in car customization in another. Presses less than about 5 s apart in the pause menu get dropped. Check ALIAS_AAA/ALIAS_AAA's mtime after every scripted run and restore from save-backup-2026-12-24 if it changed.
    - Main-thread write faults: about 55,000 per 10 s in free roam (dynamic buffers on GPU-watched pages), about 8% of the main thread's time (the d3d12 faults line now has per-thread counts and time in the handler). Not changed: releasing more pages per fault would change texture invalidation.
    - The CPU report names host threads (SetThreadDescription): GPU_Commands (Xenia's command processor, 55-60%), GPU_Frame_limiter, gpu-wptr, xma-decoder, audio-out, gpu-*.
    - Lesson: device_commit_files can upload an outputs/ file that was written a second earlier in its previous version. Wait a few seconds after git archive and check the zip size on the PC after the upload.
    - Debugging aids: NFSC_SILENT_PROBE=ids (0 = every guest thread) logs where threads are at each silent frame; the xma line names the game call that held or waited longest for the XMA lock and the longest FFmpeg packet.
    - Stability on the AVX/FTZ build (2026-12-24): 10 race cycles, 35 min, no crash, private memory 1.88 GB at the end, median 59.4 fps.
    - Passing KeSetBasePriorityThread to host priorities made it worse (most game threads ask for +2 or +15, 3406 silent frames, fps down): off unless NFSC_THREAD_PRIORITIES=1.
    - Diagnostics: the audio line every 10 s gives submits, longest submit gap, lowest buffer, peak, limited samples and per-channel peaks. The audio line counts silent (all-zero) frames per 10 s. NFSC_AUDIO_DUMP=start,seconds writes nfsc-data/audio-dump.raw (48 kHz float32 LE, 6 channels FL FR FC LFE BL BR); count all-zero 256-sample frames to measure dropouts.

### Audio gaps: root cause and fix (2026-12-24)
- Mixer passes (sub_826C69E0) of 30–57 ms were almost all system-call time (the hook now logs it): about
  200 polls in a row of XMAIsInputBuffer0Valid / XMAGetOutputBufferRead/WriteOffset / XMAIsOutputBufferValid
  on one context. That's a starting voice waiting for its first decoded blocks (read 0, write 2→3→5). Each
  xmaPoll wait of "250 µs" lasts about 1 ms on Windows.
- Fix: when a caller keeps getting the same answer for one context, xmaPoll decodes that context on the
  spot (xmaPollDecode) instead of waiting for xma-decoder. NFSC_XMA_POLL_DECODE=0 turns it off.
  NFSC_XMA_SYNC_AFTER (default 8) also decodes after 8 "input still valid" answers in a row.
- Result (9-min free roam): the slowest pass is 6–8 ms, there are 0 silent frames outside loading screens
  (before, about 4/s), and the median is 58–60 fps.
- Diagnostics: "audio mixer: slow pass" (passes ≥20 ms, a per-import breakdown) and "xma: long poll" (context state).

### Photo mode (2026-12-24 evening)
- The user said Y in photo mode "does nothing". In fact the game's Take Photo (Y) only uploads to NeedforSpeed.com: offline it
  shows "You must Sign In to send a Photo to NeedforSpeed.com." (same with full readback). The original game has no local save.
- Added: F12, or LB + Y on a controller (LB + Y is kept from the game), saves the displayed frame to nfsc-data/photos/photo_DATE_TIME.bmp
  (render.cpp, D3D12 swap path; xam_imports.cpp sets nfsc::input::gPhotoRequest). The sign-in message is rewritten by text_scan.cpp
  to "Offline: press F12 or LB + Y to save a photo." Back + Y was tried first, but Back leaves photo mode. Tested with a script
  (lb@310+1, y@310.4+0.4): photo saved, photo mode stays open. The saved frame includes the photo-mode button bar.
- The flickering caution sign: the user didn't see it with full readback (not yet seen again with none).
- 30 fps check (2026-12-24): NFSC_FPS_LIMIT=30 gives a steady 30 fps, game speed normal (the scripted menu route stays in step),
  audio clean. scripts/nfsc-play-30fps.bat (copied to the PC root) is for the user to compare the cutscene camera shake.
- Cutscene shake (2026-12-24): Carbon's story cutscenes are WMV videos (Movies/*.wmv; the user's "after meeting Bushido" one
  was Boss_Tuner_Kenji_ENGLISH_ntsc.wmv). During it the game presented about 52 fps, so the 30 fps video frames were shown
  unevenly (judder, "the camera is almost vibrating"). Boot videos already ran at 30. Fix: file_imports.cpp stamps
  nfsc_last_movie_read_ms on every read of a MOVIES\*.wmv file, and Xenia's frame limiter (graphics_system.cc) paces vblanks
  at NFSC_MOVIE_FPS (default 30, 0 = off) while one was read in the last 1.5 s ("nfsc: vblanks at 30 Hz (movie playing)" in
  nfsc-data/xenia-gpu.log). Checked at boot: 30 fps during the bumper/PSA/attract videos, 60 at the main menu.
  Not yet seen by the user on a story cutscene. NFSC_SHOT_BURST=sec:frames (render.cpp) captures consecutive frames for checks like this.
- 30-min free-roam runs on the new build (2026-12-24 night), user save copy: no crash, median 58.6 / 59.1 fps, memory flat at
  about 1.5 GB, audio silent frames only at loads (about 5 single frames otherwise).
  - Audio clock drift: the ring filled by about 3 frames/s (the game's 187.5 Hz pacing vs the WASAPI clock) and after about
    20 min hit 3x the target, skipping 80 ms at once. pop() now merges two neighbouring frames once per call while the ring is
    above 1.5x target ("merged for clock drift" in the audio line). Second run: 0 dropped, 4609 merged in 30 min, buffer steady
    at about 2590 frames (54 ms).
  - One 8.2 s freeze in the first run (at 1240 s): the main thread spun in the GPU-fence wait (sub_826E0250 from 826DBE14
    826E3F5C 82500724), while GPU_Commands was only 12% busy. Not seen in the second run. If it comes back, log Xenia's
    command processor state (read pointer, current packet) when a frame takes over 2 s.
- Freeze report (2026-12-25): when no frame is presented for 2 s, gpu.cpp's gpu-freeze-watch thread logs once what Xenia's
  command processor is doing ("gpu: no frame for N s; ... waits (WAIT_REG_MEM) for memory/register X & mask vs ref" or
  "isn't in a wait (last packet opcode ...)"), from volatiles set in pm4_command_processor_implement.h. Boot check: no false reports.
- Tried (and reverted): releasing a whole 4 MB "hot" region on a write fault (after 120 faults/s in it). Faults fell 3x, but
  each whole-region invalidation is expensive and the region is re-watched piece by piece right away, so guest1's fault time
  went 0.8 -> 1.9 s per 10 s and free roam fell to 51 fps. Don't retry that shape. A better idea, if any: make the caches
  treat those regions as always dirty (don't re-watch them) instead of invalidating more.

### Graphics settings page (2026-12-26)
- Options > Video (the game's own page, Brightness only) shows an extra "(X) Advanced" prompt; X (or F10 anywhere) opens
  *VIDEO ADVANCED* (render/video_menu.cpp), drawn over the game with GDI in the style of its option pages (star, dotted
  title bar, yellow selection and arrows, Bahnschrift condensed). While open, the game gets no input (xam_imports.cpp readPad
  -> videomenu::FilterPad); buttons held at close are kept from the game until released.
- The game's Video page is recognised from the picture: a white-pixel template of its "VIDEO" title at (410,118) of 1280x720,
  under 6% mismatch (all FE packages, FeOptionsScreen.fng etc., stay loaded, so memory doesn't tell which page is up).
- Settings (render/settings.cpp, nfsc-data/settings.ini): resolution_scale 1-3 -> Xenia draw_resolution_scale_x/y and
  anisotropic -1..5 -> anisotropic_override, both read at GPU start (NFSC_RESOLUTION_SCALE overrides); fps_cap 30/60 -> Xenia's
  frame limiter each vblank (nfsc_fps_cap); fullscreen (borderless, Alt+Enter) and sharp/smooth scaling in render/window.cpp,
  which now also letterboxes to keep 16:9.
- Shots: ui_SSS.bmp is the shown picture with the page drawn on it (when it draws).
- Frames are now shown by a "present" thread: Xenia's command thread only copies the readback (gpu_d3d12.cpp queueHostFrame).
  1440p free roam: 30 fps before, 50 after, 58.7 with no display at all (NFSC_NO_DISPLAY=1), so the GPU is fine (RTX 4060 Ti)
  and the CPU display path (readback copy, conversion, GDI scaling) costs the rest. Next: present through a DXGI swap chain from
  the swap texture (no readback), keeping the GDI path for when the menu is drawn.

### Direct presentation (2026-12-26)
- Xenia now presents the swap texture itself through a DXGI flip-discard swap chain (d3d12_command_processor.cc
  NfscRecordPresent / NfscPreparePresent, called from IssueSwap): texture -> default-heap buffer -> back buffer (the
  buffer-to-texture copy reinterprets the bytes, so the front buffer's red/blue swap needs no shader; BGRA swap chain when
  swapped), Present(0, 0) after EndSubmission. Swap chain at the texture's size, DXGI_SCALING_STRETCH, on a child window
  of the main window kept at 16:9 (render/window.cpp, WS_CLIPCHILDREN on the parent; NFSC_DIRECT_PRESENT=0 turns it off).
- Frames are still read back every NFSC_READBACK_INTERVAL frames (default 4) for menu detection, shots and photos. While
  the VIDEO ADVANCED page or its prompt draws, present_suspended: every frame is read back and painted with GDI, the child
  window hidden. If presented_frames stops for 500 ms the child hides too (fallback).
- Results (RTX 4060 Ti, free roam): 1440p 59.9 fps median (was 50 with GDI, 30 before the present thread); 2160p about 38
  fps whatever the readback interval (GPU-bound: 9x the pixels through Xenia's EDRAM emulation), 3.2 GB.
- "Sharp" scaling only applies to the GDI path; DXGI's stretch is smooth.
- Right stick (2026-12-26): the pad reader never passed the right stick (XINPUT_STATE +12/+14), so photo mode's Rotate Camera
  did nothing. Now from XInput (with its dead zone), I/J/K/L on the keyboard, and lookleft/lookright script presses.
  Checked in photo mode: the camera turns.
- Post-processing (2026-12-26): direct present now runs Xenia's own apply-gamma compute pass (the game's 256-entry or PWL
  ramp, as Xenia's presenter does; our path had skipped it) and optionally FXAA / FXAA extreme (nfsc_stats::fxaa, from
  the Anti-aliasing setting, applies at once) into a 10-bit output texture, copied to an R10G10B10A2 swap chain. The
  readback of presented frames is taken from that output (DXGI format 24), so shots show the final picture.
  1440p + FXAA: 59.9 fps median. Menu frames (GDI path) are still the raw swap texture.

### Game folder layout (2026-12-26, scripts/organize-folder.ps1 ran once; dev\logs\organize.log lists every move)
- Visible: the ISO, "Play Need for Speed Carbon.bat" (sets NFSC_PHOTO_DIR to Photos\, logs to dev\logs\nfsc-play.log),
  Photos\, nfsc-data\ (content = saves, settings.ini, iso-cache, shader-cache), dev\.
  Also there, untouched: "Claude outputs", Need-For-Speed-Carbon-Recomp.
- Hidden, in place (CMake caches their full paths): tools\, nfsc-src\ (build in nfsc-src\build), nfsc-recomp\.
- dev\: nfsc-watch.bat/.ps1 (the watcher: start dev\nfsc-watch.bat after a restart), nfsc-build.ps1/.bat,
  nfsc-src.zip (upload here now), nfsc-play-30fps.bat, nfsc-play-full-readback.bat, README.txt,
  logs\ (nfsc-build-status.txt, nfsc-build.log, nfsc-run-stderr.log, nfsc-play.log, nfsc-watch-status.txt, ...),
  test-frames\ (NFSC_FRAMES_DIR and NFSC_PHOTO_DIR of test runs: shot_SSS.bmp, ui_SSS.bmp, latest.bmp, photos),
  test-content\ (NFSC_CONTENT_DIR and NFSC_SETTINGS_FILE of test runs), old\ (old logs, frames, Xenia files: deletable).
- The build script sets those test paths itself; run-env.txt no longer carries them.
- The runtime writes frame files only when NFSC_FRAMES_DIR is set (tests). Photos are PNG (WIC), "NFS Carbon <date time>.png".

### Rumble and 120 FPS (2026-12-26)
- XamInputSetState forwards the game's XINPUT_VIBRATION (two big-endian u16 at r5) to XInputSetState on the
  controller XamInputGetState last found (gXInputUser); zeroed at exit. Log: "rumble: L / R (...)", first three.
  Verified the game sends values (22615/0 in a wall scrape); not yet felt on a real controller.
- fps_cap 120 (settings, menu, NFSC_FPS_CAP for tests). With no NFSC_FPS_LIMIT the cap alone sets the vblank rate.
  Game time is delta-based (KeQueryPerformanceFrequency once per frame). 1440p free roam: about 85-90 fps.
- 120 FPS limits (free roam, 4060 Ti): x1 (720p) 93-113 fps, x2 (1440p) 78-96 fps; NFSC_READBACK_INTERVAL=1000
  changes nothing. CPU-bound: guest1 ~80%, GPU_Commands ~54% (Xenia's command processor), gpu-wptr ~45% (spin poll).

### DLC (2026-12-26)
- runtime/kernel/dlc.cpp: STFS (LIVE/PIRS/CON) packages for title 454107EC, content type 2, from <game>\DLC
  (NFSC_DLC_DIR) are unpacked once into the type-2 content folder with a .header (XCONTENT_DATA) and a .source
  stamp; then the normal content code lists and mounts them. Triggered by the first type-2 enumerate/open
  (the game enumerates type 2 on device 0 at boot). Reader tested on Linux against generated packages
  (consecutive and chained files, more than 0xAA blocks); not yet with a real package.
- Only the user's own packages: there is no unlock without them (the user asked; paid content stays paid).

### Online (started 2026-12-26)
- Main menu: ... QUICK RACE, CUSTOM MATCH, QUICK MATCH (Xbox Live modes); no System Link entry seen.
- NFSC_NET_PROBE=1 (+ NFSC_XNADDR=E6): cable up and user 0 signed in to Live (state 2). The game then
  sends XMsg app 0xFB (XGI) 0x000B0006 (XUserSetContext, 24 bytes) and crashes about 75 s in on guest
  thread 33: write to guest 0x18 in sub_82A83880+0x3B2 (r31=0x18, null base), from sub_82937B00+0x35B,
  sub_8294CE80. Something Live-side the game expected to be filled (an XGI/XLiveBase reply) is null.
- Needed for online: XGI sessions (XSessionCreate/Search/Join... via XMsg 0xFB), XLiveBase (0xFC), real XNet
  UDP/TCP sockets with XNADDR <-> IP mapping, QoS, and a matchmaking server of our own (Xenia Canary
  Netplay and its Xenia-WebServices REST server do the same for Xenia and are the reference).
- Progress (2026-12-26 evening). Test env for online: NFSC_NET_PROBE=1 NFSC_XNADDR=E6 NFSC_DNS_OVERRIDE=127.0.0.1
  NFSC_EA_LOCAL_SERVER=18220 NFSC_EA_SERVICE=127.0.0.1:18220; route: 5 rights from Career to QUICK MATCH, then A, and
  no more presses (A on "Connecting to EA Nation..." is Cancel).
- The game talks FESL (SDK 2.9.5.1, clientString nfs-360) to 18220, Theater to theaterPort, messenger to messengerPort.
  Working: fsys Hello/MemCheck, acct GetUserIdsByXuids (needs "userIds.{<xuid>}.userId", else it offers account
  creation, which needs Xbox Live billing), acct XBL360Login, fsys GetPingSites, Theater CONN/USER, messenger
  AUTH/RGET. After Theater LLST the game closes all three connections and goes back to the main menu without a
  message: the next thing to find. Quick Match is the FESL "pnow" (PlayNow) service in the SDK (resultType
  CREATE/LIST/JOIN/NOSERVER/NOMATCH, props.{games}, props.{reservation}); it never got that far yet.
- Theater message types in the game: KEEP LLST CONN RDAT HGAM KGAM LDAT RGAM UPLA HTSN USER UGAM ECNL ABUS GRST HACK
  PCNT EGAM PDAT EGRS DISC HXFR GREM HLST GLST HTRS PING PLVT GDET GDAT PENT RESV CGAM HMRQ QLEN HOMG EGRQ RCLM KICK
  UBRA HTFN RLST EGEG UGDE.
- Everyone has XUID 0xE000000000000001 and gamertag "Player" for now; online needs one per player.
- The disconnect after LLST is not about LLST (holding its answer 8 s changes nothing). Just before it the game makes
  XLiveBase (app 0xFC) calls 0x58004, 0x58020 (friends enumerate in Xenia's notes), 0x58004, 0x58037, each with a
  0x1E28-byte buffer and the same 0x82B9A070 pointer, then cancels an overlapped (XMsgCancelIORequest from
  sub_82A9CAD8, callers sub_829CFE70 / sub_82A305D8 / sub_82A30BE0 / sub_82A3E958) and closes all EA connections.
  Next: answer 0x58020/0x58037 properly (empty lists that complete) and find which overlapped it gave up on.
- (later) runtime/kernel/fesl_hooks.cpp prints the FESL SDK's own log (its logger at *0x82B9BB44, printf =
  vtable slot 3 = sub_829641D8; error = sub_82964390; assert = sub_829642C8). That showed the real failure:
  "ConnMgr: Unable to connect to Communicator/Msgconn service (-403)" then "... Gamebrowser/Theater service (-602)".
  So the messenger answers are wrong, not the Theater. The SDK logs messenger packets ID=1 (our AUTH answer),
  then requests with LIST=B (ID=2) and LIST=I (ID=3) and ID=4, but only ID=3 (RGET LIST=I) ever reached the
  socket. Next: work out what the Communicator expects after AUTH (keys it knows: TIID TITL USER SIZE RSRC DOMN
  RICH ATTR EXTR SESS PROD STAT XUID CHNG GROUP UID GSTR TYPE HOST ERRS NOREPLY SUBJ ENAB ADDR SECS DUPL;
  types RRSP BRDC EPGT RADM RGET GRSP USER PING GRVK GNOT RADD TCKL PSET USCH EPST ADMN PDEL RDEL RNOT PADD GINV
  ROST RDEM DISC RECV MLST AUTH SEND PGET), e.g. AUTH answered with TIID/DOMN/SESS, RGET with ROST lines.
- XLiveBase calls other than 0x58004/0x58007/0x58046 now return E_FAIL (Xenia does the same); that removed a
  friends-list assert (bufSize <= sizeof(XONLINE_FRIEND) * arraySize).
- Online free roam (friends' cars in Palmont City) is the goal after online races work; career events together
  are off the table for now (the user's call).
- (later still) Fixed so far: XFriendsCreateEnumerator (sub_82914AF0) returns an empty friends list; a
  second Communicator connect while connected (state 2) reports success (sub_829A15D8(this+76, 0x829A00E8, 0));
  a second GameBrowser connect (sub_82993428) while logged in sets state 3 and +1408 = 0. Values with spaces
  are quoted. The first Quick Match press now signs in fully (FESL, Theater CONN/USER/LLST/GLST/PCNT,
  messenger) with no errors and returns to the main menu; the second press sits on "Connecting to EA
  Nation..." with no new traffic (ConnMgr waits on something after GameBrowser connect state 5 -> 3).
  GameBrowser states: 1 connecting, 2 logging in (CONN/USER), 3 logged in (USER answer, sub_8298CB28),
  4/5 lobby list (sub_82990728 needs 3). Next: find what ConnMgr polls to finish (and why the first press goes
  back to the menu: maybe it expects a game list or a PlayNow "pnow" reply).
- Test route: start@60,75,120, down@165,170 (harmless; the first press after the menu appears is dropped),
  right x5 @178..210, a@218 (sign-in), a@245 (Quick Match again).

### Online: Quick Match reaches the search (2026-12-27 night)
- ConnMgr state machine (ChangeState sub_82A2A1F8): 9 = connecting services (StartConnections sub_82A2F380:
  Communicator 0x100, Club 0x300, GameBrowser 0x400, Achievements 0x800), 0xB = connected; 0xB's Enter
  (sub_82A30668) makes XLive request 1540 (sub_82916270, 1502-byte result) and went back to 9 when it failed.
  Hooked to answer empty (fesl_hooks.cpp). Now: Quick Match -> "GAME TYPE: Unranked Match" -> A -> "Searching
  for players...". GameBrowser listener notify on a second connect: sub_8298E5D8(this+68, 0x8298D878, 0).
- PlayNow (FESL "pnow"): Start (multi-packet; "size" = base64 length) -> answer TXN=Start id.id id.partition;
  then a server-initiated (0xC0) Status sent ~750 ms later (OnPlayNowStatus sub_82991B18 ignores ids other
  than this+360). Status: id.id, id.partition, sessionState (NEW 0 / ACTIVE 1 / COMPLETE 2 / ERROR 3 /
  CANCELLED 4 / DELETED 5), props.{} count, props.{resultType} (NOMATCH NOSERVER JOIN LIST CREATE),
  props.{games}.[] and props.{games}.N.{lid,fit,gid}, props.{avgFit}, props.{reasonString}.
  - findServer + NOMATCH -> the game sends a second Start with sessionType=resetServer (host; poolMaxPlayers
    8, poolTimeout 40, hostSetupTimeout 60); answering that with NOMATCH -> "Player search has timed out".
  - CREATE -> sub_8298F6D0 builds settings and calls listener slot 14 (sub_8298D8C8), but both game listeners
    (vtables 820B6950 / 820B6720) leave slot 14 as the base no-op (82615360 = blr): CREATE does nothing.
  - LIST (no games) -> sub_82991658 (join/list) runs; game still "Searching". Next: give resetServer a JOIN
    or LIST that names a game, i.e. make the hosting player create one (Theater CGAM) first, or find what the
    listeners' overridden slots (16, 20, 22, 23 / 9-12, 16, 17, 22, 23) expect.
  - (2026-12-27) Tried CREATE again: the game sends pnow Cancel and drops back to Game Type. CREATE is not
    the host path.
  - resetServer + JOIN (our server makes game N for the host): GDAT -> EGAM -> (EGEG) -> the game's
    Xb360Session::JoinSession: XSessionSearchByID (XGI 0xB001B; sub_82A843B8) -> XUserSetContext (0xB0006) ->
    XSessionCreate flags 0x2E = join (0xB0010; sub_82A83A38) -> XSessionJoinLocal? (0xB0012) -> Demangler
    UDP to the EGEG address (I/P, port 1000). With one instance that is itself, so it hangs on "Joining game
    session...". Before XGI answers existed, JoinSession failed -> ECNL -> "Could not join game".
  - XGI now: XamSessionCreateHandle/RefObjByHandle give fake handles; XSessionCreate (host flag 1) makes a
    session id (0x80...) + key + nonce; SearchByID returns one result for the id asked. The id the joiner
    asks for is 000000000000007F: GDAT/EGEG carry no session id yet (field name unknown).
  - Xb360Session (this ~B5E1D480): request queue at +188 (front slot pointer at +196), current request at
    +240, request type at +28: 0 = create as host (sub_82A3DBB0), 1 = join (sub_82A3E278). Turning a join
    into a create (EGEG HOST=1 -> net::TheaterHost(), hook on sub_82A3E4B0) fails with 87 (the join request
    has no host parameters), so that hook only logs unless HOST=1; leave it or remove it.
  - The real host path is Theater CGAM: built in sub_829DBD30, sent from sub_829DC230, called from
    sub_82950540. Next: find what calls sub_82950540 (the game deciding to host), then answer CGAM with a GID
    and make the host the one that creates the XSession, and give joiners the session id in GDAT/EGEG.
  - GameBrowser connect sub_82993428(this, flags): flags bit 0 = "game server" (stored at +152; bit 2 at +154).
    With it the connect calls sub_829513A8(this+128 object) = host setup: gets/creates the game object
    (sub_82950540 -> +1448/+1464), then calls this+8's vtable (slot 1 with timeout 14300, or slot 4 with
    +612/+676/+1168, picked by byte +292). ConnMgr passes flags 0, so the game never acts as a server.
    NFSC_EA_BE_SERVER=1 sets bit 0 (hook); then "GM: GameManager listening on port 1000" at sign-in.
  - Game server + PlayNow CREATE (NFSC_EA_HOST_RESULT=CREATE): the game no longer cancels; it stays on
    "Creating game session..." and sends nothing more (no CGAM, no XSession calls). Running the host setup
    again after PlayNow answers changes nothing. Next: find what CREATE + server mode waits for: hook this+8's
    vtable slots 1/4 to see which object it is, and trace sub_8298F6D0 past the listener call.
  - Host setup at sign-in, game server on: +292=0, so it calls the +8 object (vtable 8203B66C, slots
    829D3F00 829D3960 829D3A38 829D3C18 829D3C40: the Theater client) slot 1 with timeout 14300. That answers
    through sub_8294F410(this, port, result) with 127.0.0.1 : 18225 (the Theater connection), which goes to
    the +1444 object's slot 4 (+1452 = address). So the host knows its address; nothing else is missing there.
  - Game server + JOIN: GDAT answered, the game reads its own XnAddr and shows "Could not join game"
    without sending EGAM (a server does not join a game like a player).
  - Game server + CREATE: waits on "Creating game session..." with nothing more to send. Best guess: a
    server waits for players, i.e. a second client doing PlayNow -> JOIN -> EGAM, and the server getting
    EGRQ. Next: run two copies (separate save/data folders, the second without NFSC_EA_BE_SERVER and with
    NFSC_EA_SERVICE pointing at the first copy's server) and see if the host gets EGRQ.

- (2026-12-27) Two copies on one PC (docs/run-env-online-two-copies.txt; the build script's
  NFSC_SECOND_COPY, P2_ settings, NFSC_BIND_IP 127.0.0.1/127.0.0.2, NFSC_XUID, NFSC_GAMERTAG):
  host (Custom Match, CREATE) waits on "Creating game session..."; the friend (Quick Match, findServer)
  gets JOIN to the host's game, GDAT, EGAM -> server sends the host EGRQ -> host logs
  "Game not found in GameManager!" (TID 0, LR=1, GR=1). So the host's GameManager has no game 1: it was
  made by our server, not by a Theater CGAM from the host. The GameBrowser connect gets flags 0x1 from the
  game itself (NFSC_EA_BE_SERVER changes nothing). Next: make the host send CGAM (Theater create:
  sub_829DBD30, called from sub_829DA480, which is only reached through a vtable) or find how the
  GameManager adds a game, and answer CGAM with the GID the server already made.

- (2026-12-27, later) Two copies, host gets JOIN (no CREATE, no NFSC_EA_BE_SERVER; NFSC_EA_PUSH_CGAM=0):
  the host EGAMs its own game, gets EGEG (HOST=1), XSessionSearchByID + XSessionCreate (join) - then the
  friend's EGAM makes the server send the host EGRQ and the host crashes: sub_829970C0 (EGRQ) ->
  sub_82A01D58(GameManager, request) -> sub_829FF9B8(GM+276, -1, 0) returns 0 (no free player slot), and it
  writes +36 of it. GM+276 is the host's player pool, which only the real create-as-host path sets up, so
  joining one's own game is a dead end. A pushed CGAM (TID 0) is ignored. Games now hold 8 players
  (poolMaxPlayers=1 is the PlayNow pool). Next: find what fills GM+276 (the GameManager's host create) and
  what calls it; that is the path a host must take, and it is what sends CGAM.

- GameManager game objects: sub_82999810(GM, ...) allocates one (2528 bytes, list at GM+500) and
  sub_82A017C0 sets it up (player pool at +276 via sub_829FF760). Its callers sub_8299AE98 (flag 0) and
  sub_82A0FFC8 (flag 1, 28775) are reached only through vtables. In the two-copy run neither copy called
  sub_82999810 at all, yet the host's EGRQ handler (sub_829970C0) found a game (sub_82997020) and crashed on
  its empty pool. So the game it finds is not a GameManager-made host game. Next: hook sub_82997020 to log
  what it returns and from which list, and find who calls sub_82A0FFC8 at runtime (log the vtable that holds
  it: scan the image for 0x82A0FFC8 like the CGAM scan in sub_829513A8's hook).

- (2026-12-28) Method traces (runtime/kernel/online_trace.cpp, NFSC_ONLINE_TRACE=1) in the two-copy run, host
  getting JOIN: GameManager (object B5E3B880/B5E3B884, multiple inheritance; main vtable 82038C84) is used
  through sub_8294EEE8() (returns its interface). The join is interface slot 9 (offset 36) = sub_8299B220,
  called by the game's online layer sub_826311E0 (82631248); then slots 11 (829947D8), 12 (8299A888) and the
  Theater game object B5E46930 (vtable ~8203BDA4: slot 12 829DA818 sends EGAM; the CGAM builder 829DBD30 is
  its slot 15 and is never called). sub_8299AE98 (makes a game with flag 0) is GameManager vtable entry
  82038CCC, i.e. interface slot 11 (offset 44) if the interface vtable starts at 82038CA0: no caller of
  sub_8294EEE8 in the game layer (ppc_recomp 259-263) or the SDK (358, 381-384, 390) uses offset 44; they use
  4, 8, 12, 36, 52 (slot 13 = 8299A890), 72, 76. The 82A0FFC8 class (vtable around 8203F904..8203F96C,
  82A0FFC8 at 8203F964) had no calls in either copy: its object probably isn't made. Next: find what makes
  that class (its constructor stores the vtable address) and what calls sub_8294EEE8 + 52 when hosting.
- The 82A0FFC8 class has vtables 8203F86C (main; 82A0FFC8 is entry 8203F964 = slot 62) and 8203F850. The
  only code that stores those addresses is sub_82A0EC38, which is itself slot 32 of 8203F86C (an init or
  reset method), so the object is made somewhere else (an allocator plus an inlined constructor, or a copy).
  None of its methods ran in either copy, host or friend. The host-side game object is never made in our
  runs, whichever answer PlayNow gets. Next idea: find what the real EA server sent to a host. With no
  captures, the GameBrowser connect's "game server" flag and the PlayNow CREATE path are the leads.

## Online free roam, own netcode (started 2026-12-28)
- Plan (like NFS Underground 2 Revived, which runs its own server, not EA's): read the player's car state each
  frame, send it to the other copies (relay server or direct), show remote players as cars driven by those
  updates; later names, races from free roam.
- runtime/kernel/netplay.cpp: NFSC_POS_SCAN=<s> snapshots committed guest memory twice a second apart and logs
  car bodies (a moving position with its velocity stored near it); NFSC_POS_LIFT=<s> then logs each body's
  speed in mph every 2 s, to match against the speedometer in the screenshots.
- Found (Quick Race, Chevelle): the player's body is at A0B5F4C0 = position (x, y, z; z up, metres), with the
  velocity right after it at A0B5F4D0 (m/s). Its speed matched the HUD over 6 screenshots (90/74/64/73/45/33
  vs 87/72/62/74/48/35 mph). A second copy is at A0B57EE0 (velocity at A0B580B0). The opponents' bodies look
  the same (e.g. A0B0BE80 / A0B28310).
- Body block (rigid body, made by sub_82253440 with r3 = the block; per frame the position is written by
  sub_8216DB60 from 82267660): +0x00 four constants, +0x10/+0x20/+0x30 rotation rows (x, y, z, 0; z up),
  +0x40 position (x, y, z, 1), +0x50 velocity, +0x70 another velocity copy, +0x90 maybe angular velocity;
  later in the same object, Attrib instances of the car's pvehicle record. Physics readers: sub_822780E8,
  sub_8229A068.
- netplay.cpp hooks sub_82253440: a body made through the player-car loaders (825330C0 in races and free
  roam; 8211D028 also used for the free roam car) is the player's (nfsc::netplay::gPlayerBody). Opponents
  load through 823BCEA4, traffic through 82118128 / 82124D9C. NFSC_NET_TRACE=1 logs the bodies made and the
  player's position and speed every 2 s. Verified in a race (first body, speed matches) and free roam (the
  body follows the drive; replaced when the player's car is rebuilt).
- Correction: in free roam the player's car loads through 825330C0 too; 8211D028 is the crew wingman (so the
  earlier "free roam tuning works" was the wingman). Tuning in free roam is off again: giving the player's
  car copies there crashed the traffic code (sub_82125900 -> sub_821615A0, null object), reproducibly.
- Sending and showing (netplay.cpp): NFSC_NET_PORT / NFSC_NET_PEER (UDP). The player's body (rotation rows +
  position, velocity; guest bytes) goes out ~30 times a second from the hook on sub_82266A80 (per frame and
  car: copies the simulation's matrix at *(this+40) into the body at this+32 +0x10). The receiver takes over
  the first traffic body (loaded through 82118128) and, after that copy, writes the received matrix and
  velocity into both the body and the simulation's matrix. NFSC_NET_TEST_AHEAD=<m> instead puts it that far
  ahead of the local car. Verified with two copies in free roam: both receive each other's state, and with
  the test offset a car sits 12 m ahead of the friend copy's car in every screenshot.
- Real positions verified too (2026-12-28 14:40): friend copy parked at the start, the other copy driving
  straight ahead; the friend's screenshots show the other car start on top of it, drive off ahead, and
  stop ~40 m away where the other copy hit something (its log: 326 -> 315 -> 286).
- Between updates the other car is carried along its velocity (dead reckoning, up to 0.5 s); if the game
  stops updating the borrowed traffic body for 1 s, the next traffic body updated takes over (logged as
  "the other player's car now uses traffic body ..."). Verified again with two copies (no crash; the
  friend's view follows the other copy 326 -> 321 -> 295 -> 286).
- Joining (2026-12-28): settings from NFSC_NET_PORT / NFSC_NET_PEER or nfsc-data/netplay.ini ("port=40001",
  "peer=host-or-ip:40001"). Port only = host: waits and answers whoever sends to it, so only the host
  forwards the UDP port. The peer can be a host name. Verified with two copies (host log: "a friend joined
  from 127.0.0.1:40002"; each shows the other's car).
- UPnP (2026-12-28): when hosting (and unless NFSC_NET_UPNP=0 / "upnp=0"), the host asks the router to
  forward the UDP port: first Windows' NATUPnP (IUPnPNAT static port mappings), then its own SSDP search +
  router description + SOAP AddPortMapping (WANIPConnection 2/1, WANPPPConnection 1). Each step is logged.
  On the user's PC (UPnP on, ASUS-style router) Windows' service still finds nothing, but the direct
  search works once it is sent from every IPv4 address (bound socket + IP_MULTICAST_IF per address; the
  default multicast interface was a virtual adapter): "the router now forwards UDP port 40001 to this PC".
  (scripts/nfsc-build.ps1 also has NFSC_NET_DIAG=1 to write dev/logs/nfsc-net-diag.txt with the network
  profile, firewall rules and SSDP service; not yet seen run.)
- Later, for the relay server (option 3): the user asked to look for a free cloud tier that's worth it, or
  a really cheap but good server.
- The friend's own car model (2026-12-28): car records (pvehicle) are looked up from 82114D10; the player's
  through 825330C0 (key D6334437 in the test save), the free roam crew wingman's through 8211D028 (BB9B2938).
  The packet now carries the sender's record key; the receiver loads its wingman with the friend's record
  (if this game has it; else the wingman keeps its own) and shows the friend on the wingman's body (made
  through 8211D028), falling back to a traffic car with no wingman. Verified with two copies: "the wingman's
  car is the friend's (record D6334437 instead of BB9B2938)"; the friend copy shows a second RX-8 beside
  it that then drives off. The paint and parts are the record's stock ones (black), not the friend's own.
  The friend must be connected before free roam loads (the wingman is chosen then).
- Paint and parts (in progress, 2026-12-28): the car record keys are Attrib hashes of the car names
  ("rx8" = D6334437, "chevelle" = 03E07E4E), so the record is the stock car; the look comes from the save.
  The save's car list (FECarRecord, 0x14 bytes: handle, FE key, vehicle key, filter bits, customization
  index byte, career handle byte, AAAA) was at A1593CA4 (200 entries) in one free roam run: the player's
  career car is entry 0x8A (rx8, filter 000F0002, customization 0x1F, career handle 00); the crew wingman's
  is 0x8B (7076AC12, filter 000F0080, customization 0x20). The customization records (installed parts,
  paint) aren't right after the car list. A read trap on the player's customization byte (A159477C) the
  next run caught nothing (probably a different heap layout; that run was also shorter). Tools: netplay.cpp
  NFSC_FIND_VALUE=<hex,...> + NFSC_FIND_AT=<s> (find words), NFSC_DUMP_RANGE=<from>-<to> (dump).
  The list sits in an object at list-0x14 (vtable 8206FF44) with two pointers at list-0x10 / list-0x0C
  (A15B9378, A15BE270), heap blocks with allocator headers (prev, next, 00220000, sizes) around it. The
  region they point into holds linked nodes (vtables 820B6300 / 8206FE30: hash, FFFFFFFF, ..., next, prev)
  and two sparse records 0x11B4 bytes apart, each starting with rx8 then 00010000 / 00020000 and otherwise
  zero (A15BA640, A15BB7F4): maybe per-slot garage or ride records, not yet understood. NFSC_FIND_CARLIST=1
  (with NFSC_FIND_VALUE / NFSC_FIND_AT) finds the list, what points at it and dumps the owner's targets.
  Customization shop route (test save): ...a@175, right@195, right@199, a@204 (Customization; starts on
  PERFORMANCE), right@214, right@220 (AFTERMARKET), a@226 (Parts menu on HOOD, list on STOCK; BEAST below).
  Memory diff tool: NFSC_DIFF_AT=t1,t2,t3 (one full snapshot + a stable-word bitmap; changed at t2 and
  steady, back at t3; then clusters per 64 KB, pointer-table entries, and the changes in quiet blocks).
  Hood Stock -> Beast -> Stock (down@236, up@243, NFSC_DIFF_AT=232,239,247): ~3,800-47,000 words change
  and go back (render data and allocator churn). False leads so far: B5BAF710 (allocator pools at
  82C63420.., not parts), B57DA6D4 7AF/1EBB (sound system ids; "sound\PFData\CB_Mus_0.mus" nearby).
  Purchase flow (screenshots): parts list -> A adds to cart; Start opens the Shopping Cart (AutoZone list of
  slots: category, description, price; A "Order Parts", X remove, Y remove all); A asks "Are you sure you
  want to purchase all of these parts?" with Cancel highlighted (down then A for OK).   Correction: the test save is copied fresh for each run (every run starts at 10,200 cash with the hood in
  the cart unbought); the menus just open on whichever category is highlighted.
  What buying the Beast hood changes (NFSC_DIFF_AT=248,263; route ends start@246,a@252,down@255,a@258):
  cash at A15B7D88 (0x27D8 -> 0x1CE8, in the save's player block: 00000003 21AAAAAA <cash> 00000005); a record
  at A15B8320 tagged with the career car handle 0x8A gains the 16-bit price 0x0AF0 and a count 0 -> 1 (money
  spent on this car, not the parts); a (key16, index16) table at A15AB3A0 (the shop's item list, rebuilt).
  Nothing changes in A1594C00-A15A0000 (after the car list) at the preview or the purchase, so the parts
  aren't kept there. The purchase doesn't write a parts list at all: the shop edits the car's live parts
  during the preview and keeps them.
  Preview diff (NFSC_DIFF_AT=232,239,248, down@236 up@243) with part-pointer/part-number filters: outside UI
  lists (A12E/A12F, stack 7015) only four pointers move, 4000A67C / 400136B4 / 400233B4 / 40036DD4, into
  0x80-byte render records at 82C8xxxx (mesh header, size, vertex pointers, 8 texture pointers, 20000002
  00000001 0000EA6B). A write trap on 4000A67C shows sub_826D9370 stepping it through the list every frame
  (render-list walker; stack 8250A278 82509AD0 824EDBE4 8246947C 8251BFEC 824EFA44 824F0430 824E9A60
  8250ACA4 82452D34), so it's a "current mesh" field, not the part choice.
  FOUND (2026-12-29): the player car loader sub_82532BE8 calls sub_821150A8(r6 = car key, r7/r8 = setup on
  the stack) right before building the car (lr 82533090). In free roam the car's part list is a block of
  16-bit part numbers (FFFF = empty slot) at A0B5BF10 (heap block, header 00220000 00000440 0000042C), the
  only copy in memory (NFSC_FIND_VALUE=0BEE0BEF). Stock RX-8 starts 0BE7 FFFF x21 0BE8 0BEE 0BEF 0BF0 ...
  The numbers index the parts database, so they're the same on both PCs: what netplay should send.
  NFSC_CAR_ARGS=1 logs the call. CONFIRMED: after buying the Beast hood and driving into free roam, exactly one
  number changed: short 78 of the list (byte +0x9C) 0x0CB9 -> 0x0CBA, so slot 78 is the hood and part numbers
  run in shop order. The shop's (number|0x8000 flag, item) table at A15AB3A0 uses the same numbers.
  DONE (netplay parts): each copy keeps its own record from the player car call (sub_821150A8 at lr 82533090:
  r6 key, r9 0x4B, r10 record, 0x41C bytes copied) and sends it about once a second ("NFSP" packet). The
  free roam wingman (sub_8211CE30, call at lr 8211CFFC, passes r9 = r10 = 0) gets the friend's record in
  r9/r10 (a guest buffer from kernel::AllocateObject). Only the parts: also swapping r6 to the friend's key
  made the wingman code reject the car and rebuild it every frame (4,689 times); a guard stops giving parts
  if the wingman is rebuilt more than 8 times in 5 s. Verified with two copies and NFSC_NET_PARTS_TEST=78=0CBA
  (the sender's copy gets the Beast hood): copy 2 built the wingman once, no loop, no crash, and the 0CBA0CDA
  word shows up next to the wingman's body (A0ABEE0C). Not yet seen on screen (the camera faces your own car),
  and paint is not checked yet (it should be in the same record: after the part numbers there's a block like
  01000000 00001C46 00001C4D 3F800000 3F800000 ...). NFSC_NET_PARTS=0 turns it off.
  NOT VISIBLE (2026-12-29): with the wingman as the puppet (body A0ABDEE0, written every frame, 38 log lines),
  nothing shows on screen at any test offset (NFSC_NET_TEST_AHEAD=-1, NFSC_NET_TEST_SIDE=3.5,-3.5,6,-6 cycling
  every 20 s, NFSC_NET_TEST_FACE=1 turns it round). Traffic-body puppets did show (12 m ahead, earlier). So
  the wingman is either not drawn while it is "away" or drawn from another matrix. Guessed paint slots for
  the test: 91 and 109 (1C46 -> 1C47; paint parts look generic, 0x1Cxx, unlike the RX-8's 0x0Bxx-0x0Dxx).
  (Old) Next: a netplay packet with the list, and write the friend's list into the wingman's car when it loads
  (find the wingman's equivalent call; car-args only saw the player at lr 82533090 and traffic at 82118100).
  (Old note) Better next step: find the parts by code, not by diffing: the function that turns the save's customization
  into the car's part list (MW's FECustomizationRecord::WriteRecordIntoRide / RideInfo::SetPart). Look for a
  routine called from the player car loader 825330C0 that loops over ~0x8B slots, and trap the car's
  part-table writes there.
  Next: diff a purchase instead of a preview (Beast hood into the cart and bought: the saved
  customization record and the cash, 10200 = 0x27D8, change and don't change back), first screenshot the
  cart / purchase screens to make the route.
- Next: a car that's sure to stay loaded (or make one: traffic far from the local player may be culled),
  the other player's own car model instead of a traffic car, stop its AI, names over cars, connecting over
  the internet (a relay or direct with port forwarding), more than two players.


## Tuning (works, only the player's car, 2026-12-28)
- runtime/kernel/tuning.cpp/.h + the TUNING page in render/video_menu.cpp (F9, Back + X, or Y on the game's
  Customization > Performance page): 35 settings saved to nfsc-data/tuning.ini. NFSC_TUNING_TEST="i=v,..."
  sets test values (and stops saving); NFSC_TUNING_LOOKUPS=1 logs the part lookups; NFSC_TUNING_TRAP=1 logs
  the drivetrain's transmission instances (sub_8248B810, r3 = instance) and their final drive.
- Attrib: keys = lookup2(name, 0xABCDEF00); sub_82192B60(classKey, collectionKey) = FindCollection (calls
  sub_82195000 = class GetCollection); sub_8218D560(collection, key, index) = attribute pointer. Collection:
  +0 entry table (12-byte entries, often none), +4 entry count u16, +8 refcount u16, +12 parent, +16 key,
  +20 class, +24 layout (the values; instances keep instance+4 = layout and read it directly, e.g. the
  transmission's FINAL_GEAR at layout+128), +28 flags. RefSpec (sub_82192F40): +0 class, +4 key, +8 cache.
- A race load: (1) all cars are loaded through the part objects (sub_8249C000..E000; part ctor e.g.
  sub_8249D5B8 = transmission: instance +0 = FindCollection result, +4 = its layout); (2) the cars that drive
  are made through 82480034, in two passes (via 82536A40 and 821815B4), player first in each. The physics
  reads the pass-2 instances. The hook gives the first lookup from each distinct call chain after a load (the
  player's) a private copy (header + entries + 8 KB of layout, in the kernel object arena, refcount pinned),
  tuned; repeats of the chain (other cars, same model included) get the shared stock collection, which is
  never changed.
- Verified: final drive 300% -> the player's Chevelle tops out at ~56 mph in 5th; both drivetrain instances
  read the copy (12.60), the other cars' instances the stock values.
- Free roam: no making pass; the car you drive is loaded through 8211D028 (traffic through 82118128, the menu
  car through 825330C0, race opponents through 823BCEA4), so lookups through 8211D028 count too (verified:
  the free roam car's drivetrain reads the copy, final drive 3.25 -> 9.75). The hook starts over after 10
  quiet seconds or when a load follows the making pass.
- Also verified: power 200% (index 0) -> 105 mph in 4th 13 s after the start (stock ~80 in 3rd); every other
  setting changed at once (indices 1-6, 14-34) -> builds, loads and races normally.
- Not checked: pursuits / cops spawned mid-race (they would only count if made through 82480034 by a call
  chain not yet seen since the load); the other settings one by one.

## One car per friend (2026-12-29)
- CORRECTION: the "free roam wingman" (built through sub_8211CE30, lr 8211D028 / 8211CFFC, key BB9B2938) is
  the cop manager's car: BB9B2938 = attrib key of "copmidsize"; the caller sub_8211CC68 asks for
  "copmidsize" (manager B6014110, vtable 82067DC4) and gets 0 back. It is built ahead of a chase and not
  drawn, which is why the friend's car never showed when puppeted. sub_8211CE30(r3 = manager, r4 = car
  name) hashes the name with the attrib hash (sub_8218FF78) to the car key. The record swap for it in
  tuning.cpp is now behind NFSC_NET_COP_SWAP=1, and netplay no longer uses that body.
- Now: the first traffic car built while the friend has no car on the road (sub_821150A8 at lr 82118100)
  gets the friend's car key in r6 and their parts in r9/r10, and the next traffic body (82118128 chain) is
  the friend's (gNextTrafficIsFriend; puppet preference via gWingmanBody). Works without a crash or a
  rebuild loop ("building a traffic car as the friend's car D6334437 with their parts (was 7DBE89DD)"),
  and the body is updated every frame (11,400 frames), but it is NOT drawn either: the friend copy parked
  at the start with NFSC_NET_TEST_AHEAD=12 shows an empty road. Traffic cars are built into a pool at
  free roam start and drawn only once the traffic manager puts them on the road; the earlier visible tests
  borrowed a car that was already on the road. Next: find how the traffic manager activates a pooled car
  (or wait until ours is activated and only then puppet it), or spawn on the road ourselves.
- Test helpers: NFSC_NET_TEST_AHEAD / NFSC_NET_TEST_SIDE ("a,b,..." metres, cycling every 20 s) /
  NFSC_NET_TEST_FACE=1 (turned to face us); NFSC_SPAWN_LOG=1 logs sub_8211CE30; NFSC_SPAWN_TEST=<name>
  spawns an extra car through it (not reached: the game's only call returned 0).
- WORKING (2026-12-29 11:53): the friend's car shows on the road. sub_82117FD8(r3 = traffic manager, r4 =
  car key, r5 = may build) is how traffic gets a car; a request is look up (r5 = 0) -> build (r5 = 1) ->
  take (r5 = 0) for the same key. When the friend has no car on the road, one whole request is taken over
  (r4 = the friend's key in each call; parts given in sub_821150A8 while it builds). Cars wait in the pool
  at the map origin until traffic puts them on the road; the friend is shown only on a friend car that is
  on the road (|x| + |y| > 50), and let go when it goes back to the origin. Log: "traffic put the friend's
  car on the road (body A14AC010 at 3295 68)"; the friend copy, parked at the start with
  NFSC_NET_TEST_AHEAD=12, shows a red RX-8 on the road ahead in all five screenshots. Oddities: it sits
  further than 12 m and shows its back although NFSC_NET_TEST_FACE=1 (the drawn position/turn may come from
  another matrix for traffic, or traffic moves it after our write). Hood and paint not confirmed yet (seen
  from behind; the paint test 1C46 -> 1C47 may be a similar red). NFSC_TRAFFIC_LOG=1 logs the requests,
  NFSC_TRAFFIC_WATCH=1 logs where traffic cars are without moving them, NFSC_NET_FRIEND_CAR=0 turns it off.
- FOLLOWS THE FRIEND (2026-12-29 13:20): with no test offsets, copy 1 drove forward ~36 m and turned left
  (its position in copy 2's log: 3406.8,326.4 -> 3408.6,290.7 -> 3392.7,301.0 -> 3338.7,312.1); in copy 2's
  screenshots (parked at the start, facing -y) the friend's red RX-8 is ahead at 280 s, further at 284 s,
  off to the right (= -x, west) at 292 s, and gone behind the buildings after that. So the drawn car does
  follow the network position. (Why NFSC_NET_TEST_AHEAD/FACE had no visible effect on it is not known.)
  Copy 1 shows copy 2 the same way (puppet body A0AC3130). Hood and paint still not seen up close.
- Close-up attempts (2026-12-29 13:36, 13:54): scripted driving can't aim the camera at the friend's car:
  copy 1 turning (steerleft went toward +x, hidden behind copy 2's own car in its view), then copy 2
  turning round (its camera then faced another street). Hood/paint still to be seen; easiest in a real
  session, or with a camera helper.

## Names over cars (2026-12-29)
- Camera: NFSC_CAM_SCAN_AT finds world-to-view matrices that put the player's car 2-25 m away. The game keeps
  many identical copies: static ones at 82C6D5E0, 82C6DAC0, 82C6F4C0, 82C72410 ... 82FD2120 (row-vector,
  translation in row 3) and heap ones at 4001ADE0 / 40057740 (column-vector). View space: x right, y down, z
  forward (the player's car at 4.6 m: (0.00, 1.07, 4.59)).
- render/name_tags.cpp: a layered, click-through window owned by the game window draws "<name>  <distance> m"
  above the friend's car (netplay FriendTag: the friend's on-road traffic body + 1.6 m), projected with the
  view matrix at NFSC_TAG_VIEW (default 82C6D5E0) and tan(half vertical FOV) NFSC_TAG_TANY (default 0.58,
  fitted: with 0.39 the friend car sat ~200 px left of and level with the tag; both errors scale by ~0.67).
  The name is the sender's NFSC_GAMERTAG or "name=" in netplay.ini (default "Player"), sent in the parts
  packet. NFSC_TAG_LOG=1 logs where the tag goes in the game picture's pixels; NFSC_NAME_TAGS=0 turns it off.
  The test screenshots (game frames) don't include this window, so the drawn tag itself is not seen yet.
- SEEN (2026-12-29 16:40): NFSC_TAG_SNAP_AT=255,265,275,290 (friend copy) saves the game's own frame with the
  tag drawn in at the overlay's position (window::CopyFrame; a screen copy showed whatever window was on top).
  "Host 41 m" sits right above the friend's red RX-8 at 41 m; with the friend still at the shared start,
  "Host 4 m" floats above our own car. The tag in these saved frames is drawn at the window's scale, so it
  looks small on the 2560x1440 frame; on screen the font is the window height / 36.

## Portable build and friend setup (2026-12-29)
- nfsc-build.ps1 -BuildOnly (no test run) and a portable mode (-Portable, NFSC_PORTABLE=1, "portable=yes" in
  dev\portable.txt, or no Visual Studio C++ tools): Microsoft's C++ library and Windows SDK via xwin (only with
  NFSC_ACCEPT_MSVC_LICENSE=1 or "accept-msvc-license=yes"; splat --use-winsysroot-style --preserve-ms-arch-notation
  --disable-symlinks, since symlinks need admin), portable CMake / Ninja from GitHub, embeddable Python 3.12.8,
  MinGit if there's no git; INCLUDE/LIB point at the xwin folders; tool paths with forward slashes (CMake wrote
  the RC path with backslashes into CMakeRCCompiler.cmake: "\U" escape); CMAKE_TRY_COMPILE_CONFIGURATION=Release
  (xwin has no debug CRT). On a PC with Visual Studio the forced portable build goes to build-p / build-tools-p.
  Patches are applied with git apply in PowerShell (no sh).
- fxc: the Windows SDK build tools NuGet packages (10.0.26100-28000) don't have it. third_party/xenia-gpu/
  prebuilt-shaders.zip (Xenia's own shaders compiled with fxc, BSD) is used when fxc isn't found, or with
  XENIA_USE_PREBUILT_SHADERS=ON ("prebuilt-shaders=yes" in dev\portable.txt). A build with fxc writes the
  shaders it compiled to dev\xenia-shaders.zip (repack with forward slashes before committing).
- Tested on the user's PC (forced portable, prebuilt shaders): tools set up in ~1 min (xwin ~1 GB), nfsc.exe
  built from scratch in 2.8 min (693 steps), test run rendered normally. Not yet tried on a PC without
  Visual Studio or the Windows SDK.
- scripts/friend-setup.ps1 + "Friend Setup.bat": picks the disc image, asks for Microsoft's licence (when there's
  no Visual Studio), extracts with extract-xiso, takes nfsc-src.zip from its folder (or the repo's main branch),
  builds with -BuildOnly, writes nfsc-data\netplay.ini (name, host or join) and the Play bat. docs/PLAY-ONLINE.md.

## Playing from the disc image, launcher (2026-12-29)
- Files the game folder lacks are read in place from the image (NFSC_ISO): `iso::Locate` gives the absolute
  offset and size, `OpenFile.iso/base/isoSize` in file_imports.cpp, reads seek to base + position and are
  clamped to the size; size/attribute queries use the stored size. No iso-cache copy any more (the game opens
  ZZDATA0-9, about 4.2 GB, at boot). Tested with an empty game folder (dev\iso-only-game): main menu at
  150 s, free roam at 290 s. Only miss: ZZDATA11.BIN, which the game probes for and isn't on the disc.
- `scripts/iso-read.ps1` (Export-FromIso): PowerShell XDVDFS reader for one file in the image's top folder.
  The friend setup takes only default.xex with it (extract-xiso is gone) and records the image path in
  nfsc-data\iso-path.txt. nfsc-build.ps1 takes default.xex from an .iso in the folder when it's missing;
  dev\xex-from-iso-test.txt makes it re-read and compare (logs "xex-from-iso test: ...").
- `runtime/launcher/launcher.cpp` -> "NFSC Launcher.exe" (CMake target nfsc-launcher, built after nfsc and
  copied to dev\). Builds via friend-setup.ps1 -FromLauncher when nfsc.exe is missing, -Rebuild when the
  nfsc-src.zip next to it is newer than dev\nfsc-src.zip; then starts nfsc.exe with the Play bat's settings
  (NFSC_ISO from iso-path.txt or any .iso in the folder), log to dev\logs\nfsc-play.log.
- Not tested yet: the launcher itself and the whole kit on a clean PC.

## Join codes and the relay (2026-12-30)
- `runtime/net/relay_core.h`: relay protocol (NFSR register / NFSL member list / NFSF forward), rooms of 8,
  20 s expiry, 64 KB/s forward cap per member, only registered members get forwarding. Server:
  `tools/nfsc-relay` (CMake target nfsc-relay, also g++ on Linux; tested here with Python clients).
- netplay.cpp: `code=` / `relay=` (NFSC_NET_CODE / NFSC_NET_RELAY). Host with a relay: random 6-letter room
  code (NFSC_NET_TEST_HOST_CODE fixes it); without: 10-letter code = public IPv4 + port from UPnP
  (IStaticPortMapping::get_ExternalIPAddress or SOAP GetExternalIPAddress). Code -> nfsc-data\join-code.txt.
  sendOut(): direct to gPeer, plus through the relay when nothing came directly for 3 s or the friend's
  Packet.flags bit 0 says ours don't reach it directly. Packet gained `flags` (both sides must match builds).
- Status line (StatusLine(), drawn by name_tags.cpp in a second layered window, logged as "status line:"):
  join code while hosting, "<name> connected" for 8 s (+ "through the relay"), "Lost contact with <name>".
- Test env: copy 1 NFSC_NET_TEST_RELAY_PORT=40000 (in-process relay) + NFSC_NET_RELAY + HOST_CODE; copy 2
  P2_NFSC_NET_CODE + P2_NFSC_NET_RELAY + P2_NFSC_NET_TEST_NO_DIRECT=1 (drops direct packets). Passed: copy 2
  got everything through the relay, copy 1 directly; traffic took the friend's car on both.
- Friend setup asks for the join code (or an IP); `relay.txt` next to it adds `relay=`.

## Up to 8 players (2026-12-30)
- Packet and PartsPacket end with `sender` (random player id, gMyId). gRemotes (by id, under gStateLock)
  holds each friend's state, parts, name, car body; seq dedupe (direct + relay copies); players silent for
  60 s are dropped and their cars left to traffic.
- gPeers: addresses we send to (host when joining; everyone who sends when hosting; everyone NFSL lists).
  Without a relay the host passes each player's packets on to the others (sendOut with skip = sender).
  With a relay: direct to each address, plus the relay (whole room) while any address wasn't heard for 3 s
  or any friend's Packet.flags bit 0 ("I hear everyone directly") is clear.
- Cars: the traffic hijack picks the friend who waited longest (needs parts, no car on the road for 2 s),
  every 1.5 s at most; gFriendRequest / gNextTrafficFriend carry the friend id, gFriendBodies maps body ->
  id; sub_82266A80 puppets each body from its owner's state. The plain-traffic fallback puppet and the
  NFSC_NET_TEST_CONTROL test are gone.
- Name tags: one Label window per friend (7), FriendTags(); snapshots blend all of them.
- Test runner: NFSC_EXTRA_COPIES=<n> starts copies 2..n+1 (Pk_ settings, test-frames-k, nfsc-runk*.log).
- Three-copy test (host + relay; copy 2 relay only; copy 3 normal), all driving: everyone met, copies 2 and
  3 each had both friends' cars on the road with tags. On the host the third player's car was built but
  traffic hadn't placed it by the end (placement waits for traffic to spawn; the host drove only briefly).
  Same car model for every player works (each request builds its own car). NFSC_TRAFFIC_LOG=<n> logs n calls.

## Why a friend's car takes ~2 minutes to appear (2026-12-30)
- The spawner sub_82119C68 (manager B6014F70, called from the timer event handler sub_82117858) runs ~4/s
  even when parked and asks for a car every time (NFSC_SPAWN_STATS=1). The request sub_82117CF8 ->
  sub_82117FD8 gets the friend's car back at once (look-up returns it, or the build call returns the same car).
- sub_82117CF8 then asks the car's virtual +112 (sub_8247EFC8): busy if the object at car+84 isn't "done"
  (its virtual +8 = sub_824C81E8: done = obj+64 child exists, child byte +12 == 0, child->vt8() == 1, which
  looks like a resource load state), or car+88's vt4, or car+80's chain. +84 stayed not done for ~120 s
  after entering free roam in every run, however early the car was built; then placement succeeded at once
  (trace: 825EFFB0 ... 82118EF8 called, returned 1). NFSC_REQ_TRACE=1 logs this.
- Calling the +84 object's vt8 ourselves seemed to change behaviour; only read it. Showing a friend on their
  pooled body (NFSC_NET_PUPPET_POOLED=1) draws nothing: pooled cars aren't drawn.
- Next: what loads obj+64's child (car streaming); whether a timer gates it; or a stand-in traffic car.
- Stand-ins (default on; NFSC_NET_STAND_IN=0 off): a plain on-road traffic car (gTraffic) is puppeted as a
  friend whose own car isn't on the road (Remote::standIn), name tag included; let go as soon as their own
  car is on the road (realShown) or traffic takes it back. Test: the host (driving) got a stand-in at once
  and switched to the real car 80 s later; the parked copy had no traffic on the road near it, so no
  stand-in, and its real car still took 120 s. Friend-car requests while it loads: once a second.
- 2026-12-31 run (fresh watcher start): the friend's own car was placed 3.0 s after contact (stand-in at
  2.8 s). At 1.1 s car+84 = B6011D50, its +64 child B602B450 (vt 820ADB04, +8 fn 8259DE50; words +36 = 1,
  +40 = 3, +44 = 01000002). So the wait varies from ~3 s to ~120 s; a slow run's child words are needed
  to see what it waits on (NFSC_REQ_TRACE=1 logs them every 5 s).
- Two more runs after restarting the watcher: placed at 3.0 s and 3.2 s. Builds run in fresh processes, so
  the slow (~120 s) runs earlier were PC state, not leftovers. Play logs now note a friend's car still
  loading after 20 s and 60 s (car+84, its +64 child and the child's words), to catch a slow case in play.

## The relay server (2026-12-31)
- Runs on the user's Oracle Cloud Always Free VM (VM.Standard.E2.1.Micro, Ubuntu 24.04) at 157.151.163.12,
  UDP 40000, installed with tools/nfsc-relay/install.sh (systemd service nfsc-relay; security list ingress
  rule UDP 40000). netplay.cpp uses it by default (relay= in netplay.ini picks another, relay=off disables).
- Two-copy test through it from the user's PC (behind double NAT, router WAN 10.0.0.238): code TST-123,
  copy 2 with direct packets dropped got everything through the relay; stand-in at once, real cars at 80 s
  and 120 s.
