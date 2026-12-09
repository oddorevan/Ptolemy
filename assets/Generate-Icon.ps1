param([string]$PreviewPath)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function Paint-RoundedRect($graphics, [string]$color, [int]$x, [int]$y,
                           [int]$width, [int]$height, [int]$radius) {
    $path = [Drawing.Drawing2D.GraphicsPath]::new()
    $brush = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml($color))
    try {
        $d = 2 * $radius
        $path.AddArc($x, $y, $d, $d, 180, 90)
        $path.AddArc(($x + $width - $d), $y, $d, $d, 270, 90)
        $path.AddArc(($x + $width - $d), ($y + $height - $d), $d, $d, 0, 90)
        $path.AddArc($x, ($y + $height - $d), $d, $d, 90, 90)
        $path.CloseFigure()
        $graphics.FillPath($brush, $path)
    } finally {
        $brush.Dispose()
        $path.Dispose()
    }
}

$master = [Drawing.Bitmap]::new(1024, 1024, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
$graphics = [Drawing.Graphics]::FromImage($master)
try {
    $graphics.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.ScaleTransform(4, 4)
    Paint-RoundedRect $graphics '#10232B' 106 161 44 65 10
    Paint-RoundedRect $graphics '#10232B' 64 208 128 31 15
    Paint-RoundedRect $graphics '#BBDDD6' 74 215 108 15 7
    Paint-RoundedRect $graphics '#10232B' 11 23 234 169 25
    Paint-RoundedRect $graphics '#BBDDD6' 19 31 218 153 18
    Paint-RoundedRect $graphics '#182E36' 33 45 190 125 9

    [Drawing.Point[]]$star = @(
        [Drawing.Point]::new(128, 55), [Drawing.Point]::new(141, 91),
        [Drawing.Point]::new(179, 107), [Drawing.Point]::new(141, 121),
        [Drawing.Point]::new(128, 159), [Drawing.Point]::new(114, 121),
        [Drawing.Point]::new(77, 107), [Drawing.Point]::new(114, 91)
    )
    $brush = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#FFE2A7'))
    try { $graphics.FillPolygon($brush, $star) } finally { $brush.Dispose() }
} finally {
    $graphics.Dispose()
}

$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$frames = [Collections.Generic.List[byte[]]]::new()
try {
    foreach ($size in $sizes) {
        $frame = [Drawing.Bitmap]::new($size, $size, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $draw = [Drawing.Graphics]::FromImage($frame)
        $stream = [IO.MemoryStream]::new()
        try {
            $draw.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $draw.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $draw.DrawImage($master, 0, 0, $size, $size)
            $frame.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
            $frames.Add($stream.ToArray())
        } finally {
            $stream.Dispose()
            $draw.Dispose()
            $frame.Dispose()
        }
    }
} finally {
    $master.Dispose()
}

$iconPath = Join-Path $PSScriptRoot 'Ptolemy.ico'
$writer = [IO.BinaryWriter]::new([IO.File]::Create($iconPath))
try {
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; ++$i) {
        $edge = [byte]($sizes[$i] % 256)
        $writer.Write($edge)
        $writer.Write($edge)
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$frames[$i].Length)
        $writer.Write([uint32]$offset)
        $offset += $frames[$i].Length
    }
    foreach ($frame in $frames) { $writer.Write($frame) }
} finally {
    $writer.Dispose()
}
if ($PreviewPath) { [IO.File]::WriteAllBytes($PreviewPath, $frames[$frames.Count - 1]) }

