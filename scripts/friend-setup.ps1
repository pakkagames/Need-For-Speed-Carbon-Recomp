# Need for Speed Carbon (recompiled): set up a PC to play online with a friend.
#
# For someone who hasn't built the game before. Run it with "Friend Setup.bat" from an empty folder (or the
# folder that already holds your disc image). It:
#   1. asks for your own disc image of Need for Speed Carbon (Xbox 360, USA) -- nothing of the game is shared,
#      every player builds from their own copy
#   2. asks you to accept Microsoft's licence for the C++ library and Windows SDK files the build downloads
#      (nothing is installed; skipped when Visual Studio's C++ tools are already there)
#   3. reads default.xex (the game's program) out of the disc image; the game reads the rest from the image
#   4. gets the project source (nfsc-src.zip next to this script, or the repo's main branch from GitHub)
#   5. builds the game (dev\nfsc-build.ps1 -BuildOnly: LLVM, FFmpeg, XenonRecomp, the recompile, nfsc.exe)
#   6. asks for your name and whether you host or join, and writes nfsc-data\netplay.ini
#   7. writes "Play Need for Speed Carbon.bat" and puts "NFSC Launcher.exe" here
# Everything stays in this folder; the first build takes about 5-15 minutes (downloads plus building).
# "NFSC Launcher.exe" runs this with -FromLauncher (and -Rebuild after an update).
# -RootDir: the game folder (the launcher runs this from a freshly downloaded copy of the project).
# -SourceZip: the project source to build (a GitHub zip, with or without its top folder).
param([string]$Iso = "", [switch]$FromLauncher, [switch]$Rebuild, [string]$RootDir = "", [string]$SourceZip = "")
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$Root = if ($RootDir) { $RootDir } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
$Dev = Join-Path $Root "dev"
$Tools = Join-Path $Root "tools"
$GameName = "Need for Speed - Carbon (USA) (En,Es)"
$GameDir = Join-Path $Root "nfsc-recomp\$GameName"
# The tested version players get (the main branch is work in progress).
$RepoZipUrl = "https://github.com/pakkagames/Need-For-Speed-Carbon-Recomp/archive/refs/heads/release.zip"
New-Item -ItemType Directory -Force -Path $Dev, $Tools | Out-Null
$Host.UI.RawUI.WindowTitle = "Need for Speed Carbon - friend setup"

function Say($text, $color = "White") { Write-Host $text -ForegroundColor $color }
# dev\logs\setup-progress.txt: "<percent> <text>" lines, shown by NFSC Launcher.exe's progress window.
function Progress($pct, $text) {
    New-Item -ItemType Directory -Force -Path (Join-Path $Dev "logs") | Out-Null
    Add-Content (Join-Path $Dev "logs\setup-progress.txt") "$pct $text"
}
# NFSC_SETUP_AUTO=1 (tests): no questions; answers come from NFSC_SETUP_<KEY>, else the default.
$Auto = $env:NFSC_SETUP_AUTO -eq "1"
function Ask($question, $default = "", $key = "") {
    if ($Auto) {
        $v = if ($key) { [Environment]::GetEnvironmentVariable("NFSC_SETUP_$key") } else { $null }
        if ($v) { return $v } else { return $default }
    }
    $suffix = if ($default) { " [$default]" } else { "" }
    $a = Read-Host "$question$suffix"
    if ([string]::IsNullOrWhiteSpace($a)) { return $default } else { return $a.Trim() }
}
function YesNo($question) { if ($Auto) { return $false }; return (Ask "$question (y/n)" "y") -match '^[Yy]' }
# Copies a source zip to $to without the top folder GitHub puts in its zips.
function Save-Source($zip, $to) {
    $tmp = Join-Path $Tools "src-repack"
    if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
    Expand-Archive $zip $tmp -Force
    $inner = $tmp
    if (-not (Test-Path (Join-Path $tmp "scripts"))) { $inner = (Get-ChildItem $tmp -Directory | Select-Object -First 1).FullName }
    if (Test-Path $to) { Remove-Item $to -Force }
    Compress-Archive -Path (Join-Path $inner "*") -DestinationPath $to -Force
    Remove-Item $tmp -Recurse -Force
}

Say "`nNeed for Speed Carbon (recompiled) - friend setup`n" Cyan
Say "You need your own disc image (.iso) of Need for Speed Carbon for Xbox 360 (USA). Nothing of the game"
Say "comes with this kit: the game is rebuilt on this PC from your copy.`n"

