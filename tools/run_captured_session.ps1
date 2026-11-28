param(
    [ValidateSet('kobuz', 'rust', 'both')]
    [string]$Client = 'kobuz',
    [int]$Seconds = 12,
    [string]$OutDir = 'captures\auto_captured',
    [switch]$Reuse
)

# Sesja z pelnym przechwytem ruchu: pktmon filtruje tylko porty NVST, wiec
# dane sa czytelne i nie zalewaja dysku. Uruchamiamy jedna komende, zeby
# opoznienie AI nie zabilo seatu.
$root = 'C:\Users\Laptop\Desktop\Kestrel'
# run_session.ps1 sam robi GetFullPath(Join-Path root OutDir) - wiec musi
# dostac sciezke WZGLEDNA, inaczej Join-Path zwraca sciezke niepoprawna.
$absolute = [System.IO.Path]::GetFullPath((Join-Path $root $OutDir))
if (-not (Test-Path -LiteralPath $absolute)) {
    New-Item -ItemType Directory -Force -Path $absolute | Out-Null
}
$etl = Join-Path $absolute 'wire.etl'
$pcapng = Join-Path $absolute 'wire.pcapng'

& (Join-Path $root 'tools\capture_start.ps1') -Etl $etl
try {
    & (Join-Path $root 'tools\run_session.ps1') -Client $Client -Seconds $Seconds -OutDir $OutDir -Reuse:$Reuse
} finally {
    & (Join-Path $root 'tools\capture_stop.ps1') -Etl $etl -Pcapng $pcapng
}
