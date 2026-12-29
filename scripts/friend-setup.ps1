# Need for Speed Carbon (recompiled): set up a PC to play online with a friend.
#
# For someone who hasn't built the game before. Run it with "Friend Setup.bat" from an empty folder (or the
# folder that already holds your disc image). It:
#   1. asks for your own disc image of Need for Speed Carbon (Xbox 360, USA) -- nothing of the game is shared,
#      every player builds from their own copy
#   2. checks for Visual Studio's C++ build tools and Git, and offers to install what's missing (winget)
#   3. extracts the disc image with extract-xiso (downloaded from its GitHub releases)
#   4. gets the project source (nfsc-src.zip next to this script, or the repo's main branch from GitHub)
#   5. builds the game (dev\nfsc-build.ps1 -BuildOnly: LLVM, FFmpeg, XenonRecomp, the recompile, nfsc.exe)
#   6. asks for your name and whether you host or join, and writes nfsc-data\netplay.ini
#   7. writes "Play Need for Speed Carbon.bat"
# Everything stays in this folder; the build takes a while the first time (30-60 minutes).
param([string]$Iso = "")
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
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath } else { "" }
    if (-not $vs) {
        Say "`nVisual Studio's C++ build tools aren't installed (needed to build the game; about 6 GB)." Yellow
        if (-not (YesNo "Install Visual Studio 2022 Build Tools now with winget?")) { throw "The C++ build tools are needed." }
        winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements `
            --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { throw "Visual Studio's C++ build tools still weren't found. Install them, then run this again." }
    }
    Say "C++ build tools: $vs" Green
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
        Say "`nGit isn't installed (the build downloads the recompiler with it)." Yellow
        if (-not (YesNo "Install Git now with winget?")) { throw "Git is needed." }
        winget install --id Git.Git -e --accept-package-agreements --accept-source-agreements
        $env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")
        if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw "Git still wasn't found. Restart this window and run the setup again." }
    }
    Say "Git: ok" Green

    # ---- 3. Extract the disc image ----
    if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
        $xiso = Get-ChildItem -Path (Join-Path $Tools "extract-xiso") -Recurse -Filter extract-xiso.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $xiso) {
            Say "`nDownloading extract-xiso (from its GitHub releases)..."
            $rel = Invoke-RestMethod "https://api.github.com/repos/XboxDev/extract-xiso/releases/latest" -Headers @{ "User-Agent" = "nfsc-friend-setup" }
            $asset = $rel.assets | Where-Object { $_.name -match 'win.*64|x64.*win|windows' -and $_.name -match '\.zip$' } | Select-Object -First 1
            if (-not $asset) { $asset = $rel.assets | Where-Object { $_.name -match 'win' } | Select-Object -First 1 }
            if (-not $asset) { throw "Couldn't find a Windows download of extract-xiso. Get it from https://github.com/XboxDev/extract-xiso/releases, put extract-xiso.exe in $Tools\extract-xiso and run this again." }
            $zip = Join-Path $Tools "extract-xiso.zip"
            Invoke-WebRequest $asset.browser_download_url -OutFile $zip
            Expand-Archive $zip (Join-Path $Tools "extract-xiso") -Force
            Remove-Item $zip
            $xiso = Get-ChildItem -Path (Join-Path $Tools "extract-xiso") -Recurse -Filter extract-xiso.exe | Select-Object -First 1
        }
        Say "Extracting the disc image (a few minutes)..."
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        & $xiso.FullName -x $Iso -d $GameDir
        if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
            # Some versions put it in a subfolder named after the image.
            $inner = Get-ChildItem -Path $GameDir -Recurse -Filter default.xex | Select-Object -First 1
            if (-not $inner) { throw "default.xex wasn't found after extracting. Is this the Xbox 360 USA disc image?" }
            Get-ChildItem $inner.Directory.FullName | Move-Item -Destination $GameDir -Force
        }
    }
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
    if (-not (Test-Path (Join-Path $Root "nfsc-src\build\nfsc.exe")) -or (YesNo "The game is already built. Build it again (after an update)?")) {
        Say "`nBuilding the game. The first time takes 30-60 minutes; the log is dev\logs\nfsc-build.log.`n" Cyan
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Dev "nfsc-build.ps1") -NoPause -BuildOnly
        $status = Get-Content (Join-Path $Dev "logs\nfsc-build-status.txt") -ErrorAction SilentlyContinue | Select-Object -Last 1
        if (-not (Test-Path (Join-Path $Root "nfsc-src\build\nfsc.exe")) -or $status -match "FAILED") {
            throw "The build didn't finish ($status). Send dev\logs\nfsc-build.log to whoever gave you this kit."
        }
    }
    Say "Game built." Green

    # ---- 6. Online settings ----
    $data = Join-Path $Root "nfsc-data"
    New-Item -ItemType Directory -Force -Path $data | Out-Null
    $ini = Join-Path $data "netplay.ini"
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

    # ---- 7. Play ----
    Say "`nAll set. Start the game with 'Play Need for Speed Carbon.bat' in this folder, and drive into free roam." Cyan
    Say "To change your name or the host later, edit nfsc-data\netplay.ini (or run this setup again)."
} catch {
    Say "`nSetup stopped: $($_.Exception.Message)" Red
}
Read-Host "`nPress Enter to close"
