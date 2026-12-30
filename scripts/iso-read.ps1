# Export-FromIso: reads one file from the top folder of an Xbox 360 disc image (XDVDFS), with no other tools.
# Used by friend-setup.ps1 and nfsc-build.ps1 to take default.xex out of the image.
# The game partition is at one of these offsets.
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
