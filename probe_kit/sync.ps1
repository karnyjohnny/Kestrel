# Odświeża launchera w probe_kit/ z Kestrel/tools/clauncher/.
# Binarkę kopiuje tylko wtedy, gdy istnieje w starym repo Rust albo pod
# N3350_PROBE_SOURCE. Po wyczyszczeniu target/ normalnie pozostaje stara kopia.

$Kit = $PSScriptRoot
$Kestrel = Split-Path -Parent $Kit
$LauncherSource = Join-Path $Kestrel 'tools\clauncher'

if (Test-Path $LauncherSource) {
    Copy-Item (Join-Path $LauncherSource '*') (Join-Path $Kit 'clauncher') -Recurse -Force
    Copy-Item (Join-Path $Kestrel 'tools\run_clauncher.py') (Join-Path $Kit 'run_clauncher.py') -Force
    Copy-Item (Join-Path $Kestrel 'tools\run_helper.py') (Join-Path $Kit 'run_helper.py') -Force
    Get-ChildItem (Join-Path $Kit 'clauncher') -Recurse -Directory -Filter '__pycache__' |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
} else {
    Write-Warning "Brak $LauncherSource — launchera nie zaktualizowano."
}

$SourceExe = $env:N3350_PROBE_SOURCE
if (-not $SourceExe) {
    $OldRepoExe = 'C:\Users\Laptop\Desktop\N3350Now\target\release\stream_probe.exe'
    if (Test-Path $OldRepoExe) { $SourceExe = $OldRepoExe }
}
if ($SourceExe -and (Test-Path $SourceExe)) {
    Copy-Item $SourceExe (Join-Path $Kit 'stream_probe.exe') -Force
    Write-Host "Zaktualizowano stream_probe.exe z $SourceExe"
} else {
    Write-Host "Pominięto binarkę — ustaw N3350_PROBE_SOURCE, jeśli chcesz ją odświeżyć."
}
Write-Host 'probe_kit zsynchronizowany.'
