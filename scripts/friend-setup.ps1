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
param([string]$Iso = "", [switch]$FromLauncher, [switch]$Rebuild)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Dev = Join-Path $Root "dev"
$Tools = Join-Path $Root "tools"
$GameName = "Need for Speed - Carbon (USA) (En,Es)"
$GameDir = Join-Path $Root "nfsc-recomp\$GameName"
$RepoZipUrl = "https://github.com/pakkagames/Need-For-Speed-Carbon-Recomp/archive/refs/heads/main.zip"
New-Item -ItemType Directory -Force -Path $Dev, $Tools | Out-Null
$Host.UI.RawUI.WindowTitle = "Need for Speed Carbon - friend setup"

function Say($text, $color = "White") { Write-Host $text -ForegroundColor $color }
function Ask($question, $default = "") {
    $suffix = if ($default) { " [$default]" } else { "" }
    $a = Read-Host "$question$suffix"
    if ([string]::IsNullOrWhiteSpace($a)) { return $default } else { return $a.Trim() }
}
function YesNo($question) { return (Ask "$question (y/n)" "y") -match '^[Yy]' }

# Reads one file out of an Xbox 360 disc image (XDVDFS). The game partition is at one of these offsets.
function Export-FromIso($isoPath, $name, $outPath) {
    $fs = [System.IO.File]::OpenRead($isoPath)
    try {
        $read = { param($at, $n) $b = New-Object byte[] $n; $fs.Position = $at; [void]$fs.Read($b, 0, $n); ,$b }
        $base = $null
        foreach ($p in @(0xFD90000, 0x2080000, 0x18300000, 0)) {
            if ($p + 0x10024 -gt $fs.Length) { continue }
            $h = & $read ($p + 0x10000) 0x24
            if ([System.Text.Encoding]::ASCII.GetString($h, 0, 20) -eq "MICROSOFT*XBOX*MEDIA") { $base = $p; break }
        }
        if ($null -eq $base) { throw "This doesn't look like an Xbox 360 disc image." }
        $rootSector = [BitConverter]::ToUInt32($h, 20); $rootSize = [BitConverter]::ToUInt32($h, 24)
        $dir = & $read ($base + [int64]$rootSector * 2048) $rootSize
        $i = 0
        while ($i + 14 -le $dir.Length) {
            $left = [BitConverter]::ToUInt16($dir, $i)
            if ($left -eq 0xFFFF) { $i = ([math]::Floor($i / 2048) + 1) * 2048; continue }  # sector padding
            $len = $dir[$i + 13]
            $entry = [System.Text.Encoding]::ASCII.GetString($dir, $i + 14, $len)
            if ($entry -ieq $name) {
                $sector = [BitConverter]::ToUInt32($dir, $i + 4); $size = [BitConverter]::ToUInt32($dir, $i + 8)
                $fs.Position = $base + [int64]$sector * 2048
                $out = [System.IO.File]::Create($outPath)
                try {
                    $buf = New-Object byte[] 1048576; $left = [int64]$size
                    while ($left -gt 0) { $n = $fs.Read($buf, 0, [int][math]::Min($buf.Length, $left)); if ($n -le 0) { break }; $out.Write($buf, 0, $n); $left -= $n }
                } finally { $out.Close() }
                return
            }
            $i += [int]([math]::Ceiling((14 + $len) / 4) * 4)
        }
        throw "$name isn't in this disc image. Is it Need for Speed Carbon for Xbox 360 (USA)?"
    } finally { $fs.Close() }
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
        if (-not (YesNo "Do you accept Microsoft's licence for these files?")) { throw "The build can't go on without those files (or install Visual Studio's C++ build tools instead)." }
        $env:NFSC_ACCEPT_MSVC_LICENSE = "1"
    }

    # ---- 3. default.xex from the disc image ----
    # Only the game's program is taken out (for the recompile); the game reads everything else straight from
    # the image while playing, so nothing else is copied.
    if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
        Say "Reading default.xex from the disc image..."
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        Export-FromIso $Iso "default.xex" (Join-Path $GameDir "default.xex")
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $Root "nfsc-data") | Out-Null
    Set-Content -Path (Join-Path $Root "nfsc-data\iso-path.txt") -Value $Iso -Encoding UTF8
    Say "Game files: $GameDir" Green

    # ---- 4. The project source ----
    $srcZip = Join-Path $Dev "nfsc-src.zip"
    $given = Join-Path $Root "nfsc-src.zip"
    if (Test-Path $given) { Copy-Item $given $srcZip -Force }
    elseif (-not (Test-Path $srcZip)) {
        Say "`nDownloading the project source from GitHub..."
        $dl = Join-Path $Tools "repo-main.zip"
        Invoke-WebRequest $RepoZipUrl -OutFile $dl
        $tmp = Join-Path $Tools "repo-main"
        if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
        Expand-Archive $dl $tmp -Force
        $top = Get-ChildItem $tmp -Directory | Select-Object -First 1
        Compress-Archive -Path (Join-Path $top.FullName "*") -DestinationPath $srcZip -Force
        Remove-Item $dl; Remove-Item $tmp -Recurse -Force
    }
    # The build script from the source.
    $tmpSrc = Join-Path $Tools "src-peek"
    if (Test-Path $tmpSrc) { Remove-Item $tmpSrc -Recurse -Force }
    Expand-Archive $srcZip $tmpSrc -Force
    Copy-Item (Join-Path $tmpSrc "scripts\nfsc-build.ps1") (Join-Path $Dev "nfsc-build.ps1") -Force
    $playTemplate = Join-Path $tmpSrc "scripts\Play Need for Speed Carbon.bat"
    if (Test-Path $playTemplate) { Copy-Item $playTemplate (Join-Path $Root "Play Need for Speed Carbon.bat") -Force }
    Remove-Item $tmpSrc -Recurse -Force
    Say "Source: ok" Green

    # ---- 5. Build ----
    $built = Test-Path (Join-Path $Root "nfsc-src\build\nfsc.exe")
    if (-not $built -or $Rebuild -or (-not $FromLauncher -and (YesNo "The game is already built. Build it again (after an update)?"))) {
        Say "`nBuilding the game. The first time takes about 5-15 minutes; the log is dev\logs\nfsc-build.log.`n" Cyan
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
    $name = Ask "Your name (shown over your car)" $env:USERNAME
    Say "One player hosts, the other joins the host."
    $role = Ask "Host or join? (h/j)" "j"
    $lines = @("name=$name")
    if ($role -match '^[Hh]') {
        $lines += "port=40001"
        Say "You host. The game asks your router to forward UDP port 40001 (UPnP). Give your friend your public IP"
        Say "address (search 'what is my IP' in a browser). If Windows asks about the firewall, allow it." Yellow
    } else {
        $peer = Ask "The host's IP address or name (from your friend)"
        if (-not $peer) { throw "The host's address is needed to join (run this again when you have it)." }
        if ($peer -notmatch ':\d+$') { $peer = "${peer}:40001" }
        $lines += "port=40002"
        $lines += "peer=$peer"
    }
    $lines | Set-Content -Path $ini -Encoding ASCII
    Say "Saved $ini" Green
    }

    # ---- 7. Play ----
    if ($FromLauncher) { Say "`nAll set, starting the game." Cyan; exit 0 }
    Say "`nAll set. Start the game with 'NFSC Launcher.exe' (or 'Play Need for Speed Carbon.bat') in this folder." Cyan
    Say "To change your name or the host later, edit nfsc-data\netplay.ini (or run this setup again)."
} catch {
    Say "`nSetup stopped: $($_.Exception.Message)" Red
}
Read-Host "`nPress Enter to close"
