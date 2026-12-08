# Builds the shared Windows icon for the launcher, taskbar and game window.
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot '..\runtime\rda.ico'
$sizes = 16, 24, 32, 48, 64, 256
$pngs = @()

function New-Polygon([int[]] $coordinates) {
    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $points = for ($i = 0; $i -lt $coordinates.Length; $i += 2) {
        [System.Drawing.PointF]::new($coordinates[$i], $coordinates[$i + 1])
    }
    $path.AddPolygon([System.Drawing.PointF[]]$points)
    return $path
}

function New-Gradient($bounds, [string] $top, [string] $bottom) {
    $first = [System.Drawing.ColorTranslator]::FromHtml($top)
    $last = [System.Drawing.ColorTranslator]::FromHtml($bottom)
    return [System.Drawing.Drawing2D.LinearGradientBrush]::new($bounds, $first, $last, 90)
}

$plate = New-Polygon @(11, 3, 92, 3, 97, 9, 97, 87, 89, 97, 8, 97, 3, 91, 3, 13)
$scar = New-Polygon @(8, 47, 25, 34, 38, 24, 58, 24, 76, 19, 95, 16, 81, 31, 92, 36,
    82, 53, 70, 65, 60, 72, 43, 77, 27, 71, 29, 66, 15, 58)
$eye = [System.Drawing.Drawing2D.GraphicsPath]::new()
$eye.AddBezier(12, 50, 33, 34, 63, 31, 87, 29)
$eye.AddBezier(87, 29, 76, 58, 60, 69, 43, 69)
$eye.AddBezier(43, 69, 27, 67, 22, 58, 12, 50)
$eye.CloseFigure()
$glare = New-Polygon @(12, 50, 35, 41, 61, 35, 87, 29, 64, 47, 47, 53, 27, 55)
$pupil = New-Polygon @(53, 32, 63, 29, 59, 42, 54, 58, 46, 67, 44, 62, 48, 43)
$plateFill = New-Gradient ([System.Drawing.RectangleF]::new(2, 2, 96, 96)) '#282226' '#08090C'
$scarFill = New-Gradient ([System.Drawing.RectangleF]::new(8, 15, 87, 63)) '#CC323D' '#56101C'
$eyeFill = New-Gradient ([System.Drawing.RectangleF]::new(11, 28, 77, 42)) '#F0E6DC' '#77616B'
$edge = [System.Drawing.Pen]::new([System.Drawing.ColorTranslator]::FromHtml('#4C3D43'), 2)
$dark = [System.Drawing.SolidBrush]::new([System.Drawing.ColorTranslator]::FromHtml('#100B10'))
$veil = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(102, 32, 12, 23))
$distress = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(85, 16, 8, 14), 0.7)
$random = [System.Random]::new(20669)
$marks = for ($i = 0; $i -lt 110; $i++) {
    $x = $random.Next(9, 95)
    $y = $random.Next(16, 79)
    [System.Drawing.PointF]::new($x, $y)
}

try {
    foreach ($size in $sizes) {
        $bitmap = [System.Drawing.Bitmap]::new($size, $size)
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $stream = [System.IO.MemoryStream]::new()
        try {
            $graphics.SmoothingMode = 'AntiAlias'
            $graphics.ScaleTransform($size / 100.0, $size / 100.0)
            $graphics.FillPath($plateFill, $plate)
            $graphics.DrawPath($edge, $plate)
            $graphics.FillPath($scarFill, $scar)
            if ($size -ge 48) {
                $state = $graphics.Save()
                $graphics.SetClip($scar)
                foreach ($mark in $marks) {
                    $graphics.DrawLine($distress, $mark.X, $mark.Y, ($mark.X + 2.5), ($mark.Y - 1.5))
                }
                $graphics.Restore($state)
            }
            $graphics.FillPath($eyeFill, $eye)
            $state = $graphics.Save()
            $graphics.SetClip($eye)
            $graphics.FillPath($veil, $glare)
            $graphics.FillPath($dark, $pupil)
            $graphics.Restore($state)
            $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
            $pngs += , $stream.ToArray()
        } finally {
            $stream.Dispose()
            $graphics.Dispose()
            $bitmap.Dispose()
        }
    }
} finally {
    foreach ($item in $distress, $veil, $dark, $edge, $eyeFill, $scarFill, $plateFill, $pupil, $glare, $eye, $scar, $plate) {
        $item.Dispose()
    }
}

$writer = [System.IO.BinaryWriter]::new([System.IO.File]::Create($out))
try {
    $writer.Write([UInt16]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $dimension = [byte]($sizes[$i] % 256)
        $writer.Write($dimension)
        $writer.Write($dimension)
        $writer.Write([byte]0)
        $writer.Write([byte]0)
        $writer.Write([UInt16]1)
        $writer.Write([UInt16]32)
        $writer.Write([UInt32]$pngs[$i].Length)
        $writer.Write([UInt32]$offset)
        $offset += $pngs[$i].Length
    }
    foreach ($png in $pngs) {
        $writer.Write($png)
    }
} finally {
    $writer.Dispose()
}
