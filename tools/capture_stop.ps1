param(
    [string]$Etl = 'captures\ref.etl',
    [string]$Pcapng = 'captures\ref.pcapng'
)

Write-Host "STOP $(Get-Date -Format 'HH:mm:ss')"
pktmon stop | Out-Null
pktmon etl2pcap $Etl -o $Pcapng
Get-Item -LiteralPath $Pcapng | Select-Object FullName, Length
