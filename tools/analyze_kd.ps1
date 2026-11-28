param([string]$Log = 'captures\auto_rust\rust_probe.log')

# Zwraca tylko najwazniejsze zdarzenia z maksymalnie instrumentowanego probe:
# DTLS, dane aplikacji (SCTP od serwera), kanały DCEP i surowe pakiety bundle.
$patterns = @(
    'KD_DTLS CONNECTED',
    'KD_DTLS KEYING',
    'KD_DTLS APPDATA RX',
    'KD_SCTP TX len=40',
    'KD_SCTP TX len=64',
    'KD_SCTP OPEN',
    'KD_BUNDLE RX',
    'KD_RX kind=DTLS',
    'KD_TX DTLS',
    'Transport result'
)

if (-not (Test-Path -LiteralPath $Log)) { throw "Brak logu: $Log" }
$lines = Get-Content -LiteralPath $Log
foreach ($pattern in $patterns) {
    $hits = $lines | Where-Object { $_ -match [regex]::Escape($pattern) }
    Write-Host ("=== {0} ({1}) ===" -f $pattern, $hits.Count)
    $hits | Select-Object -First 6 | ForEach-Object { Write-Host $_ }
    if ($hits.Count -gt 6) { Write-Host "... pominięto $($hits.Count - 6)" }
}
