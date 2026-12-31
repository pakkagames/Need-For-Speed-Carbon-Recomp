param([switch]$NoPause, [switch]$BuildOnly, [switch]$Portable)
# Start from the system's own environment, so repeated runs from the watcher don't keep growing PATH
# (the Visual Studio setup below appends to it each run).
$env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")
foreach ($name in "INCLUDE", "LIB", "LIBPATH", "EXTERNAL_INCLUDE") { Remove-Item "env:$name" -ErrorAction SilentlyContinue }
# NFS Carbon recomp: set up, build and test on this PC.
#
# Lives in the game folder's dev\ folder (logs in dev\logs); the build folders it uses (tools, nfsc-src,
# nfsc-recomp) stay in the game folder itself, hidden, because CMake keeps their full paths.
# Steps (each logged to dev\logs\nfsc-build.log; dev\logs\nfsc-build-status.txt shows the current step):
#   1. Download LLVM (portable, from LLVM's official GitHub releases) into tools\llvm, if not there yet
#   2. Unpack the project source (nfsc-src.zip, the repo's files) into nfsc-src\ and clone the public
#      XenonRecomp into it at the commit the repo pins
#   3. Apply the XenonRecomp patch and build the recompiler tools
#   4. Recompile default.xex into ppc\
#   5. Build nfsc.exe
#   6. Run nfsc.exe on the extracted game for 90 seconds, logging to nfsc-run.log
# Nothing is installed system-wide; everything stays inside this folder.

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$Dev = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $Dev
$Logs = Join-Path $Dev "logs"
New-Item -ItemType Directory -Force -Path $Logs | Out-Null
$Log = Join-Path $Logs "nfsc-build.log"
$Status = Join-Path $Logs "nfsc-build-status.txt"
$Tools = Join-Path $Root "tools"
$Repo = Join-Path $Root "nfsc-src"
$SourceZip = Join-Path $Dev "nfsc-src.zip"
$XenonRecompCommit = "ddd128bcca99fe8bfbb99bea583c972351fa6ace"
# Never let git or its credential manager wait for a sign-in; everything cloned here is public.
$env:GIT_TERMINAL_PROMPT = "0"
$env:GCM_INTERACTIVE = "never"
$GameDir = Join-Path $Root "nfsc-recomp\Need for Speed - Carbon (USA) (En,Es)"
$Xex = Join-Path $GameDir "default.xex"
Start-Transcript -Path (Join-Path $Logs "nfsc-build-transcript.log") -Force | Out-Null

"" | Set-Content $Log
function Step($text) {
    $line = "$(Get-Date -Format 'HH:mm:ss') $text"
    Add-Content $Status $line
    Add-Content $Log "`r`n===== $line"
    Write-Host "`n===== $line" -ForegroundColor Cyan
}
function Run($exe, [string[]]$arguments) {
    Add-Content $Log "> $exe $($arguments -join ' ')"
    # Programs like git print progress on stderr; in Windows PowerShell that must not count as a failure.
    $ErrorActionPreference = "Continue"
    & $exe @arguments 2>&1 | ForEach-Object { $line = "$_"; Add-Content $Log $line; Write-Host $line }
    $code = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    if ($code -ne 0) { throw "$exe failed with exit code $code" }
}

"" | Set-Content $Status

