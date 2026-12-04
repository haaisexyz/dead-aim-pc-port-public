[CmdletBinding()]
param(
    [string]$InputFolder,
    [string]$OutputFolder,
    [ValidateRange(1,4096)][int]$MinimumSize = 256,
    [ValidateRange(2,4)][int]$Scale = 2
)

$ErrorActionPreference = 'Stop'
$modsFolder = Split-Path -Parent $PSScriptRoot
if (!$OutputFolder) {
    $OutputFolder = Join-Path $modsFolder 'textures\000-Local 4K'
}
if (!$InputFolder) {
    $localSource = Join-Path (Split-Path -Parent $modsFolder) 'texture-source'
    if ((Test-Path -LiteralPath $localSource -PathType Container) -and
        (Get-ChildItem -LiteralPath $localSource -File -Filter '*.png' | Select-Object -First 1)) {
        $InputFolder = $localSource
    }
}
if (!$InputFolder) {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object Windows.Forms.FolderBrowserDialog
    try {
        $dialog.Description = 'Choose texture-source from Capture Original Textures, or a PNG texture pack you can modify.'
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { return }
        $InputFolder = $dialog.SelectedPath
    } finally { $dialog.Dispose() }
}

$source = (Get-Item -LiteralPath $InputFolder).FullName
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFolder)
$files = @(Get-ChildItem -LiteralPath $source -File -Recurse -Filter '*.png' |
    Where-Object { $_.Name -match '^[0-9a-f]{1,16}-(?:[0-9a-f]{1,16}-)?[0-9a-f]{1,8}\.png$' } | Sort-Object FullName)
if (!$files.Count) { throw 'No compatible PNG replacement names were found.' }

Add-Type -AssemblyName System.Drawing
$written = 0
$existing = 0
foreach ($file in $files) {
    $image = [Drawing.Image]::FromFile($file.FullName)
    try {
        $longest = [Math]::Max($image.Width, $image.Height)
        if ($longest -lt $MinimumSize -or $longest -ge 4096) { continue }
        $factor = [Math]::Min([double]$Scale, 4096.0 / $longest)
        $width = [Math]::Max(1, [int][Math]::Round($image.Width * $factor))
        $height = [Math]::Max(1, [int][Math]::Round($image.Height * $factor))
        $dir = Join-Path $target 'replacements'
        [IO.Directory]::CreateDirectory($dir) | Out-Null
        $output = Join-Path $dir $file.Name
        if (Test-Path -LiteralPath $output) { $existing++; continue }
        $bitmap = [Drawing.Bitmap]::new($width, $height, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
        try {
            $canvas = [Drawing.Graphics]::FromImage($bitmap)
            $attributes = [Drawing.Imaging.ImageAttributes]::new()
            try {
                $attributes.SetWrapMode([Drawing.Drawing2D.WrapMode]::TileFlipXY)
                $canvas.CompositingMode = [Drawing.Drawing2D.CompositingMode]::SourceCopy
                $canvas.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
                $canvas.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::Half
                $bounds = [Drawing.Rectangle]::new(0, 0, $width, $height)
                $canvas.DrawImage($image, $bounds, 0, 0, $image.Width, $image.Height, [Drawing.GraphicsUnit]::Pixel, $attributes)
            } finally { $attributes.Dispose(); $canvas.Dispose() }
            $temporary = "$output.$PID.part"
            try {
                $bitmap.Save($temporary, [Drawing.Imaging.ImageFormat]::Png)
                [IO.File]::Move($temporary, $output)
            } finally { if ([IO.File]::Exists($temporary)) { [IO.File]::Delete($temporary) } }
            $written++
        } finally { $bitmap.Dispose() }
    } finally { $image.Dispose() }
}

if (!$written -and !$existing) { throw "No texture was eligible. Longest edges must be between $MinimumSize and 4095 pixels." }
Write-Host "$written new replacement(s), $existing already present in $target"
