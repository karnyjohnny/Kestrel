$Kit = $PSScriptRoot
$env:OPENNOW_NVST_TRACE = '1'
$env:CLAUNCHER_HTTP_TRACE = '1'

Write-Host '=== Pelna sesja: Endfield, 1800 s, wszystkie logi ==='
& (Join-Path $Kit 'start.ps1') --game endfield --seconds 1800 --release
exit $LASTEXITCODE
