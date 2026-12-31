@echo off
rem Like "Play Need for Speed Carbon.bat", with Xenia's occlusion queries "fast" (the old setting, to compare the flickering lights).
rem Photos (F12, or LB + Y) go to the Photos folder here; saves and settings to nfsc-data.
rem The log goes to dev\logs\nfsc-play.log. Don't start a build while playing.
setlocal
set "ROOT=%~dp0..\"
set "NFSC_GAME_DIR=%ROOT%nfsc-recomp\Need for Speed - Carbon (USA) (En,Es)"
set "NFSC_DATA_DIR=%ROOT%nfsc-data"
set "NFSC_PHOTO_DIR=%ROOT%Photos"
for %%f in ("%ROOT%*.iso") do set "NFSC_ISO=%%~ff"
set "NFSC_OCCLUSION_QUERY=fast"
if not exist "%ROOT%nfsc-src\build\nfsc.exe" (
    echo The game isn't built yet: start dev\nfsc-watch.bat and let Claude build it.
    pause
    exit /b 1
)
if not exist "%ROOT%dev\logs" mkdir "%ROOT%dev\logs"
"%ROOT%nfsc-src\build\nfsc.exe" "%NFSC_GAME_DIR%\default.xex" 2> "%ROOT%dev\logs\nfsc-play-fast.log"
