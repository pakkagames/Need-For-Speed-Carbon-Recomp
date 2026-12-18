# Watches nfsc-src.zip next to this script; whenever it changes, runs nfsc-build.ps1 (build + 90 s test).
# Lets Claude upload new source and get results without clicking anything. Close this window to stop.
$ErrorActionPreference = "Continue"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Zip = Join-Path $Root "nfsc-src.zip"
$Build = Join-Path $Root "nfsc-build.ps1"
$State = Join-Path $Root "nfsc-watch-status.txt"
$last = $null
Write-Host "Watching $Zip. Close this window to stop." -ForegroundColor Cyan
while ($true) {
    if (Test-Path $Zip) {
        $t = (Get-Item $Zip).LastWriteTimeUtc
        if ($t -ne $last -and ((Get-Date).ToUniversalTime() - $t).TotalSeconds -gt 3) {
            $last = $t
            "$(Get-Date -Format 'HH:mm:ss') building source from $t" | Set-Content $State
            & $Build -NoPause
            "$(Get-Date -Format 'HH:mm:ss') idle (last source $t)" | Set-Content $State
        }
    }
    Start-Sleep -Seconds 3
}
