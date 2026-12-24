@echo off
rem Same as nfsc-play.bat, but with Xenia's resolve readback set to "full" (the setting before
rem 2026-12-24): every rendered image is copied back to game memory. Slower in free roam (about 10 fps),
rem but use it to check whether a visual problem (a flickering sign, photo mode's Take Photo) comes from
rem the faster default. The log goes to nfsc-play-full.log.
setlocal
set "ROOT=%~dp0"
set "NFSC_GAME_DIR=%ROOT%nfsc-recomp\Need for Speed - Carbon (USA) (En,Es)"
set "NFSC_DATA_DIR=%ROOT%nfsc-data"
set "NFSC_READBACK_RESOLVE=full"
for %%f in ("%ROOT%*.iso") do set "NFSC_ISO=%%~ff"
if not exist "%ROOT%nfsc-src\build\nfsc.exe" (
    echo nfsc.exe isn't built yet: run nfsc-build.bat first.
    pause
    exit /b 1
)
"%ROOT%nfsc-src\build\nfsc.exe" "%NFSC_GAME_DIR%\default.xex" 2> "%ROOT%nfsc-play-full.log"
