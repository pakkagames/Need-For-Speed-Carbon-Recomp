@echo off
rem Same as nfsc-play.bat, but capped at 30 fps like the Xbox 360 (NFSC_FPS_LIMIT=30), to check
rem whether the shaking cutscene camera comes from running at 60. The log goes to nfsc-play-30fps.log.
setlocal
set "ROOT=%~dp0"
set "NFSC_GAME_DIR=%ROOT%nfsc-recomp\Need for Speed - Carbon (USA) (En,Es)"
set "NFSC_DATA_DIR=%ROOT%nfsc-data"
set "NFSC_FPS_LIMIT=30"
for %%f in ("%ROOT%*.iso") do set "NFSC_ISO=%%~ff"
if not exist "%ROOT%nfsc-src\build\nfsc.exe" (
    echo nfsc.exe isn't built yet: run nfsc-build.bat first.
    pause
    exit /b 1
)
"%ROOT%nfsc-src\build\nfsc.exe" "%NFSC_GAME_DIR%\default.xex" 2> "%ROOT%nfsc-play-30fps.log"
