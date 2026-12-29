param([switch]$NoPause, [switch]$BuildOnly)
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

    # ---- Visual Studio environment (headers, libraries, CMake, Ninja) ----
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products * -property installationPath
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    cmd /c "`"$vcvars`" > nul && set" | ForEach-Object {
        if ($_ -match "^([^=]+)=(.*)$") { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    $env:PATH = "$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin');$(Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja');$(Split-Path $clangCl);$env:PATH"
    Add-Content $Log "Visual Studio: $vs"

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
    Run "C:\Program Files\Git\bin\sh.exe" @((Join-Path $Repo "scripts/apply_patches.sh"))
    $toolsBuild = Join-Path $Repo "build-tools"
    Run "cmake" @("-S", (Join-Path $Repo "tools\XenonRecomp"), "-B", $toolsBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                  "-DCMAKE_C_COMPILER=$clangCl", "-DCMAKE_CXX_COMPILER=$clangCl", "-DCMAKE_C_FLAGS=$extraFlags", "-DCMAKE_CXX_FLAGS=$extraFlags")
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
    $build = Join-Path $Repo "build"
    Run "cmake" @("-S", $Repo, "-B", $build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                  "-DCMAKE_C_COMPILER=$clangCl", "-DCMAKE_CXX_COMPILER=$clangCl", "-DCMAKE_C_FLAGS=$extraFlags", "-DCMAKE_CXX_FLAGS=$extraFlags",
                  "-DFFMPEG_DIR=$ffmpegDir")
    Run "ninja" @("-C", $build, "nfsc")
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
    $runLog = Join-Path $Logs "nfsc-run.log"
    $runErr = Join-Path $Logs "nfsc-run-stderr.log"
    $p = Start-Process -FilePath (Join-Path $build "nfsc.exe") -ArgumentList "`"$Xex`"" -RedirectStandardOutput $runLog `
                       -RedirectStandardError $runErr -PassThru -NoNewWindow
    $null = $p.Handle  # keep the handle open, so the exit code can still be read after the process ends
    $seconds = 90
    if ($env:NFSC_RUN_SECONDS) { $seconds = [int]$env:NFSC_RUN_SECONDS }
    # NFSC_SECOND_COPY=1: after NFSC_SECOND_COPY_DELAY seconds (default 20) start a second copy, for online
    # tests on one PC. It keeps its own frames, saves and logs (test-frames-2, test-content-2, nfsc-run2*.log);
    # P2_NAME=value lines in run-env.txt set (or, when empty, clear) its settings.
    $p2 = $null
    if ($env:NFSC_SECOND_COPY -eq "1") {
        $delay = 20
        if ($env:NFSC_SECOND_COPY_DELAY) { $delay = [int]$env:NFSC_SECOND_COPY_DELAY }
        Start-Sleep -Seconds $delay
        $env:NFSC_FRAMES_DIR = Join-Path $Dev "test-frames-2"
        $env:NFSC_PHOTO_DIR = $env:NFSC_FRAMES_DIR
        $env:NFSC_CONTENT_DIR = Join-Path $Dev "test-content-2"
        $env:NFSC_SETTINGS_FILE = Join-Path $Dev "test-content-2\settings.ini"
        New-Item -ItemType Directory -Force -Path $env:NFSC_FRAMES_DIR, $env:NFSC_CONTENT_DIR | Out-Null
        # The second copy starts from a copy of the test saves (never the player's own save).
        if (-not (Get-ChildItem $env:NFSC_CONTENT_DIR -ErrorAction SilentlyContinue)) {
            Copy-Item (Join-Path $Dev "test-content\*") $env:NFSC_CONTENT_DIR -Recurse -Force
        }
        if (Test-Path $runEnv) {
            foreach ($line in Get-Content $runEnv) {
                if ($line -match '^\s*P2_([A-Za-z_][A-Za-z0-9_]*)=(.*)$') {
                    if ($Matches[2].Trim() -eq "") { Remove-Item "env:$($Matches[1])" -ErrorAction SilentlyContinue }
                    else { Set-Item "env:$($Matches[1])" $Matches[2].Trim() }
                }
            }
        }
        $p2 = Start-Process -FilePath (Join-Path $build "nfsc.exe") -ArgumentList "`"$Xex`"" `
                            -RedirectStandardOutput (Join-Path $Logs "nfsc-run2.log") `
                            -RedirectStandardError (Join-Path $Logs "nfsc-run2-stderr.log") -PassThru -NoNewWindow
        $seconds -= $delay
    }
    if (-not $p.WaitForExit($seconds * 1000)) {
        Stop-Process -Id $p.Id -Force
        if ($p2) { Stop-Process -Id $p2.Id -Force -ErrorAction SilentlyContinue }
        Add-Content $Log "nfsc.exe was still running after $seconds seconds and was stopped"
    } else {
        if ($p2) { Stop-Process -Id $p2.Id -Force -ErrorAction SilentlyContinue }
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
