# Extracts the Xbox 360 ISO and copies default.xex into private\.
# Usage (PowerShell, run from the repo root):
#   .\scripts\extract.ps1 -Iso "C:\Users\thetr\Downloads\Need for Speed - Carbon (USA) (En,Es)\Need for Speed - Carbon (USA) (En,Es).iso"
param(
    [Parameter(Mandatory = $true)][string]$Iso,
    [string]$OutDir = "game"
)
$ErrorActionPreference = "Stop"

$tool = Get-Command extract-xiso -ErrorAction SilentlyContinue
if (-not $tool) {
    # PowerShell doesn't search the current folder, so look next to the repo and this script too.
    foreach ($dir in @((Get-Location).Path, (Split-Path $PSScriptRoot -Parent), $PSScriptRoot)) {
        $candidate = Join-Path $dir "extract-xiso.exe"
        if (Test-Path $candidate) { $tool = Get-Command $candidate; break }
    }
}
if (-not $tool) {
    Write-Error "extract-xiso was not found. Download the Windows build from https://github.com/XboxDev/extract-xiso/releases, put extract-xiso.exe on your PATH or in this folder, and run this again."
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
& $tool.Source -x $Iso -d $OutDir
if ($LASTEXITCODE -ne 0) { Write-Error "extract-xiso failed (exit $LASTEXITCODE)." }

$xex = Join-Path $OutDir "default.xex"
if (-not (Test-Path $xex)) { Write-Error "default.xex was not found in $OutDir." }

New-Item -ItemType Directory -Force -Path "private" | Out-Null
Copy-Item $xex "private\default.xex" -Force
Write-Host "Done. Game files are in '$OutDir', and default.xex is in 'private\'." -ForegroundColor Green