try {
    # Stop an earlier run of this script that is still waiting, and the git clone it was stuck on.
    # Matched by command line only: this script's own path, and the old clone's target folder.
    Add-Content $Log "Looking for an earlier run to stop"
    $procs = Get-CimInstance Win32_Process -ErrorAction SilentlyContinue
    foreach ($p in $procs) {
        $cmd = "$($p.CommandLine)"
        $oldRun = ($p.ProcessId -ne $PID) -and ($p.Name -like "powershell*") -and ($cmd -like "*nfsc-build.ps1*")
        $oldClone = ($p.Name -like "git*") -and ($cmd -like "*Need-For-Speed-Carbon-Recomp*")
        if ($oldRun -or $oldClone) {
            Add-Content $Log "Stopping $($p.Name) ($($p.ProcessId))"
            Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
        }
    }

    # default.xex from the disc image when it hasn't been taken out yet (the game reads the rest from the image).
    $isoReader = Join-Path $Dev "iso-read.ps1"
    $iso = Get-ChildItem -Path $Root -Filter *.iso -File -ErrorAction SilentlyContinue | Select-Object -First 1
    $xexTest = Join-Path $Dev "xex-from-iso-test.xex"
    if ((Test-Path (Join-Path $Dev "xex-from-iso-test.txt")) -and ((Get-Content (Join-Path $Dev "xex-from-iso-test.txt") -Raw) -match 'yes') -and $iso -and (Test-Path $isoReader) -and (Test-Path $Xex)) {
        # Test (dev\xex-from-iso-test.txt exists): read default.xex from the image again and compare.
        . $isoReader
        Export-FromIso $iso.FullName "default.xex" $xexTest
        $same = (Get-FileHash $xexTest).Hash -eq (Get-FileHash $Xex).Hash
        Add-Content $Log "xex-from-iso test: $(if ($same) { 'same as default.xex' } else { 'DIFFERENT' })"
    }
    if (-not (Test-Path $Xex) -and $iso -and (Test-Path $isoReader)) {
        . $isoReader
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        Export-FromIso $iso.FullName "default.xex" $Xex
        Add-Content $Log "default.xex read from $($iso.Name)"
    }
    if (-not (Test-Path $Xex)) { throw "default.xex not found at $Xex" }

    # ---- 1. LLVM ----
    $clang = Get-ChildItem -Path (Join-Path $Tools "llvm") -Recurse -Filter clang-cl.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $clang) {
        Step "1/6 Downloading LLVM"
        New-Item -ItemType Directory -Force -Path (Join-Path $Tools "llvm") | Out-Null
        # Take the newest stable release that has an x64 Windows package (not every release has one).
        # Newer releases call it LLVM-<version>-Windows-X64.tar.xz; older ones clang+llvm-<version>-x86_64-pc-windows-msvc.tar.xz.
        $releases = Invoke-RestMethod "https://api.github.com/repos/llvm/llvm-project/releases?per_page=40" -Headers @{ "User-Agent" = "nfsc-build" }
        $release = $null; $asset = $null
        foreach ($r in $releases) {
            if ($r.prerelease -or $r.draft) { continue }
            $a = $r.assets | Where-Object { $_.name -like "LLVM-*-Windows-X64.tar.xz" -or $_.name -like "clang+llvm-*-x86_64-pc-windows-msvc.tar.xz" } | Select-Object -First 1
            if ($a) { $release = $r; $asset = $a; break }
            Add-Content $Log "LLVM $($r.tag_name) has no x64 Windows package, trying an older release"
        }
        if (-not $asset) { throw "No recent LLVM release has an x64 Windows package" }
        Add-Content $Log "LLVM release $($release.tag_name): $($asset.name), $([math]::Round($asset.size / 1MB)) MB"
        $archive = Join-Path $Tools $asset.name
        Run "curl.exe" @("-L", "--fail", "-o", $archive, $asset.browser_download_url)
        Step "1/6 Unpacking LLVM"
        Run "tar.exe" @("-xf", $archive, "-C", (Join-Path $Tools "llvm"))
        Remove-Item $archive
        $clang = Get-ChildItem -Path (Join-Path $Tools "llvm") -Recurse -Filter clang-cl.exe | Select-Object -First 1
    } else {
        Step "1/6 LLVM already present"
    }
    $clangCl = $clang.FullName
    $versionText = (& $clangCl --version | Select-Object -First 1)
    Add-Content $Log "clang-cl: $clangCl ($versionText)"
    $major = [int]([regex]::Match($versionText, "version (\d+)").Groups[1].Value)
    # Visual Studio 2026's C++ library wants Clang 22 or newer.
    $extraFlags = if ($major -lt 22) { "-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH" } else { "" }

    # FFmpeg (LGPL shared build from BtbN's GitHub releases) for decoding the game's XMA audio, if not
    # there yet. Without it the game's audio plays as silence and some sounds never finish.
    $ffmpegRoot = Join-Path $Tools "ffmpeg"
    $avcodec = Get-ChildItem -Path $ffmpegRoot -Recurse -Filter avcodec.h -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $avcodec) {
        New-Item -ItemType Directory -Force -Path $ffmpegRoot | Out-Null
        $ffArchive = Join-Path $Tools "ffmpeg-win64-lgpl-shared.zip"
        Add-Content $Log "Downloading FFmpeg (LGPL, shared) for XMA audio decoding"
        Run "curl.exe" @("-L", "--fail", "-o", $ffArchive,
                         "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-lgpl-shared.zip")
        Run "tar.exe" @("-xf", $ffArchive, "-C", $ffmpegRoot)
        $avcodec = Get-ChildItem -Path $ffmpegRoot -Recurse -Filter avcodec.h | Select-Object -First 1
    }
    # ...\include\libavcodecvcodec.h -> the FFmpeg folder with include, lib and bin
    $ffmpegDir = $avcodec.Directory.Parent.Parent.FullName
    Add-Content $Log "FFmpeg: $ffmpegDir"

    # ---- Build environment: Visual Studio, or the portable tools ----
    # Portable (-Portable, NFSC_PORTABLE=1, dev\portable.txt, or no Visual Studio with its C++ tools): nothing
    # is installed; into tools\ go Microsoft's C++ library and Windows SDK (downloaded by xwin, only once the
    # user accepted Microsoft's licence: NFSC_ACCEPT_MSVC_LICENSE=1), CMake, Ninja, Python (embeddable) and
    # Git (MinGit). clang-cl and lld-link find the headers and libraries through INCLUDE and LIB, as with
    # Visual Studio. When forced on a PC that has Visual Studio, it builds into build-p / build-tools-p.
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath } else { "" }
    $portableFile = Join-Path $Dev "portable.txt"
    # dev\portable.txt with "portable=yes" forces the portable build (a test on a PC that has Visual Studio).
    $forced = $Portable -or ($env:NFSC_PORTABLE -eq "1") -or ((Test-Path $portableFile) -and (Select-String -Path $portableFile -Pattern '^\s*portable\s*=\s*yes' -Quiet))
    # dev\portable.txt with a line "accept-msvc-license=yes" records that the user accepted Microsoft's licence.
    if ((Test-Path $portableFile) -and (Select-String -Path $portableFile -Pattern '^\s*accept-msvc-license\s*=\s*yes' -Quiet)) { $env:NFSC_ACCEPT_MSVC_LICENSE = "1" }
    $usePortable = $forced -or (-not $vs)
    $buildSuffix = if ($forced -and $vs) { "-p" } else { "" }
    $llvmBin = Split-Path $clangCl
    $toolchainArgs = @()
    $pythonExe = ""
    function GitHubAsset($repo, $pattern) {
        $rel = Invoke-RestMethod "https://api.github.com/repos/$repo/releases/latest" -Headers @{ "User-Agent" = "nfsc-build" }
        $a = $rel.assets | Where-Object { $_.name -match $pattern } | Select-Object -First 1
        if (-not $a) { throw "No download matching '$pattern' in the latest $repo release" }
        return $a.browser_download_url
    }
    function Fetch($url, $file) { Run "curl.exe" @("-L", "--fail", "--retry", "3", "-o", $file, $url) }
    if ($usePortable) {
        Step "Setting up the portable build tools"
        $winsdk = Join-Path $Tools "msvc-sdk"
        $sdkDone = Join-Path $winsdk "done.txt"
        if (-not (Test-Path $sdkDone)) {
            if ($env:NFSC_ACCEPT_MSVC_LICENSE -ne "1") {
                throw "The portable build downloads Microsoft's C++ library and Windows SDK, which needs agreeing to Microsoft's licence (https://go.microsoft.com/fwlink/?LinkId=2086102). Run the setup again and accept it, or install Visual Studio's C++ build tools."
            }
            $xwinDir = Join-Path $Tools "xwin"
            $xwin = Get-ChildItem -Path $xwinDir -Recurse -Filter xwin.exe -ErrorAction SilentlyContinue | Select-Object -First 1
            if (-not $xwin) {
                New-Item -ItemType Directory -Force -Path $xwinDir | Out-Null
                $tgz = Join-Path $Tools "xwin.tar.gz"
                Fetch (GitHubAsset "Jake-Shadle/xwin" 'x86_64-pc-windows-msvc\.tar\.gz$') $tgz
                Run "tar.exe" @("-xzf", $tgz, "-C", $xwinDir)
                Remove-Item $tgz
                $xwin = Get-ChildItem -Path $xwinDir -Recurse -Filter xwin.exe | Select-Object -First 1
            }
            if (Test-Path $winsdk) { Remove-Item $winsdk -Recurse -Force }  # a half-done earlier try
            Add-Content $Log "Downloading Microsoft's C++ library and Windows SDK (xwin; licence accepted by the user)"
            # Visual Studio's own folder layout: no symlinks (Windows only lets admins or Developer Mode make them).
            Run $xwin.FullName @("--accept-license", "--cache-dir", (Join-Path $Tools "xwin-cache"), "splat", "--use-winsysroot-style",
                                 "--preserve-ms-arch-notation", "--disable-symlinks", "--output", $winsdk)
            Remove-Item (Join-Path $Tools "xwin-cache") -Recurse -Force -ErrorAction SilentlyContinue
            "ok" | Set-Content $sdkDone
        }
        # VC\Tools\MSVC\<version>\{include,lib\x64} and Windows Kits\10\{Include,Lib}\<version>\...
        $msvc = Get-ChildItem (Join-Path $winsdk "VC\Tools\MSVC") -Directory | Sort-Object Name | Select-Object -Last 1
        $kitInc = Get-ChildItem (Join-Path $winsdk "Windows Kits\10\Include") -Directory | Sort-Object Name | Select-Object -Last 1
        $kitLib = Get-ChildItem (Join-Path $winsdk "Windows Kits\10\Lib") -Directory | Sort-Object Name | Select-Object -Last 1
        if (-not $msvc -or -not $kitInc -or -not $kitLib) { throw "Microsoft's C++ library or Windows SDK files aren't where expected in $winsdk" }
        $env:INCLUDE = (@((Join-Path $msvc.FullName "include")) + (@("ucrt", "um", "shared", "winrt", "cppwinrt") | ForEach-Object { Join-Path $kitInc.FullName $_ })) -join ";"
        $env:LIB = (@((Join-Path $msvc.FullName "lib\x64")) + (@("ucrt\x64", "um\x64") | ForEach-Object { Join-Path $kitLib.FullName $_ })) -join ";"
        Add-Content $Log "INCLUDE=$env:INCLUDE"
        # fxc (the shader compiler for Xenia's own shaders) comes with the Windows SDK tools; without them,
        # third_party/xenia-gpu/prebuilt-shaders.zip is used (CMake decides).
        # CMake and Ninja
        $cmakeExe = Get-ChildItem -Path (Join-Path $Tools "cmake") -Recurse -Filter cmake.exe -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $cmakeExe) {
            New-Item -ItemType Directory -Force -Path (Join-Path $Tools "cmake") | Out-Null
            $z = Join-Path $Tools "cmake.zip"
            Fetch (GitHubAsset "Kitware/CMake" 'windows-x86_64\.zip$') $z
            Expand-Archive $z (Join-Path $Tools "cmake") -Force; Remove-Item $z
            $cmakeExe = Get-ChildItem -Path (Join-Path $Tools "cmake") -Recurse -Filter cmake.exe | Select-Object -First 1
        }
        $ninjaDir = Join-Path $Tools "ninja"
        if (-not (Test-Path (Join-Path $ninjaDir "ninja.exe"))) {
            New-Item -ItemType Directory -Force -Path $ninjaDir | Out-Null
            $z = Join-Path $Tools "ninja.zip"
            Fetch (GitHubAsset "ninja-build/ninja" '^ninja-win\.zip$') $z
            Expand-Archive $z $ninjaDir -Force; Remove-Item $z
        }
        # Python (embeddable, from python.org)
        $pyDir = Join-Path $Tools "python"
        $pythonExe = Join-Path $pyDir "python.exe"
        if (-not (Test-Path $pythonExe)) {
            New-Item -ItemType Directory -Force -Path $pyDir | Out-Null
            $z = Join-Path $Tools "python.zip"
            Fetch "https://www.python.org/ftp/python/3.12.8/python-3.12.8-embed-amd64.zip" $z
            Expand-Archive $z $pyDir -Force; Remove-Item $z
        }
        # Git: the PC's own, or MinGit
        $gitPath = ""
        if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
            $gitDir = Join-Path $Tools "mingit"
            if (-not (Test-Path (Join-Path $gitDir "cmd\git.exe"))) {
                New-Item -ItemType Directory -Force -Path $gitDir | Out-Null
                $z = Join-Path $Tools "mingit.zip"
                Fetch (GitHubAsset "git-for-windows/git" '^MinGit-[0-9.]+-64-bit\.zip$') $z
                Expand-Archive $z $gitDir -Force; Remove-Item $z
            }
            $gitPath = Join-Path $gitDir "cmd"
        }
        $env:PATH = "$(Split-Path $cmakeExe.FullName);$ninjaDir;$gitPath;$llvmBin;$env:PATH"
        # Tool paths with forward slashes: CMake writes the resource compiler's path (found next to the
        # compiler) into CMakeRCCompiler.cmake as it is, and a backslash there reads as an escape ("\U").
        $fwd = { param($x) $x.Replace('\', '/') }
        $toolchainArgs = @("-DCMAKE_LINKER=$(& $fwd (Join-Path $llvmBin 'lld-link.exe'))", "-DCMAKE_AR=$(& $fwd (Join-Path $llvmBin 'llvm-lib.exe'))",
                           "-DCMAKE_RC_COMPILER=$(& $fwd (Join-Path $llvmBin 'llvm-rc.exe'))", "-DCMAKE_MT=$(& $fwd (Join-Path $llvmBin 'llvm-mt.exe'))",
                           "-DPython3_EXECUTABLE=$(& $fwd $pythonExe)",
                           # xwin leaves out the debug C runtime (libcmtd etc.); CMake's test builds use Release too.
                           "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release")
        $clangCl = & $fwd $clangCl
        Add-Content $Log "Portable tools: cmake $($cmakeExe.FullName), ninja $ninjaDir, python $pythonExe, git $gitPath"
    } else {
        $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
        cmd /c "`"$vcvars`" > nul && set" | ForEach-Object {
            if ($_ -match "^([^=]+)=(.*)$") { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
        }
        $env:PATH = "$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin');$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja');$llvmBin;$env:PATH"
        Add-Content $Log "Visual Studio: $vs"
    }

    # ---- 2. Source ----
    Step "2/6 Unpacking the project source"
    if (-not (Test-Path $SourceZip)) { throw "nfsc-src.zip not found in $Dev" }
    Expand-Archive -Path $SourceZip -DestinationPath $Repo -Force
    # NFSC_XENIA=1 in run-env.txt: run the game in Xenia Canary instead (for comparing behaviour).
    $runEnvFile = Join-Path $Repo "run-env.txt"
    if ((Test-Path $runEnvFile) -and (Select-String -Path $runEnvFile -Pattern '^\s*NFSC_XENIA_FILTER=1' -Quiet)) {
        & (Join-Path $Repo "scripts\xenia-filter.ps1") -Root $Root
        Step "DONE"
        try { Stop-Transcript | Out-Null } catch {}
        return
    }
    if ((Test-Path $runEnvFile) -and (Select-String -Path $runEnvFile -Pattern '^\s*NFSC_XENIA=1' -Quiet)) {
        $isoFile = Get-ChildItem -Path $Root -Filter *.iso -File | Select-Object -First 1
        $xs = 1200
        $m = Select-String -Path $runEnvFile -Pattern '^\s*NFSC_XENIA_SECONDS=(\d+)'
        if ($m) { $xs = [int]$m.Matches[0].Groups[1].Value }
        Step "Running the game in Xenia Canary for comparison ($xs s)"
        & (Join-Path $Repo "scripts\xenia-run.ps1") -Root $Root -Iso $isoFile.FullName -Seconds $xs
        Stop-Transcript -ErrorAction SilentlyContinue | Out-Null
        return
    }
    $xr = Join-Path $Repo "tools\XenonRecomp"
    if (-not (Test-Path (Join-Path $xr ".git"))) {
        if (Test-Path $xr) { Remove-Item $xr -Recurse -Force }  # the empty submodule folder from the zip
        Step "2/6 Cloning XenonRecomp (public)"
        Run "git" @("clone", "https://github.com/hedge-dev/XenonRecomp", $xr)
    }
    Run "git" @("-C", $xr, "checkout", "--force", $XenonRecompCommit)
    Run "git" @("-C", $xr, "submodule", "update", "--init", "--recursive")
    New-Item -ItemType Directory -Force -Path (Join-Path $Repo "private") | Out-Null
    Copy-Item $Xex (Join-Path $Repo "private\default.xex") -Force

    # ---- 3. Recompiler tools ----
    Step "3/6 Building the recompiler tools"
    # The patches (what scripts/apply_patches.sh does, without needing sh).
    foreach ($patch in Get-ChildItem (Join-Path $Repo "patches") -Filter "xenonrecomp-*.patch") {
        # git's "patch failed" here just means "not applied yet"; Windows PowerShell must not stop on it.
        $ErrorActionPreference = "Continue"
        & git -C $xr apply --reverse --check $patch.FullName 2>&1 | Out-Null
        $applied = $LASTEXITCODE -eq 0
        $ErrorActionPreference = "Stop"
        if ($applied) { Add-Content $Log "already applied: $($patch.Name)" }
        else { Run "git" @("-C", $xr, "apply", $patch.FullName); Add-Content $Log "applied: $($patch.Name)" }
    }
    $toolsBuild = Join-Path $Repo "build-tools$buildSuffix"
    Run "cmake" (@("-S", (Join-Path $Repo "tools\XenonRecomp"), "-B", $toolsBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                  "-DCMAKE_C_COMPILER=$clangCl", "-DCMAKE_CXX_COMPILER=$clangCl", "-DCMAKE_C_FLAGS=$extraFlags", "-DCMAKE_CXX_FLAGS=$extraFlags") + $toolchainArgs)
    Run "ninja" @("-C", $toolsBuild, "XenonRecomp", "XenonAnalyse")

    # ---- 4. Recompile ----
    Step "4/6 Recompiling default.xex"
    $recomp = Get-ChildItem -Path $toolsBuild -Recurse -Filter XenonRecomp.exe | Select-Object -First 1
    # Recompile into a clean folder so files left over from an older split can't be linked twice, but
    # put back the old copy of every file whose content didn't change, so ninja doesn't rebuild it.
    $ppc = Join-Path $Repo "ppc"
    $ppcOld = Join-Path $Repo "ppc-previous"
    if (Test-Path $ppcOld) { Remove-Item $ppcOld -Recurse -Force }
    if (Test-Path $ppc) { Move-Item $ppc $ppcOld }
    New-Item -ItemType Directory -Force -Path $ppc | Out-Null
    Push-Location $Repo
    Run $recomp.FullName @("config\nfsc.toml", "tools\XenonRecomp\XenonUtils\ppc_context.h")
    Pop-Location
    $kept = 0
    if (Test-Path $ppcOld) {
        foreach ($f in Get-ChildItem $ppc -File) {
            $o = Join-Path $ppcOld $f.Name
            if ((Test-Path $o) -and ((Get-FileHash $o).Hash -eq (Get-FileHash $f.FullName).Hash)) {
                Copy-Item $o $f.FullName -Force   # keeps the old timestamp
                (Get-Item $f.FullName).LastWriteTime = (Get-Item $o).LastWriteTime
                $kept++
            }
        }
        Remove-Item $ppcOld -Recurse -Force
    }
    Add-Content $Log "unchanged generated files kept: $kept"
    $count = (Get-ChildItem (Join-Path $Repo "ppc") -Filter "ppc_recomp.*.cpp").Count
    Add-Content $Log "recompiled into $count C++ files"

    # ---- 5. nfsc.exe ----
    Step "5/6 Building nfsc.exe (the long step)"
    $build = Join-Path $Repo "build$buildSuffix"
    $buildStart = Get-Date
    Run "cmake" (@("-S", $Repo, "-B", $build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                  "-DCMAKE_C_COMPILER=$clangCl", "-DCMAKE_CXX_COMPILER=$clangCl", "-DCMAKE_C_FLAGS=$extraFlags", "-DCMAKE_CXX_FLAGS=$extraFlags",
                  "-DFFMPEG_DIR=$ffmpegDir", "-DXENIA_USE_PREBUILT_SHADERS=$(if ($env:NFSC_PREBUILT_SHADERS -eq '1' -or ((Test-Path $portableFile) -and (Select-String -Path $portableFile -Pattern '^\s*prebuilt-shaders\s*=\s*yes' -Quiet))) { 'ON' } else { 'OFF' })") + $toolchainArgs)
    Run "ninja" @("-C", $build, "nfsc")
    # The launcher is small and our own code; a failure here doesn't stop the game build.
    $ErrorActionPreference = "Continue"
    & ninja -C $build nfsc-launcher nfsc-relay *>> $Log
    $ErrorActionPreference = "Stop"
    $launcherExe = Join-Path $build "NFSC Launcher.exe"
    if (Test-Path $launcherExe) { Copy-Item $launcherExe (Join-Path $Dev "NFSC Launcher.exe") -Force }
    Add-Content $Log ("nfsc.exe built in {0:N1} minutes" -f ((Get-Date) - $buildStart).TotalMinutes)
    # Shaders compiled here with fxc go to dev\xenia-shaders.zip too (for the repo's prebuilt-shaders.zip).
    $shaderOut = Join-Path $build "third_party\xenia-gpu\shaders"
    if ((Test-Path $shaderOut) -and -not (Select-String -Path (Join-Path $build "CMakeCache.txt") -Pattern '^XENIA_USE_PREBUILT_SHADERS:BOOL=ON' -Quiet)) {
        Compress-Archive -Path (Join-Path $shaderOut "*") -DestinationPath (Join-Path $Dev "xenia-shaders.zip") -Force
    }
    # FFmpeg's DLLs next to nfsc.exe.
    Get-ChildItem -Path (Join-Path $ffmpegDir "bin") -Filter *.dll | ForEach-Object { Copy-Item $_.FullName $build -Force }
    # Patched avcodec/avutil (XMA2 decoder with one stream, ~0.5 MB a decoder instead of ~6 MB; built by
    # scripts/build-ffmpeg-xma.sh from the same FFmpeg commit) replace BtbN's when present.
    $ffmpegXma = Join-Path $Tools "ffmpeg-xma"
    if (Test-Path (Join-Path $ffmpegXma "avcodec-63.dll")) {
        Get-ChildItem -Path $ffmpegXma -Filter *.dll | ForEach-Object { Copy-Item $_.FullName $build -Force }
        Add-Content $Log "FFmpeg: using the patched XMA2 DLLs from $ffmpegXma"
    }

    # ---- 5b. The Direct3D 12 renderer library (work in progress): built when run-env.txt asks for it.
    # Its errors go to nfsc-d3d12-build.log and do not stop the run; NFSC_D3D12_ONLY=1 skips the game run.
    if ((Test-Path $runEnvFile) -and (Select-String -Path $runEnvFile -Pattern '^\s*NFSC_BUILD_D3D12=1' -Quiet)) {
        Step "5b Building the Direct3D 12 renderer (xenia_d3d12)"
        $d3dLog = Join-Path $Logs "nfsc-d3d12-build.log"
        $ErrorActionPreference = "Continue"
        & ninja -C $build -k 0 xenia_d3d12 2>&1 | Out-File -FilePath $d3dLog -Encoding utf8
        $d3dCode = $LASTEXITCODE
        $ErrorActionPreference = "Stop"
        $errors = (Select-String -Path $d3dLog -Pattern 'error:' | Measure-Object).Count
        Step "5b xenia_d3d12: exit code $d3dCode, $errors error lines (nfsc-d3d12-build.log)"
        if (Select-String -Path $runEnvFile -Pattern '^\s*NFSC_D3D12_ONLY=1' -Quiet) {
            Step "DONE"
            try { Stop-Transcript | Out-Null } catch {}
            return
        }
    }

    # NFSC_NET_DIAG=1: note the network setup netplay depends on (read only): the network profile (Public
    # blocks discovery), firewall rules for nfsc.exe, IPv4 addresses, the SSDP service.
    if ($env:NFSC_NET_DIAG -eq "1") {
        $diag = Join-Path $Logs "nfsc-net-diag.txt"
        try {
            "== Network profiles" | Out-File $diag
            Get-NetConnectionProfile | Format-Table Name, InterfaceAlias, NetworkCategory, IPv4Connectivity -AutoSize | Out-String | Out-File $diag -Append
            "== IPv4 addresses" | Out-File $diag -Append
            Get-NetIPAddress -AddressFamily IPv4 | Format-Table InterfaceAlias, IPAddress, PrefixOrigin -AutoSize | Out-String | Out-File $diag -Append
            "== Firewall rules for nfsc.exe" | Out-File $diag -Append
            Get-NetFirewallApplicationFilter | Where-Object { $_.Program -like "*nfsc*" } | ForEach-Object {
                $r = $_ | Get-NetFirewallRule
                "{0} | {1} | {2} | {3} | {4}" -f $r.DisplayName, $r.Direction, $r.Action, $r.Enabled, $r.Profile
            } | Out-File $diag -Append
            "== Firewall profiles" | Out-File $diag -Append
            Get-NetFirewallProfile | Format-Table Name, Enabled, DefaultInboundAction -AutoSize | Out-String | Out-File $diag -Append
            "== SSDP and UPnP services" | Out-File $diag -Append
            Get-Service SSDPSRV, upnphost -ErrorAction SilentlyContinue | Format-Table Name, Status, StartType -AutoSize | Out-String | Out-File $diag -Append
        } catch { "diag failed: $_" | Out-File $diag -Append }
    }

    # -BuildOnly (the friend setup kit): stop after the build, without the test run.
    if ($BuildOnly) {
        Step "DONE (built, not run)"
        try { Stop-Transcript | Out-Null } catch {}
        return
    }

    # ---- 6. Run ----
    Step "6/6 Running nfsc.exe (90 s, or NFSC_RUN_SECONDS from run-env.txt)"
    $env:NFSC_GAME_DIR = $GameDir
    $env:NFSC_DATA_DIR = Join-Path $Root "nfsc-data"
    # Test runs keep their own screenshots, saves and settings in dev\ (run-env.txt can still override).
    $env:NFSC_FRAMES_DIR = Join-Path $Dev "test-frames"
    $env:NFSC_PHOTO_DIR = Join-Path $Dev "test-frames"
    $env:NFSC_CONTENT_DIR = Join-Path $Dev "test-content"
    $env:NFSC_SETTINGS_FILE = Join-Path $Dev "test-content\settings.ini"
    $env:NFSC_GPU_DEBUG = "1"
    $env:NFSC_MEM_DEBUG = "1"
    # The disc image, if it sits next to this script: files missing from the extracted folder are read from it.
    $iso = Get-ChildItem -Path $Root -Filter *.iso -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($iso) { $env:NFSC_ISO = $iso.FullName }
    # Extra settings for this run, from the source zip (KEY=VALUE per line).
    $runEnv = Join-Path $Repo "run-env.txt"
    if (Test-Path $runEnv) {
        foreach ($line in Get-Content $runEnv) {
            if ($line -match '^\s*([A-Za-z_][A-Za-z0-9_]*)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2].Trim() }
        }
    }
    # NFSC_TEST_LAUNCHER=1: instead of the usual test run, try what a friend does. In dev\launcher-test (its
    # own saves and settings; its tools are kept between tests) with a link to the disc image and only the
    # launcher just built: run it with no questions (NFSC_SETUP_AUTO), so it downloads the release version
    # from GitHub, builds it and starts the game; after NFSC_RUN_SECONDS the game is closed.
    if ($env:NFSC_TEST_LAUNCHER -eq "1") {
        $lt = Join-Path $Dev "launcher-test"
        New-Item -ItemType Directory -Force -Path $lt | Out-Null
        Get-ChildItem $lt -Force | Where-Object { $_.Name -ne "tools" } | Remove-Item -Recurse -Force
        if (-not $iso) { throw "launcher test: no disc image next to the build script" }
        New-Item -ItemType HardLink -Path (Join-Path $lt $iso.Name) -Target $iso.FullName | Out-Null
        Copy-Item (Join-Path $Dev "NFSC Launcher.exe") $lt
        foreach ($k in @("NFSC_GAME_DIR", "NFSC_DATA_DIR", "NFSC_PHOTO_DIR", "NFSC_ISO", "NFSC_FRAMES_DIR", "NFSC_CONTENT_DIR", "NFSC_SETTINGS_FILE", "NFSC_AUTO_INPUT", "NFSC_SHOT_TIMES")) {
            Remove-Item "env:$k" -ErrorAction SilentlyContinue
        }
        $env:NFSC_SETUP_AUTO = "1"
        Step "launcher test: running NFSC Launcher.exe in dev\launcher-test"
        $t0 = Get-Date
        $lp = Start-Process -FilePath (Join-Path $lt "NFSC Launcher.exe") -WorkingDirectory $lt -PassThru
        $lp.WaitForExit()
        $mins = [math]::Round(((Get-Date) - $t0).TotalMinutes, 1)
        Add-Content $Log "launcher test: launcher finished after $mins minutes (exit $($lp.ExitCode))"
        $ver = Join-Path $lt "nfsc-data\version.txt"
        Add-Content $Log "launcher test: version.txt $(if (Test-Path $ver) { Get-Content $ver } else { '(none)' })"
        $wait = 90
        if ($env:NFSC_RUN_SECONDS) { $wait = [int]$env:NFSC_RUN_SECONDS }
        Start-Sleep -Seconds $wait
        $games = Get-Process nfsc -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$lt*" }
        Add-Content $Log "launcher test: game running after $wait s: $(if ($games) { 'yes' } else { 'no' })"
        $games | Stop-Process -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $lt "dev\logs\nfsc-play.log") (Join-Path $Logs "launcher-test-play.log") -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $lt "dev\logs\nfsc-build.log") (Join-Path $Logs "launcher-test-build.log") -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $lt "dev\logs\launcher.log") (Join-Path $Logs "launcher-test-launcher.log") -Force -ErrorAction SilentlyContinue
        Step "DONE (launcher test: $(if ($games) { 'the game ran' } else { 'the game did not run' }))"
        return
    }
    $runLog = Join-Path $Logs "nfsc-run.log"
    $runErr = Join-Path $Logs "nfsc-run-stderr.log"
    $p = Start-Process -FilePath (Join-Path $build "nfsc.exe") -ArgumentList "`"$Xex`"" -RedirectStandardOutput $runLog `
                       -RedirectStandardError $runErr -PassThru -NoNewWindow
    $null = $p.Handle  # keep the handle open, so the exit code can still be read after the process ends
    $seconds = 90
    if ($env:NFSC_RUN_SECONDS) { $seconds = [int]$env:NFSC_RUN_SECONDS }
    # NFSC_SECOND_COPY=1: after NFSC_SECOND_COPY_DELAY seconds (default 20) start a second copy, for online
    # tests on one PC (NFSC_EXTRA_COPIES=<n> for more, each after the same delay). Copy k keeps its own frames,
    # saves and logs (test-frames-k, test-content-k, nfsc-runk*.log); Pk_NAME=value lines in run-env.txt set
    # (or, when empty, clear) its settings.
    $extra = @()
    $copies = 0
    if ($env:NFSC_SECOND_COPY -eq "1") { $copies = 1 }
    if ($env:NFSC_EXTRA_COPIES) { $copies = [int]$env:NFSC_EXTRA_COPIES }
    $delay = 20
    if ($env:NFSC_SECOND_COPY_DELAY) { $delay = [int]$env:NFSC_SECOND_COPY_DELAY }
    for ($k = 2; $k -le $copies + 1; $k++) {
        Start-Sleep -Seconds $delay
        $seconds -= $delay
        $saved = @{}
        $set = {
            param($name, $value)
            if (-not $saved.ContainsKey($name)) { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
            if ($null -eq $value -or $value -eq "") { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $value }
        }
        & $set "NFSC_FRAMES_DIR" (Join-Path $Dev "test-frames-$k")
        & $set "NFSC_PHOTO_DIR" (Join-Path $Dev "test-frames-$k")
        & $set "NFSC_CONTENT_DIR" (Join-Path $Dev "test-content-$k")
        & $set "NFSC_SETTINGS_FILE" (Join-Path $Dev "test-content-$k\settings.ini")
        New-Item -ItemType Directory -Force -Path $env:NFSC_FRAMES_DIR, $env:NFSC_CONTENT_DIR | Out-Null
        # Each copy starts from a copy of the test saves (never the player's own save).
        if (-not (Get-ChildItem $env:NFSC_CONTENT_DIR -ErrorAction SilentlyContinue)) {
            Copy-Item (Join-Path $Dev "test-content\*") $env:NFSC_CONTENT_DIR -Recurse -Force
        }
        if (Test-Path $runEnv) {
            foreach ($line in Get-Content $runEnv) {
                if ($line -match "^\s*P${k}_([A-Za-z_][A-Za-z0-9_]*)=(.*)$") { & $set $Matches[1] $Matches[2].Trim() }
            }
        }
        $extra += Start-Process -FilePath (Join-Path $build "nfsc.exe") -ArgumentList "`"$Xex`"" `
                            -RedirectStandardOutput (Join-Path $Logs "nfsc-run$k.log") `
                            -RedirectStandardError (Join-Path $Logs "nfsc-run$k-stderr.log") -PassThru -NoNewWindow
        foreach ($name in $saved.Keys) {
            if ($null -eq $saved[$name]) { Remove-Item "env:$name" -ErrorAction SilentlyContinue } else { Set-Item "env:$name" $saved[$name] }
        }
    }
    if (-not $p.WaitForExit($seconds * 1000)) {
        Stop-Process -Id $p.Id -Force
        foreach ($q in $extra) { Stop-Process -Id $q.Id -Force -ErrorAction SilentlyContinue }
        Add-Content $Log "nfsc.exe was still running after $seconds seconds and was stopped"
    } else {
        foreach ($q in $extra) { Stop-Process -Id $q.Id -Force -ErrorAction SilentlyContinue }
        $p.WaitForExit()
        Add-Content $Log ("nfsc.exe exited with code 0x{0:X8} after {1:N0} seconds" -f $p.ExitCode, ($p.ExitTime - $p.StartTime).TotalSeconds)
    }
    Step "DONE"
} catch {
    Step "FAILED: $($_.Exception.Message)"
    Add-Content $Log ($_ | Out-String)
}
Stop-Transcript | Out-Null
if (-not $NoPause) {
    Write-Host "`nFinished. See dev\logs\nfsc-build.log. This window closes in 30 seconds."
    Start-Sleep -Seconds 30
}
