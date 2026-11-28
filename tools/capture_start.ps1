param([string]$Etl = 'captures\ref.etl')

# Przechwyt pelnych payloadow tylko na portach NVST. Sesja trwa az do
# wywolania capture_stop.ps1 (brak limitu czasu).
$filters = @(
    @{ Name = 'video49005'; Proto = 'UDP'; Port = 49005 },
    @{ Name = 'bundle49006'; Proto = 'UDP'; Port = 49006 },
    @{ Name = 'peer5004'; Proto = 'UDP'; Port = 5004 },
    @{ Name = 'bundle47999'; Proto = 'UDP'; Port = 47999 },
    @{ Name = 'rtsps322'; Proto = 'TCP'; Port = 322 }
)
pktmon filter remove | Out-Null
foreach ($f in $filters) {
    pktmon filter add $f.Name -t $f.Proto -p $f.Port | Out-Null
}

$directory = Split-Path -Parent $Etl
if ($directory -and -not (Test-Path -LiteralPath $directory)) {
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
}
if (Test-Path -LiteralPath $Etl) { Remove-Item -LiteralPath $Etl -Force }

Write-Host "START $(Get-Date -Format 'HH:mm:ss') ETL=$Etl"
pktmon start --capture --pkt-size 0 --file-name $Etl --log-mode circular --file-size 512
