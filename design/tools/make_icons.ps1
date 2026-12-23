param(
    [string]$Root = ""
)
# Regenerate BreezeKeys raster icon derivatives from the canonical uploaded
# artwork (design/logo/breezekeys-original.jpg). Requires Windows PowerShell
# with System.Drawing; no external tools.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if (-not $Root) { $Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path }
$srcPath = Join-Path $Root "design\logo\breezekeys-original.jpg"
if (-not (Test-Path $srcPath)) { throw "missing source artwork: $srcPath" }
$img = [System.Drawing.Image]::FromFile($srcPath)

function Save-Resized([System.Drawing.Image]$source, [string]$dst, [int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $g.DrawImage($source, 0, 0, $size, $size)
    $g.Dispose()
    $bmp.Save($dst, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
}

# 1024 master PNG (lossless save of the decoded source).
$img.Save((Join-Path $Root "design\logo\breezekeys-logo.png"), [System.Drawing.Imaging.ImageFormat]::Png)

# 512 mark and Linux desktop icon.
$mark = Join-Path $Root "design\logo\breezekeys-mark.png"
Save-Resized $img $mark 512
Copy-Item $mark (Join-Path $Root "packaging\linux\wifihid-target.png") -Force

# 432x432 adaptive foreground (108dp at xxxhdpi): artwork at 80%, centered,
# with the border filled by extending the edge pixels to avoid a hard seam.
$size = 432
$border = 43
$art = $size - 2 * $border
$bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.ColorTranslator]::FromHtml("#FF8000"))
$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
$g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
$g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
$g.DrawImage($img, $border, $border, $art, $art)
$g.Dispose()
for ($y = 0; $y -lt $border; $y++) {
    for ($x = 0; $x -lt $size; $x++) { $bmp.SetPixel($x, $y, $bmp.GetPixel($x, $border)) }
}
for ($y = $size - $border; $y -lt $size; $y++) {
    for ($x = 0; $x -lt $size; $x++) { $bmp.SetPixel($x, $y, $bmp.GetPixel($x, $size - $border - 1)) }
}
for ($x = 0; $x -lt $border; $x++) {
    for ($y = 0; $y -lt $size; $y++) { $bmp.SetPixel($x, $y, $bmp.GetPixel($border, $y)) }
}
for ($x = $size - $border; $x -lt $size; $x++) {
    for ($y = 0; $y -lt $size; $y++) { $bmp.SetPixel($x, $y, $bmp.GetPixel($size - $border - 1, $y)) }
}
$adaptive = Join-Path $Root "design\android\ic_launcher_foreground.png"
$bmp.Save($adaptive, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()

Copy-Item $adaptive (Join-Path $Root "android\app\src\main\res\drawable-xxxhdpi\ic_launcher_foreground.png") -Force

# Control-terminal variant: dark charcoal tile with the uploaded control artwork.
$controlSrc = Join-Path $Root "design\logo\breezekeys-control-original.jpg"
if (Test-Path $controlSrc) {
    $ctlimg = [System.Drawing.Image]::FromFile($controlSrc)
    $ctlimg.Save((Join-Path $Root "design\logo\breezekeys-control-logo.png"), [System.Drawing.Imaging.ImageFormat]::Png)
    $ctlmark = Join-Path $Root "design\logo\breezekeys-control-mark.png"
    Save-Resized $ctlimg $ctlmark 512

    $cbmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $cg = [System.Drawing.Graphics]::FromImage($cbmp)
    $cg.Clear([System.Drawing.ColorTranslator]::FromHtml("#1E1E24"))
    $cg.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $cg.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $cg.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $cg.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $cg.DrawImage($ctlimg, $border, $border, $art, $art)
    $cg.Dispose()
    for ($y = 0; $y -lt $border; $y++) {
        for ($x = 0; $x -lt $size; $x++) { $cbmp.SetPixel($x, $y, $cbmp.GetPixel($x, $border)) }
    }
    for ($y = $size - $border; $y -lt $size; $y++) {
        for ($x = 0; $x -lt $size; $x++) { $cbmp.SetPixel($x, $y, $cbmp.GetPixel($x, $size - $border - 1)) }
    }
    for ($x = 0; $x -lt $border; $x++) {
        for ($y = 0; $y -lt $size; $y++) { $cbmp.SetPixel($x, $y, $cbmp.GetPixel($border, $y)) }
    }
    for ($x = $size - $border; $x -lt $size; $x++) {
        for ($y = 0; $y -lt $size; $y++) { $cbmp.SetPixel($x, $y, $cbmp.GetPixel($size - $border - 1, $y)) }
    }
    $ctladaptive = Join-Path $Root "design\android\ic_launcher_foreground_control.png"
    $cbmp.Save($ctladaptive, [System.Drawing.Imaging.ImageFormat]::Png)
    $cbmp.Dispose()
    Copy-Item $ctladaptive (Join-Path $Root "android\control\src\main\res\drawable-xxxhdpi\ic_launcher_foreground.png") -Force
    $ctlimg.Dispose()
}

$img.Dispose()
Write-Output "regenerated design/logo/*.png, packaging/linux/wifihid-target.png, Android foreground PNGs"
Get-ChildItem (Join-Path $Root "design\logo"), (Join-Path $Root "design\android") |
    Select-Object Name, Length | Format-Table -AutoSize | Out-String -Width 80
