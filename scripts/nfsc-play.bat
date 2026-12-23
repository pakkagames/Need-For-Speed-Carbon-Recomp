@echo off
rem Play the recompiled game: double-click this file in the folder that holds nfsc-build.ps1.
rem Uses the last build (nfsc-src\build\nfsc.exe). No test script and no time limit; close the window to quit.
rem The log goes to nfsc-play.log next to this file. Don't start a build (nfsc-src.zip) while playing.
setlocal
set "ROOT=%~dp0"
set "NFSC_GAME_DIR=%ROOT%nfsc-recomp\Need for Speed - Carbon (USA) (En,Es)"
set "NFSC_DATA_DIR=%ROOT%nfsc-data"
for %%f in ("%ROOT%*.iso") do set "NFSC_ISO=%%~ff"
if not exist "%ROOT%nfsc-src\build\nfsc.exe" (
    echo nfsc.exe isn't built yet: run nfsc-build.bat first.
    pause
    exit /b 1
)
"%ROOT%nfsc-src\build\nfsc.exe" "%NFSC_GAME_DIR%\default.xex" 2> "%ROOT%nfsc-play.log"