try {
    # ---- 1. The disc image ----
    if (-not $Iso) {
        $found = Get-ChildItem -Path $Root -Filter *.iso -File -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $Iso = $found.FullName }
    }
    if (-not $Iso) {
        Add-Type -AssemblyName System.Windows.Forms
        $dlg = New-Object System.Windows.Forms.OpenFileDialog
        $dlg.Title = "Pick your Need for Speed Carbon (Xbox 360) disc image"
        $dlg.Filter = "Disc images (*.iso)|*.iso"
        if ($dlg.ShowDialog() -ne "OK") { throw "No disc image picked." }
        $Iso = $dlg.FileName
    }
    Say "Disc image: $Iso" Green

    # ---- 2. Build tools ----
    # Nothing gets installed: the build downloads portable tools into this folder (LLVM, CMake, Ninja, Python,
    # Git) and Microsoft's C++ library and Windows SDK files, which need agreeing to Microsoft's licence.
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath } else { "" }
    if ($vs) {
        Say "Visual Studio's C++ tools are installed; the build uses them." Green
    } elseif (-not (Test-Path (Join-Path $Tools "msvc-sdk\crt\include"))) {
        Say "`nThe build downloads Microsoft's C++ library and Windows SDK files (about 1 GB) into this folder." Yellow
        Say "That needs you to agree to Microsoft's licence: https://go.microsoft.com/fwlink/?LinkId=2086102"
        if (-not ($env:NFSC_ACCEPT_MSVC_LICENSE -eq "1") -and -not (YesNo "Do you accept Microsoft's licence for these files?")) { throw "The build can't go on without those files (or install Visual Studio's C++ build tools instead)." }
        $env:NFSC_ACCEPT_MSVC_LICENSE = "1"
    }


    Progress 4 "Getting the project ready"
    # ---- 4. The project source ----
    $srcZip = Join-Path $Dev "nfsc-src.zip"
    $given = Join-Path $Root "nfsc-src.zip"
    if ($SourceZip) { Say "`nUnpacking the project source..."; Save-Source $SourceZip $srcZip }
    elseif (Test-Path $given) { Save-Source $given $srcZip }
    elseif (-not (Test-Path $srcZip)) {
        Say "`nDownloading the project source from GitHub..."
        $dl = Join-Path $Tools "repo-release.zip"
        Invoke-WebRequest $RepoZipUrl -OutFile $dl -UseBasicParsing
        Save-Source $dl $srcZip
        Remove-Item $dl
    }
    # The build script from the source.
    $tmpSrc = Join-Path $Tools "src-peek"
    if (Test-Path $tmpSrc) { Remove-Item $tmpSrc -Recurse -Force }
    Expand-Archive $srcZip $tmpSrc -Force
    Copy-Item (Join-Path $tmpSrc "scripts\nfsc-build.ps1") (Join-Path $Dev "nfsc-build.ps1") -Force
    Copy-Item (Join-Path $tmpSrc "scripts\iso-read.ps1") (Join-Path $Dev "iso-read.ps1") -Force
    . (Join-Path $Dev "iso-read.ps1")
    $playTemplate = Join-Path $tmpSrc "scripts\Play Need for Speed Carbon.bat"
    if (Test-Path $playTemplate) { Copy-Item $playTemplate (Join-Path $Root "Play Need for Speed Carbon.bat") -Force }
    Remove-Item $tmpSrc -Recurse -Force
    Say "Source: ok" Green

    Progress 8 "Reading the game from your disc image"
    # ---- 4b. default.xex from the disc image ----
    # Only the game's program is taken out (for the recompile); the game reads everything else straight from
    # the image while playing, so nothing else is copied.
    if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
        Say "Reading default.xex from the disc image..."
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        Export-FromIso $Iso "default.xex" (Join-Path $GameDir "default.xex")
    }
    # This project is made for one exact version of the game's program: the regular US disc's. Another
    # version (the Collector's Edition, another region) has the game's code in other places, so the build
    # would crash or misbehave: stop here instead.
    $KnownXex = "947F95C7306EABF5BC72972938DF57A922798BAFBC02EDF1A9107F0462C721E1"
    $xexHash = (Get-FileHash (Join-Path $GameDir "default.xex") -Algorithm SHA256).Hash
    if ($xexHash -ne $KnownXex -and $env:NFSC_ALLOW_OTHER_XEX -ne "1") {
        Remove-Item (Join-Path $GameDir "default.xex") -Force
        throw ("This disc image has a different version of the game's program than the one this project is made for " +
               "(Need for Speed Carbon, regular US edition). The Collector's Edition and other regions aren't supported yet. " +
               "Fingerprint: $xexHash")
    }
    Say "Game version: ok (regular US edition)" Green
    New-Item -ItemType Directory -Force -Path (Join-Path $Root "nfsc-data") | Out-Null
    Set-Content -Path (Join-Path $Root "nfsc-data\iso-path.txt") -Value $Iso -Encoding UTF8
    Say "Game files: $GameDir" Green

    # ---- 5. Build ----
    $built = Test-Path (Join-Path $Root "nfsc-src\build\nfsc.exe")
    if (-not $built -or $Rebuild -or (-not $FromLauncher -and (YesNo "The game is already built. Build it again (after an update)?"))) {
        Say "`nBuilding the game. The first time takes about 5-15 minutes; the log is dev\logs\nfsc-build.log.`n" Cyan
        Progress 10 "Building the game"
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Dev "nfsc-build.ps1") -NoPause -BuildOnly
        $status = Get-Content (Join-Path $Dev "logs\nfsc-build-status.txt") -ErrorAction SilentlyContinue | Select-Object -Last 1
        if (-not (Test-Path (Join-Path $Root "nfsc-src\build\nfsc.exe")) -or $status -match "FAILED") {
            throw "The build didn't finish ($status). Send dev\logs\nfsc-build.log to whoever gave you this kit."
        }
    }
    Say "Game built." Green
    $launcher = Join-Path $Dev "NFSC Launcher.exe"
    if ((Test-Path $launcher) -and -not $FromLauncher) { Copy-Item $launcher (Join-Path $Root "NFSC Launcher.exe") -Force }

    # ---- 6. Online settings ----
    $data = Join-Path $Root "nfsc-data"
    New-Item -ItemType Directory -Force -Path $data | Out-Null
    $ini = Join-Path $data "netplay.ini"
    if ((Test-Path $ini) -and ($FromLauncher -or -not (YesNo "Change your name or online settings?"))) { $skipOnline = $true }
    if (-not $skipOnline) {
    Say "`nOnline free roam with a friend:" Cyan
    $name = Ask "Your name (shown over your car)" $env:USERNAME "NAME"
    Say "One player hosts, the other joins the host."
    $role = Ask "Host or join? (h/j)" "j" "ROLE"
    $lines = @("name=$name")
    # A relay server (relay.txt next to this script, "server:port") lets players meet by a short code even
    # when their routers can't forward ports.
    $relayFile = Join-Path $Root "relay.txt"
    $relay = if (Test-Path $relayFile) { (Get-Content $relayFile -TotalCount 1).Trim() } else { "" }
    if ($relay) { $lines += "relay=$relay" }
    if ($role -match '^[Hh]') {
        $lines += "port=40001"
        Say "You host. When you drive into free roam, the game shows a join code at the top of the screen;" Yellow
        Say "give it to your friend. If Windows asks about the firewall, allow it." Yellow
    } else {
        $code = Ask "The join code from your friend (or the host's IP address; leave empty to add it later)" "" "CODE"
        $lines += "port=40002"
        if (-not $code) {
            Say "No code yet: put code=<the code> in nfsc-data\netplay.ini when you have it, or run this setup again." Yellow
        }
        if (-not $code) { }
        elseif ($code -match '\.') {
            if ($code -notmatch ':\d+$') { $code = "${code}:40001" }
            $lines += "peer=$code"
        } else {
            $lines += "code=$code"
        }
    }
    $lines | Set-Content -Path $ini -Encoding ASCII
    Say "Saved $ini" Green
    }

    Progress 100 "Done"
    # ---- 7. Play ----
    if ($FromLauncher) { Say "`nAll set, starting the game." Cyan; exit 0 }
    Say "`nAll set. Start the game with 'NFSC Launcher.exe' (or 'Play Need for Speed Carbon.bat') in this folder." Cyan
    Say "To change your name or the host later, edit nfsc-data\netplay.ini (or run this setup again)."
} catch {
    Say "`nSetup stopped: $($_.Exception.Message)" Red
    Progress "ERR" $_.Exception.Message
    Say "The log of the build is dev\logs\nfsc-build.log in the game folder."
    if (-not $Auto) { Read-Host "`nPress Enter to close" }
    exit 1
}
if (-not $Auto) { Read-Host "`nPress Enter to close" }
