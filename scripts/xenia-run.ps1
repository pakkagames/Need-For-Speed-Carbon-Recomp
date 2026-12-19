# Runs the game in the Xenia Canary emulator, for comparing its behaviour with nfsc.exe.
# Started by nfsc-build.ps1 when run-env.txt sets NFSC_XENIA=1.
#  - Downloads Xenia Canary into tools\xenia if it isn't there yet.
#  - Starts it on the disc image, keyboard input, kernel-call logging into xenia.log.
#  - Every 4 s saves a screenshot of the screen to xenia-shots\latest.png (and a numbered copy).
#  - Watches xenia-keys.txt: each line is a key to press (held briefly), or "wait N" in seconds; the
#    file is deleted once done. Xenia's keyboard pad: X = Start, ; = A, ' = B, W/A/S/D = left stick.
#  - Stops after NFSC_XENIA_SECONDS (default 1200) and writes a filtered summary of the log.
param([string]$Root, [string]$Iso, [int]$Seconds = 1200)

$ErrorActionPreference = "Continue"
$Tools = Join-Path $Root "tools"
$XeniaDir = Join-Path $Tools "xenia"
$Status = Join-Path $Root "nfsc-build-status.txt"
function Say($text) { "$(Get-Date -Format 'HH:mm:ss') $text" | Add-Content $Status }

# ---- Xenia Canary ----
$exe = Get-ChildItem -Path $XeniaDir -Recurse -Filter "xenia_canary.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $exe) {
    Say "Downloading Xenia Canary"
    New-Item -ItemType Directory -Force -Path $XeniaDir | Out-Null
    $release = Invoke-RestMethod "https://api.github.com/repos/xenia-canary/xenia-canary-releases/releases/latest" -Headers @{ "User-Agent" = "nfsc-build" }
    $asset = $release.assets | Where-Object { $_.name -like "*windows*.zip" } | Select-Object -First 1
    if (-not $asset) { Say "FAILED: no Windows build in the latest Xenia Canary release"; return }
    $zip = Join-Path $Tools $asset.name
    & curl.exe -L --fail -o $zip $asset.browser_download_url
    & tar.exe -xf $zip -C $XeniaDir
    $exe = Get-ChildItem -Path $XeniaDir -Recurse -Filter "xenia_canary.exe" | Select-Object -First 1
    if (-not $exe) { Say "FAILED: xenia_canary.exe not found after unpacking"; return }
}
Say "Xenia: $($exe.FullName)"

# ---- Keyboard and screenshots ----
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class NfscInput {
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern short VkKeyScan(char ch);
    public static void Press(char ch, int holdMs) {
        byte vk = (byte)(VkKeyScan(ch) & 0xFF);
        keybd_event(vk, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(holdMs);
        keybd_event(vk, 0, 2, UIntPtr.Zero);
    }
}
"@
$shots = Join-Path $Root "xenia-shots"
New-Item -ItemType Directory -Force -Path $shots | Out-Null
function Shot([int]$n) {
    $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size)
    $small = New-Object System.Drawing.Bitmap $bmp, ([int]($b.Width / 2)), ([int]($b.Height / 2))
    $small.Save((Join-Path $shots "latest.png"), [System.Drawing.Imaging.ImageFormat]::Png)
    $small.Save((Join-Path $shots ("shot_{0:D3}.png" -f ($n % 100))), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose(); $small.Dispose()
}
Add-Type -AssemblyName System.Windows.Forms

# ---- Run ----
$log = Join-Path $Root "xenia.log"
Remove-Item $log -ErrorAction SilentlyContinue
$xargs = @("--hid=winkey", "--log_level=3", "--log_file=`"$log`"", "--mute=true", "--fullscreen=false", "`"$Iso`"")
$p = Start-Process -FilePath $exe.FullName -ArgumentList $xargs -WorkingDirectory $exe.Directory.FullName -PassThru
Say "Xenia running (pid $($p.Id)) for up to $Seconds s; keys from xenia-keys.txt, screenshots in xenia-shots"
$keys = Join-Path $Root "xenia-keys.txt"
$started = Get-Date
$n = 0; $lastShot = (Get-Date).AddSeconds(-10)
while (-not $p.HasExited -and ((Get-Date) - $started).TotalSeconds -lt $Seconds) {
    if (((Get-Date) - $lastShot).TotalSeconds -ge 4) { Shot $n; $n++; $lastShot = Get-Date }
    if (Test-Path $keys) {
        $lines = Get-Content $keys
        Remove-Item $keys -ErrorAction SilentlyContinue
        foreach ($line in $lines) {
            $line = $line.Trim()
            if (-not $line) { continue }
            if ($line -match '^wait\s+(\d+)') { Start-Sleep -Seconds ([int]$Matches[1]); continue }
            [NfscInput]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
            Start-Sleep -Milliseconds 150
            [NfscInput]::Press($line[0], 250)
            Add-Content (Join-Path $Root "xenia-keys-done.txt") "$(Get-Date -Format 'HH:mm:ss') $line"
            Start-Sleep -Milliseconds 600
        }
    }
    Start-Sleep -Milliseconds 300
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Say "Xenia stopped after $([int]((Get-Date) - $started).TotalSeconds) s"

# ---- Summary: file and system activity from the log ----
if (Test-Path $log) {
    Select-String -Path $log -Pattern "NtCreateFile|NtOpenFile|XamContent|XMA|XAudio|NtQueueApc|XNotify|XMsg|Vd[A-Z]" |
        ForEach-Object { $_.Line } | Select-Object -Last 20000 | Set-Content (Join-Path $Root "xenia-summary.txt")
}
Say "DONE"
