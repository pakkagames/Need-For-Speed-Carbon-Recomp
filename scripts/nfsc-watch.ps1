# Watches dev\nfsc-src.zip (next to this script); whenever it changes, runs nfsc-build.ps1 (build + test).
# Lets Claude upload new source and get results without clicking anything. Close this window to stop.
$ErrorActionPreference = "Continue"
$Dev = Split-Path -Parent $MyInvocation.MyCommand.Path
$Zip = Join-Path $Dev "nfsc-src.zip"
$Build = Join-Path $Dev "nfsc-build.ps1"
$Logs = Join-Path $Dev "logs"
New-Item -ItemType Directory -Force -Path $Logs | Out-Null
$State = Join-Path $Logs "nfsc-watch-status.txt"
$last = $null
$Host.UI.RawUI.WindowTitle = "NFS Carbon build watcher (for Claude)"
Write-Host "Watching $Zip. Close this window to stop." -ForegroundColor Cyan
while ($true) {
    if (Test-Path $Zip) {
        $t = (Get-Item $Zip).LastWriteTimeUtc
        if ($t -ne $last -and ((Get-Date).ToUniversalTime() - $t).TotalSeconds -gt 3) {
            $last = $t
            "$(Get-Date -Format 'HH:mm:ss') building source from $t" | Set-Content $State
            # Each build runs in a fresh PowerShell process, so nothing one run leaves behind (types it
            # loaded, a transcript it didn't stop) can block the next.
            Start-Process -FilePath "powershell.exe" -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$Build`"", "-NoPause") -Wait -NoNewWindow
            "$(Get-Date -Format 'HH:mm:ss') idle (last source $t)" | Set-Content $State
        }
    }
    Start-Sleep -Seconds 3
}
