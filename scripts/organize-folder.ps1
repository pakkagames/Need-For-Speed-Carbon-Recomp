param([Parameter(Mandatory = $true)][string]$Root)
# One-time tidy-up of the game folder (2026-12-26). Moves things, deletes nothing:
#   Root (what's left visible): the ISO, "Play Need for Speed Carbon.bat", Photos\, nfsc-data\, dev\
#   Root, hidden (CMake keeps their full paths, so they can't move): tools\, nfsc-src\, nfsc-recomp\
#   dev\        the build scripts and the watcher, nfsc-src.zip, logs\, test-frames\, test-content\
#   dev\old\    old logs, old test screenshots, the Xenia comparison files, old scripts (safe to delete)
# Every move is listed in dev\logs\organize.log. Run again, it only moves what is still in the old place.
$ErrorActionPreference = "Continue"
$Dev = Join-Path $Root "dev"
$Logs = Join-Path $Dev "logs"
$Old = Join-Path $Dev "old"
foreach ($d in $Dev, $Logs, $Old, (Join-Path $Dev "test-frames"), (Join-Path $Root "Photos")) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}
$OrgLog = Join-Path $Logs "organize.log"
function Note($t) { Add-Content -LiteralPath $OrgLog "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') $t" }
function MoveTo([string]$src, [string]$destDir, [string]$newName = "") {
    if (-not (Test-Path -LiteralPath $src)) { return }
    $leaf = if ($newName) { $newName } else { Split-Path $src -Leaf }
    $dest = Join-Path $destDir $leaf
    if (Test-Path -LiteralPath $dest) { $dest = Join-Path $destDir ("$leaf (moved " + (Get-Date -Format "yyyyMMdd-HHmmss") + ")") }
    try {
        Move-Item -LiteralPath $src -Destination $dest -ErrorAction Stop
        Note "moved  $src  ->  $dest"
    } catch {
        Note "could not move $src ($($_.Exception.Message))"
    }
}
Note "tidying $Root"

# 1. The new scripts (from the unpacked source).
$Scripts = Join-Path $Root "nfsc-src\scripts"
foreach ($f in "nfsc-build.ps1", "nfsc-build.bat", "nfsc-watch.ps1", "nfsc-watch.bat", "nfsc-play-30fps.bat", "nfsc-play-full-readback.bat", "nfsc-play-occlusion-strict.bat") {
    Copy-Item -LiteralPath (Join-Path $Scripts $f) -Destination (Join-Path $Dev $f) -Force
}
Copy-Item -LiteralPath (Join-Path $Scripts "Play Need for Speed Carbon.bat") -Destination (Join-Path $Root "Play Need for Speed Carbon.bat") -Force
Set-Content -LiteralPath (Join-Path $Dev "README.txt") -Value @(
    "Development files for the Need for Speed Carbon recompile (for Claude's builds and tests).",
    "",
    "nfsc-watch.bat      Start this so Claude can build and test (rebuilds whenever nfsc-src.zip changes).",
    "logs\               Build, test and play logs.",
    "test-frames\        Screenshots from test runs.",
    "test-content\       Saves and settings used by test runs (separate from yours).",
    "old\                Old logs, test screenshots and Xenia comparison files. Safe to delete.",
    "",
    "The build folders tools, nfsc-src and nfsc-recomp stay in the game folder, hidden."
)
Set-Content -LiteralPath (Join-Path $Old "README.txt") -Value "Old development files, moved here on $(Get-Date -Format 'yyyy-MM-dd'). Nothing in this folder is needed: safe to delete."

# 2. The source package and the current logs.
MoveTo (Join-Path $Root "nfsc-src.zip") $Dev
foreach ($f in "nfsc-build.log", "nfsc-build-status.txt", "nfsc-build-transcript.log", "nfsc-run.log", "nfsc-run-stderr.log", "nfsc-play.log", "nfsc-watch-status.txt") {
    MoveTo (Join-Path $Root $f) $Logs
}

# 3. Old things.
foreach ($f in "nfsc-build.ps1", "nfsc-build.bat", "nfsc-watch.ps1", "nfsc-watch.bat", "nfsc-play.bat", "nfsc-play-30fps.bat",
               "nfsc-play-full-readback.bat", "nfsc-play-full.log", "nfsc-run-stderr-1.log", "nfsc-d3d12-build.log",
               "nfsc-check-tools.bat", "nfsc-check-tools.log", "xenia.log", "xenia-report.txt", "xenia-summary.txt",
               "xenia-keys-done.txt", "xenia-shots", "save-backup-2026-12-24") {
    MoveTo (Join-Path $Root $f) $Old
}
$Data = Join-Path $Root "nfsc-data"
MoveTo (Join-Path $Data "frames") $Old "test-frames-before-2026-12-26"
MoveTo (Join-Path $Data "textures") $Old "texture-dumps"
MoveTo (Join-Path $Data "shaders") $Old "shader-dumps"
MoveTo (Join-Path $Data "audio-dump.raw") $Old

# 4. Test saves and settings.
MoveTo (Join-Path $Root "nfsc-test-content") $Dev "test-content"

# 5. Photos into the game folder's Photos.
$oldPhotos = Join-Path $Data "photos"
if (Test-Path -LiteralPath $oldPhotos) {
    Get-ChildItem -LiteralPath $oldPhotos -File | ForEach-Object { MoveTo $_.FullName (Join-Path $Root "Photos") }
    if (-not (Get-ChildItem -LiteralPath $oldPhotos -Force)) { Remove-Item -LiteralPath $oldPhotos; Note "removed the empty $oldPhotos" }
}

# 6. Hide the build folders that have to stay.
foreach ($f in "tools", "nfsc-src", "nfsc-recomp") {
    $p = Join-Path $Root $f
    if (Test-Path -LiteralPath $p) {
        $item = Get-Item -LiteralPath $p -Force
        $item.Attributes = $item.Attributes -bor [IO.FileAttributes]::Hidden
        Note "hid $p"
    }
}

# 7. The new watcher (in dev\) takes over; the old one (in the game folder) stops.
Start-Process -FilePath "powershell.exe" -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$(Join-Path $Dev 'nfsc-watch.ps1')`"")
Note "started the watcher in $Dev"
Get-CimInstance Win32_Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Name -like "powershell*" -and "$($_.CommandLine)" -like "*nfsc-watch.ps1*" -and "$($_.CommandLine)" -notlike "*\dev\nfsc-watch.ps1*"
} | ForEach-Object {
    Note "stopping the old watcher ($($_.ProcessId))"
    Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
}
Note "done"
