# Runs the game in the Xenia Canary emulator, for comparing its behaviour with nfsc.exe.
# Started by nfsc-build.ps1 when run-env.txt sets NFSC_XENIA=1.
#  - Downloads Xenia Canary into tools\xenia if it isn't there yet.
#  - Starts it on the disc image, keyboard input, kernel-call logging into xenia.log.
#  - Every 4 s saves a screenshot of the Xenia window to xenia-shots\latest.png (and a numbered copy).
#  - Watches xenia-keys.txt: each line is a key to press (held briefly), or "wait N" in seconds; the
#    file is deleted once done; "quit" stops Xenia. Keys are single characters or enter/esc/tab/arrows.
#    Xenia's keyboard pad: X = Start, ; = A, ' = B, W/A/S/D = left stick.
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
using System; using System.Text; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class NfscInput {
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hwnd, int cmd);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr hwnd);
    // Windows refuses SetForegroundWindow from a background process unless it just had input;
    // a lone Alt press counts as input. True when the window really is in front afterwards.
    public static bool Focus(IntPtr h) {
        if (GetForegroundWindow() == h) return true;
        keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero);
        ShowWindow(h, 9); BringWindowToTop(h); SetForegroundWindow(h);
        System.Threading.Thread.Sleep(100);
        return GetForegroundWindow() == h;
    }
    [DllImport("user32.dll")] public static extern short VkKeyScan(char ch);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc proc, IntPtr lParam);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc proc, IntPtr lParam);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
    delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    public static void Press(byte vk, int holdMs) {
        keybd_event(vk, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(holdMs);
        keybd_event(vk, 0, 2, UIntPtr.Zero);
    }
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, UIntPtr extra);
    // Left click at a point given relative to the window's top-left corner (as in the screenshots).
    public static void ClickAt(IntPtr h, int x, int y) {
        RECT r; GetWindowRect(h, out r);
        SetCursorPos(r.Left + x, r.Top + y); System.Threading.Thread.Sleep(80);
        mouse_event(2, 0, 0, 0, UIntPtr.Zero); System.Threading.Thread.Sleep(80); mouse_event(4, 0, 0, 0, UIntPtr.Zero);
    }
    public static byte VkFor(char ch) { return (byte)(VkKeyScan(ch) & 0xFF); }
    // Clicks a button with the given caption in any visible dialog of the process. True if it did.
    public static bool ClickDialogButton(uint pid, string caption) {
        bool clicked = false;
        EnumWindows((h, l) => {
            uint p; GetWindowThreadProcessId(h, out p);
            if (p != pid || !IsWindowVisible(h)) return true;
            var cls = new StringBuilder(64); GetClassName(h, cls, 64);
            if (cls.ToString() != "#32770") return true;
            EnumChildWindows(h, (c, l2) => {
                var t = new StringBuilder(64); GetWindowText(c, t, 64);
                if (t.ToString().Replace("&", "") == caption) { SendMessage(c, 0x00F5, IntPtr.Zero, IntPtr.Zero); clicked = true; return false; }
                return true;
            }, IntPtr.Zero);
            return true;
        }, IntPtr.Zero);
        return clicked;
    }
}
"@
$shots = Join-Path $Root "xenia-shots"
New-Item -ItemType Directory -Force -Path $shots | Out-Null
function Shot([int]$n, $proc) {
    # The Xenia window only (not the rest of the desktop).
    $proc.Refresh()
    $r = New-Object NfscInput+RECT
    if ($proc.MainWindowHandle -eq [IntPtr]::Zero -or -not [NfscInput]::GetWindowRect($proc.MainWindowHandle, [ref]$r)) { return }
    $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
    if ($w -le 0 -or $h -le 0) { return }
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.Left, $r.Top, 0, 0, $bmp.Size)
    $bmp.Save((Join-Path $shots "latest.png"), [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Save((Join-Path $shots ("shot_{0:D3}.png" -f ($n % 100))), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
}
Add-Type -AssemblyName System.Windows.Forms

# ---- Run ----
$log = Join-Path $Root "xenia.log"
Remove-Item $log -ErrorAction SilentlyContinue
$xargs = @("--hid=winkey", "--keyboard_mode=1", "--log_level=3", "--log_high_frequency_kernel_calls=true", "--log_file=`"$log`"", "--mute=true", "--fullscreen=false", "`"$Iso`"")
$p = Start-Process -FilePath $exe.FullName -ArgumentList $xargs -WorkingDirectory $exe.Directory.FullName -PassThru
Say "Xenia running (pid $($p.Id)) for up to $Seconds s; keys from xenia-keys.txt, screenshots in xenia-shots"
$keys = Join-Path $Root "xenia-keys.txt"
$started = Get-Date
$n = 0; $lastShot = (Get-Date).AddSeconds(-10)
$queue = [System.Collections.ArrayList]@(); $nextKey = Get-Date
while (-not $p.HasExited -and ((Get-Date) - $started).TotalSeconds -lt $Seconds) {
    if (((Get-Date) - $lastShot).TotalSeconds -ge 4) {
        # Xenia's first-run disclaimer asks whether to open its quickstart guide: answer No.
        if ([NfscInput]::ClickDialogButton([uint32]$p.Id, "No")) { Add-Content (Join-Path $Root "xenia-keys-done.txt") "$(Get-Date -Format 'HH:mm:ss') dismissed a dialog" }
        Shot $n $p; $n++; $lastShot = Get-Date
    }
    # Keys run one per loop pass, so screenshots keep coming during "wait" lines.
    if (Test-Path $keys) {
        $queue = [System.Collections.ArrayList]@(Get-Content $keys | ForEach-Object { $_.Trim() } | Where-Object { $_ })
        Remove-Item $keys -ErrorAction SilentlyContinue
    }
    if ($queue.Count -gt 0 -and (Get-Date) -ge $nextKey) {
        $line = $queue[0]; $queue.RemoveAt(0)
        if ($line -eq "quit") { Stop-Process -Id $p.Id -Force; break }
        if ($line -match '^wait\s+(\d+)') { $nextKey = (Get-Date).AddSeconds([int]$Matches[1]) }
        elseif ($line -match '^click\s+(\d+)\s+(\d+)') {
            $p.Refresh(); [NfscInput]::Focus($p.MainWindowHandle) | Out-Null
            [NfscInput]::ClickAt($p.MainWindowHandle, [int]$Matches[1], [int]$Matches[2])
            Add-Content (Join-Path $Root "xenia-keys-done.txt") "$(Get-Date -Format 'HH:mm:ss') $line"
            $nextKey = (Get-Date).AddMilliseconds(600)
        }
        else {
            # A key: one character, or enter / esc / tab / up / down / left / right; "hold N" after it holds N ms.
            $hold = 250
            if ($line -match '^(\S+)\s+hold\s+(\d+)$') { $line = $Matches[1]; $hold = [int]$Matches[2] }
            $named = @{ "enter" = 0x0D; "esc" = 0x1B; "tab" = 0x09; "up" = 0x26; "down" = 0x28; "left" = 0x25; "right" = 0x27; "space" = 0x20 }
            $vk = if ($named.ContainsKey($line)) { [byte]$named[$line] } else { [NfscInput]::VkFor($line[0]) }
            $p.Refresh()
            $focused = [NfscInput]::Focus($p.MainWindowHandle)
            if (-not $focused) { Start-Sleep -Milliseconds 300; $focused = [NfscInput]::Focus($p.MainWindowHandle) }
            if ($focused) { [NfscInput]::Press($vk, $hold) }
            Add-Content (Join-Path $Root "xenia-keys-done.txt") "$(Get-Date -Format 'HH:mm:ss') $line$(if (-not $focused) { ' (SKIPPED: Xenia window not in front)' })"
            $nextKey = (Get-Date).AddMilliseconds(600)
        }
    }
    Start-Sleep -Milliseconds 300
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Say "Xenia stopped after $([int]((Get-Date) - $started).TotalSeconds) s"

# ---- Summary: compact report from the (very large) log ----
if (Test-Path $log) { & (Join-Path $PSScriptRoot "xenia-filter.ps1") -Root $Root }
Say "DONE"
