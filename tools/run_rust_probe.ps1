param(
    [string]$Handoff = 'tools\clauncher\state\handoff.json',
    [int]$Seconds = 12,
    [string]$Out = 'captures\rust_probe_sctp.log'
)

# Uruchamia instrumentowany stream_probe z brancha feat/deep-telemetry-probe.
# Handoff jest podawany na stdin, log SCTP (KD_SCTP ...) ląduje w $Out.
$root = 'C:\Users\Laptop\Desktop\Kestrel'
$binary = 'C:\Users\Laptop\Desktop\N3350Now\target\release\stream_probe.exe'
if (-not (Test-Path -LiteralPath $binary)) {
    throw "Brak zbudowanego stream_probe: $binary"
}
$env:GFN_SESSION_AUTH_DIR = Join-Path $root 'probe_kit\state'
$env:OPENNOW_NVST_TRACE = '1'
$handoffText = Get-Content -LiteralPath (Join-Path $root $Handoff) -Raw
$directory = Split-Path -Parent $Out
if ($directory -and -not (Test-Path -LiteralPath $directory)) {
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
}
$handoffText | & $binary --attach --game 107057914 --seconds $Seconds 2>&1 |
    Tee-Object -FilePath $Out |
    Select-Object -Last 12
