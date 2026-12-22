# Resize images/logo.png to 128x128 and write raw RGBA bytes to images/logo.rgba
# for embedding as an RCDATA resource (used by the UI title logo).
param([string]$Root = ".")
Add-Type -AssemblyName System.Drawing
$size = 128
$src = Join-Path $Root "images/logo.png"
$dst = Join-Path $Root "images/logo.rgba"
$bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
$g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
$img = [System.Drawing.Image]::FromFile($src)
$g.DrawImage($img, 0, 0, $size, $size)
$img.Dispose()
$g.Dispose()
$rect = New-Object System.Drawing.Rectangle 0, 0, $size, $size
$data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$raw = New-Object byte[] ($size * $size * 4)
[System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $raw, 0, $raw.Length)
$bmp.UnlockBits($data)
$bmp.Dispose()
# GDI+ stores BGRA; convert to RGBA.
for ($i = 0; $i -lt $raw.Length; $i += 4) {
    $b = $raw[$i]; $raw[$i] = $raw[$i + 2]; $raw[$i + 2] = $b
}
[System.IO.File]::WriteAllBytes($dst, $raw)
Write-Output ("wrote " + $dst + " (" + $raw.Length + " bytes)")
