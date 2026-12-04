# Draws the launcher icon (a red reticle on a dark night-sea square) and writes launcher\app.ico
# with 256/48/32/16 px images (PNG inside the .ico). Run: powershell -ExecutionPolicy Bypass -File launcher\make_icon.ps1
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot 'app.ico'
$sizes = 256, 48, 32, 16
$pngs = @()
foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $rect = New-Object System.Drawing.RectangleF 0, 0, $s, $s
    $bg = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, ([System.Drawing.Color]::FromArgb(255, 8, 14, 20)), ([System.Drawing.Color]::FromArgb(255, 2, 4, 7)), 90
    $g.FillRectangle($bg, 0, 0, $s, $s)
    $w = [Math]::Max(1.2, $s / 16.0)
    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 200, 34, 34)), $w
    $c = $s / 2.0; $r = $s * 0.27
    $g.DrawEllipse($pen, [float]($c - $r), [float]($c - $r), [float]($r * 2), [float]($r * 2))
    $a = $s * 0.10; $b = $s * 0.40
    $g.DrawLine($pen, [float]($c - $b), [float]$c, [float]($c - $r + $a), [float]$c)
    $g.DrawLine($pen, [float]($c + $r - $a), [float]$c, [float]($c + $b), [float]$c)
    $g.DrawLine($pen, [float]$c, [float]($c - $b), [float]$c, [float]($c - $r + $a))
    $g.DrawLine($pen, [float]$c, [float]($c + $r - $a), [float]$c, [float]($c + $b))
    $dot = [Math]::Max(1.5, $s * 0.05)
    $g.FillEllipse((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 230, 60, 55))), [float]($c - $dot), [float]($c - $dot), [float]($dot * 2), [float]($dot * 2))
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $pngs += , $ms.ToArray()
    $bmp.Dispose()
}
$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([UInt16]0); $bw.Write([UInt16]1); $bw.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $d = if ($s -ge 256) { 0 } else { $s }
    $bw.Write([byte]$d); $bw.Write([byte]$d); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([UInt16]1); $bw.Write([UInt16]32); $bw.Write([UInt32]$pngs[$i].Length); $bw.Write([UInt32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write($p) }
$bw.Close()
"icon: $out"
