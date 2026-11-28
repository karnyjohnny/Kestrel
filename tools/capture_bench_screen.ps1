param(
    [string]$Backend = 'sw',
    [string]$Extra = '--solid',
    [int]$WaitSeconds = 4,
    [string]$Out = 'captures\bench_screen.png'
)

# Uruchamia benchmark, czeka az okno wejdzie w petle, robi zrzut calego ekranu.
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
$root = 'C:\Users\Laptop\Desktop\Kestrel'
$exe = Join-Path $root 'build\kobuz_render_bench.exe'
$arguments = "--backend $Backend $Extra --seconds 12"
$proc = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -PassThru
try {
    Start-Sleep -Seconds $WaitSeconds
    $bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    $bmp = New-Object System.Drawing.Bitmap($bounds.Width, $bounds.Height)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
    $path = Join-Path $root $Out
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
    Write-Host "zrzut: $path"
} finally {
    if (-not $proc.HasExited) { $proc.WaitForExit(15000) | Out-Null }
    if (-not $proc.HasExited) { $proc.Kill() }
}
