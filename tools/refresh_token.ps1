# Autorefresh tokenu GFN co 20 min (harmonism w OpenCode automation).
# Uzywa client_token z helpera; jesli helper nie odswiezy, kopiuje token
# zapisany przez dzialajacy klient Rust w AppData\Local\gfn_launcher.
$ErrorActionPreference = 'Continue'
$root = 'C:\Users\Laptop\Desktop\Kestrel'
$stateDir = Join-Path $root 'tools\clauncher\state'
$env:GFN_SESSION_AUTH_DIR = $stateDir
$log = Join-Path $root 'tools\token_refresh.log'

$response = '{"cmd":"ensure_token","args":{"interactive":false}}' |
    python (Join-Path $root 'tools\run_helper.py') 2>$null

$ok = $false
try { $ok = ($response | ConvertFrom-Json).ok } catch { $ok = $false }

if (-not $ok) {
    $source = 'C:\Users\Laptop\AppData\Local\gfn_launcher\auth\token.json'
    if (Test-Path -LiteralPath $source) {
        Copy-Item -LiteralPath $source -Destination (Join-Path $stateDir 'token.json') -Force
        $sourceDevice = 'C:\Users\Laptop\AppData\Local\gfn_launcher\auth\device.json'
        if (Test-Path -LiteralPath $sourceDevice) {
            Copy-Item -LiteralPath $sourceDevice -Destination (Join-Path $stateDir 'device.json') -Force
        }
        $response = 'copied-from-gfn_launcher'
        $ok = $true
    }
}

$line = '{0} ok={1} {2}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $ok, $response
Add-Content -LiteralPath $log -Value $line -Encoding UTF8
Write-Output $line
