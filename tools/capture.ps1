param(
    [Parameter(Mandatory = $true)][string]$Out,
    [int]$Seconds = 60,
    [int]$Interface = 2
)

# Przechwyt tylko ruchu NVST: wideo (49005), bundle (49006), peer (5004),
# serverBundlePort (47999) oraz RTSPS/TLS (322). Pelny payload (-s 0).
# tshark sam konczy po $Seconds sekundach (-a duration) - bez Ctrl+C.
$filter = 'udp port 49005 or udp port 49006 or udp port 5004 or udp port 47999 or tcp port 322'
$directory = Split-Path -Parent $Out
if ($directory -and -not (Test-Path -LiteralPath $directory)) {
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
}

Write-Host "START $(Get-Date -Format 'HH:mm:ss') -> $Out (${Seconds}s, iface=$Interface)"
& tshark -i $Interface -f $filter -s 0 -a duration:$Seconds -w $Out
Write-Host "STOP  $(Get-Date -Format 'HH:mm:ss')"
